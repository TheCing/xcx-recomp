#include "coop_native_skell.h"
#include "coop_native_admission.h"
#include "coop_native_enemy_receive.h"
#include "coop_native_enemies.h"
#include "coop_native_guest_enemies.h"
#include "coop_native_battle_start.h"
#include "coop_native_enemy_spec.h"
#include "coop_native_enemy_floor.h"
#include "coop_native_combat_runtime.h"
#include "coop_native_player_flow.h"
#include "coop_native_player_packet.h"
#include "coop_native_players.h"
#include "coop_native_enemy_status22.h"
#include "coop_area_gate.h"
#include "cfg.h"
#include "coop_native_enemy_wire.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define SDK(x) (MOD_SDK_BASE+UINT64_C(x))
/* Milestone 1 step 2: one state per shared enemy slot; `receive` is the
   current slot's. Entry points select the slot and restore the caller's. */
static struct ReceiveSlot {
    unsigned enabled,combat,initialized,closing,fault,dispatching,readers,pinned,active,attempted,ready,retiring,retired,held,parts_pinned,parts_unverified,applying,dying_retire;
    uint32_t tracker_free,tracker_used;
    unsigned world_lost,component_suspended,status_reports;
    XcxNativeEnemyStatus22Applied status_observed;
    uint64_t owner,tls,thread,controller,session,manager,interface,interface_control;
    uint64_t master,master_ms,actor_ms,object,control,id,dispatch_id,actor,component,battle,parts,tracker,last_log,dying;
    uint64_t parts_array,part_descriptors[XCX_NATIVE_ENEMY_PARTS_MAX],status_last_log;
    int32_t part_maxima[XCX_NATIVE_ENEMY_PARTS_MAX],state_maximum;
    int32_t applied_hp,applied_parts[XCX_NATIVE_ENEMY_PARTS_MAX];
    XcxNativeEnemyBaseline accepted,staged;
    uint32_t master_handle,handle,map;uint8_t tracking_index;
    unsigned char *scratch;XcxCoopAreaSnapshot area;
    const char *init_refusal;
    uint64_t close_requested;   /* close_copy: ms the copy's retirement was requested */
    uint64_t close_waiting;     /* close_copy: ms since the copy is gone and its object is still registered */
    uint64_t travel_wait;       /* own_travel: ms since this game's world went away under the same session */
} receives[XCX_NATIVE_ENEMY_SLOTS];
#define receive (receives[xcx_native_enemy_slot()])
static atomic_flag busy=ATOMIC_FLAG_INIT;
static _Atomic(const char *) prepare_failure="enemy guest not initialized";
static int pointer(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
/* Which game this is (1 host, 2 guest; 0 receives nothing). The guest copies the host's enemies; with
   native_guest_enemies = share the host also copies the guest's own, in the guest's slots
   (coop_native_enemy_spec.h xcx_native_enemy_slot_guests). other_peer() is whose enemies are copied here: their ids
   carry it in the top 16 bits and their objects at +0x28. */
static unsigned local_role;
static unsigned other_peer(void){return local_role==1?2u:1u;}
static int rd(uint64_t p,void *out,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,out,n);}
static uint64_t field(uint64_t p,unsigned off){uint64_t v=0;if(pointer(p))(void)rd(p+off,&v,8);return v;}
static uint32_t word(uint64_t p,unsigned off){uint32_t v=0;if(pointer(p))(void)rd(p+off,&v,4);return v;}
static int byte_is(uint64_t p,unsigned off,unsigned expected){uint8_t v;return pointer(p)&&rd(p+off,&v,1)&&v==expected;}
static int half_is(uint64_t p,unsigned off,unsigned expected){uint16_t v;return rd(p+off,&v,2)&&v==expected;}
/* V109: also current while the verified paused world froze the callback. */
static int fresh(uint64_t when){uint64_t now=plat_now_ms();return (when && now>=when && now-when<=250) || xcx_native_players_paused_since(when);}
static uint64_t resolve(uint32_t h){
    uint8_t ready;uint32_t generation;uint64_t a;
    if(!(h&0x7ffffu)||!rd(MAIN(0x1df58c0),&ready,1)||!(ready&1))return 0;
    uint64_t slot=MAIN(0x1dc1868)+(uint64_t)((h>>19)&0xfff)*0x18;
    if(h&0x80000000u)slot+=0x1a028;
    return rd(slot+0x20,&generation,4)&&generation==(h&0x7ffffu)&&rd(slot+0x10,&a,8)&&pointer(a)?a:0;
}
static uint64_t call(Cpu *c,uint64_t fn,unsigned n,uint64_t a,uint64_t b,uint64_t x8){
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    if(x8)c->x[8]=x8;
    uint64_t result=rt_call(c,fn,(int)n,a,b);*c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return result;
}
static void fail(const char *why){if(!receive.fault)rt_log("native remote enemy: quarantined: %s; retained owners, no retry",why);receive.fault=1;}
/* Relaxed admission: after the guest's own world reset (new slot0 master
   generation) the remote enemy actor is gone with the old world. Start over
   from the initial state so the host's next published enemy (a party wipe
   respawns it with a new identity) is received and created again. The old
   pinned owner is left retained, never freed. */
static unsigned rebinds;
/* Relaxed admission: the host alone reset its world (an unrevived host's
   landmark return) and spawned a new enemy identity while this guest's world
   is unchanged. The first property packet for the new identity is held and
   names it; the controller tick then retires the old remote actor with the
   same original request (1ef7e0) the slot module uses, and restarts the
   receiver for the new identity. The old pinned owner stays retained. */
static uint64_t replace_ids[XCX_NATIVE_ENEMY_SLOTS],guest_retired_ids[XCX_NATIVE_ENEMY_SLOTS];
#define replace_id (replace_ids[xcx_native_enemy_slot()])
#define guest_retired_id (guest_retired_ids[xcx_native_enemy_slot()])
/* guest_retired_id is also set when this guest's own world reset retires the
   received enemy (V90 manual party wipe: without it the flow's received-enemy
   history stayed bound to the old identity and the first publication of the
   host's new enemy faulted the session). */
uint64_t xcx_native_enemy_receive_retired_id(void){return guest_retired_id;}
uint64_t xcx_native_enemy_receive_slot_id(void){return receive.id?receive.id:receive.dispatching?receive.dispatch_id:0;}
/* Every host enemy identity this guest retired (V98 manual: a second reset
   must still refuse the first one). */
static uint64_t guest_retired_set[XCX_NATIVE_RETIRED_IDS];static unsigned guest_retired_count,guest_retired_next;
static void guest_retire(uint64_t id){
    if(!id)return;
    guest_retired_id=id;
    for(unsigned i=0;i<guest_retired_count;i++)if(guest_retired_set[i]==id)return;
    guest_retired_set[guest_retired_next]=id;guest_retired_next=(guest_retired_next+1)%XCX_NATIVE_RETIRED_IDS;
    if(guest_retired_count<XCX_NATIVE_RETIRED_IDS)guest_retired_count++;
}
unsigned xcx_native_enemy_receive_retired_ids(uint64_t *ids,unsigned capacity){
    unsigned n=guest_retired_count<capacity?guest_retired_count:capacity;
    for(unsigned i=0;i<n;i++)ids[i]=guest_retired_set[i];
    return n;
}
static int guest_retired(uint64_t id){
    for(unsigned i=0;i<guest_retired_count;i++)if(id && guest_retired_set[i]==id)return 1;
    return 0;
}
static int relaxed_receive(void){const char *v=cfg_get("XCX_NATIVE_ADMISSION");return v && (!strcmp(v,"relaxed")||!strcmp(v,"passthrough"));}
static int relaxed_receive_rebind(Cpu *c,uint64_t controller){
    const char *v=cfg_get("XCX_NATIVE_ADMISSION");
    if(!v || (strcmp(v,"relaxed")&&strcmp(v,"passthrough")) || !receive.initialized || receive.closing || controller!=receive.controller ||
       !c || c!=kern_cpu())return 0;
    uint32_t slot0=0;if(!rd(MAIN(0x1df58d0)+0xc,&slot0,4) || !slot0 || slot0==receive.master_handle)return 0;
    rebinds++;
    rt_log("native remote enemy: world reset (master %08x -> %08x); previous enemy id %llx left retained; receive %u restarting",
        receive.master_handle,slot0,(unsigned long long)receive.id,rebinds);
    guest_retire(receive.id);replace_id=0;
    unsigned enabled=receive.enabled,combat=receive.combat;
    memset(&receive,0,sizeof receive);receive.enabled=enabled;receive.combat=combat;
    xcx_native_enemy_slot_bind_id(0);xcx_native_enemy_wire_reset();
    return 1;
}
static const char *owner_refusal(Cpu *c){
    if(!c||c!=kern_cpu())return "enemy guest CPU owner";
    if(!c->thread||!c->tpidr)return "enemy guest CPU thread/TLS absent";
    if(receive.owner!=plat_thread_id())return "enemy guest thread owner";
    if(receive.tls!=c->tpidr)return "enemy guest TLS changed";
    if(receive.thread!=(uint64_t)(uintptr_t)c->thread)return "enemy guest CPU thread changed";
    if(field(receive.controller,0)!=MAIN(0x1c56bc0))return "enemy guest controller type";
    if(field(receive.controller,0x18)!=receive.session)return "enemy guest controller session";
    if(field(receive.session,0x78)!=receive.manager)return "enemy guest session manager";
    if(field(receive.manager,0)!=MAIN(0x1ca1e68))return "enemy guest manager type";
    if(field(receive.manager,0x38)!=local_role)return "enemy guest manager role";
    if(field(receive.controller,0x10f0)!=receive.interface)return "enemy guest interface changed";
    if(field(receive.controller,0x10f8)!=receive.interface_control)return "enemy guest interface control changed";
    if(field(receive.interface,0)!=MAIN(0x1c55fe8))return "enemy guest interface type";
    return NULL;
}
static int owner(Cpu *c){return !owner_refusal(c);}
static const char *current_master_refusal(uint64_t *a,uint32_t *h,XcxCoopAreaSnapshot *area){
    unsigned char party[0x54],again[0x54];uint32_t flags;uint8_t cleanup;
    if(!rd(MAIN(0x1df58d0),party,sizeof party))return "enemy guest party read";
    /* V212: selector 0 (riding the Skell, 0x174d14) keeps the same master. */
    if(party[0x15]!=1||party[0x16]>1)return "enemy guest party readiness";
    memcpy(h,party+0xc,4);*a=resolve(*h);
    if(!*a)return "enemy guest master generation";
    if(!byte_is(*a,0xb4,2))return "enemy guest master type";
    if(word(*a,0x130)!=*h)return "enemy guest master handle";
    if(!half_is(*a,0x28e,0))return "enemy guest master character";
    if(!rd(*a+0xd0,&flags,4)||(flags&((1u<<6)|(1u<<16))))return "enemy guest master role flags";
    if(!rd(*a+0xd6,&cleanup,1)||(cleanup&6))return "enemy guest master cleanup flags";
    if(!xcx_coop_observe_area(MOD_MAIN_BASE,rd,area))return "enemy guest area observation";
    if(!rd(MAIN(0x1df58d0),again,sizeof again)||memcmp(party,again,sizeof party))return "enemy guest party changed";
    return NULL;
}
static const char *world_refusal_uncached(Cpu *c){
    uint64_t a;uint32_t h,map;XcxCoopAreaSnapshot area={0};
    const char *why=owner_refusal(c);if(why)return why;
    if(field(field(field(MAIN(0x1e0cc48),0),0x78),0xcf0)!=receive.controller)return "enemy guest world controller";
    if(!rd(MAIN(0x1f97dbc),&map,4))return "enemy guest map read";
    if(map!=receive.map)return "enemy guest map changed";
    why=current_master_refusal(&a,&h,&area);if(why)return why;
    if(a!=receive.master||h!=receive.master_handle)return "enemy guest master changed";
    if(memcmp(&area,&receive.area,sizeof area)){
        /* V282: in passthrough an area record that changes under the same
           master actor, handle and map is adopted, as coop_native_players.c
           does for both players ("area changed with the same master;
           adopted"). The guest's own quest scene changes it (run
           native-auto-v281-20261123-230415): refusing here quarantined all 64
           slots for the rest of the session while their copies were alive
           ("copies near ... ready 49"), and the boss the host then placed for
           the guest had "no free slot". A real world change replaces the
           master and is caught by the term above. */
        if(!xcx_native_passthrough())return "enemy guest area changed";
        static unsigned adopted;
        if(adopted<8){adopted++;rt_log("native remote enemy: area changed with the same master %08x and map; adopted (slot %u)",h,xcx_native_enemy_slot());}
        receive.area=area;
    }
    if(local_role==2&&!byte_is(receive.controller,0x10e9,0))return "enemy guest controller +10e9 not 0";
    if(local_role==2&&!byte_is(receive.interface,0x21,0))return "enemy guest interface +21 not 0";
    /* Original guest join45d3f4 emits event24;445d98 clears +20. Host
       completion event21 sets it instead. Keep the guest's native role. */
    /* the host keeps it 1 (its completion event21); the copies on the host follow that */
    if(!byte_is(receive.interface,0x20,local_role==1))return "enemy guest interface +20 not the role's";
    return NULL;
}
/* Step 3 (16 slots): the same verification for the same inputs within the
   same millisecond is reused (see coop_native_enemies.c world()). */
typedef struct WorldKey {Cpu *c;uint64_t ms,controller,session,manager,interface,interface_control,owner,tls,thread,master;
    uint32_t master_handle,map,live_map,slot0;uint8_t gate,interface_flags[2];XcxCoopAreaSnapshot area;} WorldKey;
static WorldKey world_key;static const char *world_reason;
static const char *world_refusal(Cpu *c){
    if(xcx_native_enemy_slots()<=1)return world_refusal_uncached(c);
    WorldKey k;memset(&k,0,sizeof k);
    (void)rd(MAIN(0x1f97dbc),&k.live_map,4);(void)rd(MAIN(0x1df58d0)+0xc,&k.slot0,4);
    (void)rd(receive.controller+0x10e9,&k.gate,1);(void)rd(receive.interface+0x20,k.interface_flags,2);
    k.c=c;k.ms=plat_now_ms();k.controller=receive.controller;k.session=receive.session;k.manager=receive.manager;
    k.interface=receive.interface;k.interface_control=receive.interface_control;k.owner=receive.owner;k.tls=receive.tls;
    k.thread=receive.thread;k.master=receive.master;k.master_handle=receive.master_handle;k.map=receive.map;k.area=receive.area;
    if(k.ms && !memcmp(&k,&world_key,sizeof k))return world_reason;
    world_reason=world_refusal_uncached(c);world_key=k;return world_reason;
}
static int world(Cpu *c){return !world_refusal(c);}
static int32_t flat_hp(const unsigned char *values,unsigned offset){int32_t n;memcpy(&n,values+offset,4);return n;}
/* Milestone 1: the shared enemy's part count (bound from its first active
   publication; the default Tyrant has 3). Unknown counts never pass. */
static unsigned part_count(void){int n=xcx_native_enemy_spec_parts();return n>=0?(unsigned)n:XCX_NATIVE_ENEMY_PARTS_MAX+1;}
/* V256 (docs/native-adapter-audit-20261123.md, stage 3). In passthrough the
   guest does not keep a second copy of the host enemy's values. "Active"
   is what the original object itself says: an owner (key 0) and a present
   HP (key 7), which the original writes when the enemy has left its
   constructor state. */
static int native_receive(void){return xcx_native_passthrough();}
static int active_values(uint64_t object){
    if(native_receive())return field(object,0x58)==other_peer()&&byte_is(object,0x260,1);   /* owner key: whose enemy it is */
    uint64_t parts_count;uint8_t hp_present;
    uint32_t hp;
    int32_t part_hp[XCX_NATIVE_ENEMY_PARTS_MAX],state;
    if(!(field(object,0x58)==1&&byte_is(object,0x340,1)&&
        rd(object+0x344,&state,4)&&state==xcx_native_enemy_spec_full_state()&&
        rd(object+0x260,&hp_present,1)&&hp_present==1&&rd(object+0x264,&hp,4)&&
        rd(object+0x2a8,&parts_count,8)&&parts_count==part_count()&&rd(object+0x268,part_hp,sizeof part_hp)))return 0;
    /* Relaxed (milestone 1): a broken part (HP 0) is ordinary native state. */
    for(unsigned i=0;i<part_count();i++)if(part_hp[i]<0 || (!part_hp[i] && !relaxed_receive()))return 0;
    if(!receive.combat||!receive.ready)return xcx_native_enemy_spec_full(hp);
    if(!receive.accepted.valid)return 0;
    const unsigned char *low=receive.dispatching?receive.staged.current:receive.accepted.current;
    if(hp<(uint32_t)xcx_native_enemy_hp_floor() || hp>(uint32_t)flat_hp(receive.accepted.current,80) || hp<(uint32_t)flat_hp(low,80))return 0;
    for(unsigned i=0;i<part_count();i++)if(part_hp[i]>flat_hp(receive.accepted.current,84+4*i)||
        part_hp[i]<flat_hp(low,84+4*i))return 0;
    return 1;
}
static int construction_values(uint64_t object){
    uint64_t parts_count;
    return field(object,0x58)==UINT64_MAX&&byte_is(object,0x260,0)&&
        rd(object+0x2a8,&parts_count,8)&&!parts_count&&byte_is(object,0x2f0,0)&&
        byte_is(object,0x340,0)&&byte_is(object,0x388,0);
}
static int object_owned(uint64_t object,uint64_t control,uint64_t id){
    uint64_t strong,record=field(object,0x38),record_control=field(object,0x40),record_strong;
    uint8_t removed,ready;uint32_t token=word(object,0x60);
    /* V256: identity only (the object, its control block, the manager, the
       host's id, the registered record). Map, descriptor, scale, level, HP
       and parts are the original's values, not conditions of ours. */
    if(native_receive())return pointer(control)&&object==control+0x20&&field(control,0)==MAIN(0x1c56aa8)&&
        rd(control+8,&strong,8)&&strong<=0x100000&&field(object,0)==MAIN(0x1c557f8)&&
        field(object,8)==object&&field(object,0x10)==control&&field(object,0x18)==receive.manager+0x28&&
        field(object,0x20)==id&&id&&(id>>48)==other_peer()&&field(object,0x28)==other_peer()&&byte_is(object,0x30,0)&&
        pointer(record_control)&&record==record_control+0x20&&field(record,0)==id&&
        rd(record_control+8,&record_strong,8)&&record_strong<=0x100000&&half_is(record,8,4)&&
        rd(record+0xc,&removed,1)&&!(removed&2);
    return pointer(control)&&object==control+0x20&&field(control,0)==MAIN(0x1c56aa8)&&
        rd(control+8,&strong,8)&&strong<=0x100000&&field(object,0)==MAIN(0x1c557f8)&&
        field(object,8)==object&&field(object,0x10)==control&&field(object,0x18)==receive.manager+0x28&&
        field(object,0x20)==id&&id&&(id>>48)==other_peer()&&field(object,0x28)==other_peer()&&byte_is(object,0x30,0)&&
        rd(object+0x48,&ready,1)&&ready<=1&&pointer(record_control)&&record==record_control+0x20&&
        field(record,0)==id&&rd(record_control+8,&record_strong,8)&&record_strong<=0x100000&&
        half_is(record,8,4)&&half_is(MAIN(0x1d869cc),0,4)&&rd(record+0xc,&removed,1)&&!(removed&2)&&
        token&&token<=0x7ffffu&&half_is(object,0x64,1)&&(xcx_native_enemy_slot_natural()?((half_is(object,0xa8,receive.map)||half_is(object,0xa8,0))&&word(object,0xa8)>>16<=15):
         (half_is(object,0xa8,receive.map)&&half_is(object,0xaa,0)))&&(xcx_native_enemy_slot_natural()||half_is(object,0x218,0))&&half_is(object,0x21a,xcx_native_enemy_spec_data())&&
        /* Native descriptor getters consume ordinal/data/level; +21f is padding. */
        word(object,0x180)==xcx_native_enemy_spec_scale()&&byte_is(object,0x21e,xcx_native_enemy_spec_level())&&
        (active_values(object)||(!receive.active&&!receive.attempted&&construction_values(object)));
}
typedef struct {
    uint64_t array,cached,descriptors[XCX_NATIVE_ENEMY_PARTS_MAX],wire_count;
    uint32_t handle,count;
    int32_t hp[XCX_NATIVE_ENEMY_PARTS_MAX],maximum[XCX_NATIVE_ENEMY_PARTS_MAX],wire_hp[XCX_NATIVE_ENEMY_PARTS_MAX],state,state_maximum,wire_state;
} PartSnapshot;
/* Original1ff244 iterates the LOCAL part component count, not the replicated
   count. Equal native/wire HP skips1c5380 and its break/regrowth side effects.
   Likewise equal bank2 state skips1cca44. Read all values twice on this owner
   and pin each native row's descriptor/maxima after successful creation. */
static int parts_sample(PartSnapshot *out){
    PartSnapshot s={0};uint64_t current;
    if(!pointer(receive.parts)||!rd(receive.actor+0x208,&current,8)||current!=receive.parts||
       field(receive.parts,0)!=MAIN(0x1c30c18)||!rd(receive.parts+8,&s.handle,4)||s.handle!=receive.handle||
       !rd(receive.parts+0x10,&s.cached,8)||(s.cached&&s.cached!=receive.actor)||
       !rd(receive.parts+0xd0,&s.array,8)||!pointer(s.array)||!rd(receive.parts+0xd8,&s.count,4)||s.count!=part_count()||
       !rd(receive.object+0x2a8,&s.wire_count,8)||s.wire_count!=part_count()||
       !rd(receive.object+0x268,s.wire_hp,sizeof s.wire_hp)||
       !rd(receive.battle+0x268,&s.state,4)||s.state!=xcx_native_enemy_spec_full_state()||
       !rd(receive.battle+0x26c,&s.state_maximum,4)||s.state_maximum<s.state||
       !rd(receive.object+0x344,&s.wire_state,4)||s.wire_state!=s.state)return 0;
    for(unsigned i=0;i<part_count();i++){
        uint64_t row=s.array+(uint64_t)i*0x4f0;
        if(!rd(row,&s.descriptors[i],8)||!rd(row+0xc,&s.hp[i],4)||!rd(row+0x10,&s.maximum[i],4)||
           s.hp[i]<0||(!s.hp[i]&&!relaxed_receive())||s.hp[i]>s.maximum[i])return 0;
        if(receive.combat&&receive.ready){
            int32_t target=flat_hp(receive.accepted.current,84+4*i);uint32_t effects;
            if(!receive.accepted.valid||s.wire_hp[i]!=target||target<0||(!target&&!relaxed_receive())||
               (s.hp[i]!=receive.applied_parts[i]&&s.hp[i]!=target)||
               target>s.hp[i]||!rd(row+0x478,&effects,4)||
               (target!=s.hp[i]&&effects))return 0;
        }else if(s.hp[i]!=s.maximum[i]||s.hp[i]!=s.wire_hp[i])return 0;
    }
    *out=s;return 1;
}
static int parts_owned(int pin){
    PartSnapshot first,again;
    if(!parts_sample(&first)||!parts_sample(&again)||first.array!=again.array||first.cached!=again.cached||
       first.handle!=again.handle||first.count!=again.count||first.wire_count!=again.wire_count||
       first.state!=again.state||first.state_maximum!=again.state_maximum||first.wire_state!=again.wire_state||
       memcmp(first.descriptors,again.descriptors,sizeof first.descriptors)||
       memcmp(first.hp,again.hp,sizeof first.hp)||memcmp(first.maximum,again.maximum,sizeof first.maximum)||
       memcmp(first.wire_hp,again.wire_hp,sizeof first.wire_hp))return 0;
    if(pin){
        if(receive.parts_pinned)return 0;
        receive.parts_array=first.array;receive.state_maximum=first.state_maximum;
        memcpy(receive.part_descriptors,first.descriptors,sizeof first.descriptors);
        memcpy(receive.part_maxima,first.maximum,sizeof first.maximum);receive.parts_pinned=1;
        receive.applied_hp=xcx_native_enemy_spec_max_hp();memcpy(receive.applied_parts,first.hp,sizeof first.hp);
    }
    return receive.parts_pinned&&first.array==receive.parts_array&&first.state_maximum==receive.state_maximum&&
        !memcmp(first.descriptors,receive.part_descriptors,sizeof first.descriptors)&&
        !memcmp(first.maximum,receive.part_maxima,sizeof first.maximum);
}
static int body_owned(void){
    int32_t hp; if(!rd(receive.battle+0x250,&hp,4))return 0;
    if(!receive.combat||!receive.ready)return xcx_native_enemy_spec_full(hp);
    return receive.accepted.valid&&hp>=xcx_native_enemy_hp_floor()&&
        (hp==receive.applied_hp||hp==flat_hp(receive.accepted.current,80));
}
static void confirm_applied(void){
    if(!receive.combat||!receive.ready||!receive.accepted.valid)return;
    int32_t hp;PartSnapshot s;
    if(!rd(receive.battle+0x250,&hp,4)||hp!=flat_hp(receive.accepted.current,80)||!parts_sample(&s))return;
    for(unsigned i=0;i<part_count();i++)if(s.hp[i]!=flat_hp(receive.accepted.current,84+4*i))return;
    if(receive.applying)rt_log("native remote enemy: native HP applied %d -> %d parts %d,%d,%d",
        receive.applied_hp,hp,s.hp[0],s.hp[1],s.hp[2]);
    receive.applied_hp=hp;memcpy(receive.applied_parts,s.hp,sizeof s.hp);receive.applying=0;
}
static int actor_owned(int retiring){
    uint32_t flags;uint8_t cleanup,enabled;uint64_t cached;int32_t state,state_maximum;
    /* V256: identity only (handle, actor, its remote role, and the object,
       component and battle it was created with). */
    if(native_receive())return resolve(receive.handle)==receive.actor&&field(receive.actor,0)==MAIN(0x1c33200)&&
        byte_is(receive.actor,0xb4,5)&&word(receive.actor,0x130)==receive.handle&&
        rd(receive.actor+0xd0,&flags,4)&&(flags&(1u<<6))&&   /* V354: bit 16 is the enemy's own state (coop_native_enemies.c actor_owned) */
        rd(receive.actor+0xd6,&cleanup,1)&&!(cleanup&4)&&(retiring||!(cleanup&2))&&
        field(receive.actor,0x1c8)==receive.object&&field(receive.actor,0x1d0)==receive.control&&
        field(receive.actor,0x1d8)==receive.component&&field(receive.component,0)==MAIN(0x1c33958)&&
        word(receive.component,8)==receive.handle&&field(receive.component,0x10)==receive.actor&&
        field(receive.actor,0x200)==receive.battle&&field(receive.battle,0)==MAIN(0x1c31748)&&
        word(receive.battle,8)==receive.handle;
    return resolve(receive.handle)==receive.actor&&field(receive.actor,0)==MAIN(0x1c33200)&&
        byte_is(receive.actor,0xb4,5)&&word(receive.actor,0x130)==receive.handle&&half_is(receive.actor,0x28c,xcx_native_enemy_spec_data())&&
        rd(receive.actor+0xd0,&flags,4)&&(flags&(1u<<6))&&   /* V354: bit 16 is the enemy's own state (coop_native_enemies.c actor_owned) */
        rd(receive.actor+0xd6,&cleanup,1)&&!(cleanup&4)&&(retiring||!(cleanup&2))&&
        field(receive.actor,0x1c8)==receive.object&&field(receive.actor,0x1d0)==receive.control&&
        field(receive.actor,0x1d8)==receive.component&&field(receive.component,0)==MAIN(0x1c33958)&&
        word(receive.component,8)==receive.handle&&field(receive.component,0x10)==receive.actor&&
        byte_is(receive.component,0x20,0)&&rd(receive.component+0x60,&enabled,1)&&enabled<=1&&
        pointer(field(receive.actor,0x1f0))&&field(receive.actor,0x200)==receive.battle&&
        field(receive.battle,0)==MAIN(0x1c31748)&&word(receive.battle,8)==receive.handle&&
        rd(receive.battle+0x10,&cached,8)&&(!cached||cached==receive.actor)&&
        half_is(receive.battle,0x3e3e,xcx_native_enemy_spec_level())&&body_owned()&&
        (int32_t)word(receive.battle,0x254)==xcx_native_enemy_spec_max_hp()&&
        rd(receive.battle+0x268,&state,4)&&state==xcx_native_enemy_spec_full_state()&&
        rd(receive.battle+0x26c,&state_maximum,4)&&state_maximum>=state&&
        (!receive.parts_pinned||parts_owned(0));
}
/* Milestone 2: the host's natural enemy died. Its accepted HP reached 0
   (the host's own killing-blow publication), or the copy's actor is gone.
   The copy's death and cleanup are the game's own; this slot follows them
   without its living-enemy shape checks and frees itself once the copy is
   gone. */
static unsigned remote_deaths;
static uint64_t remote_dead_ids[XCX_NATIVE_RETIRED_IDS];static unsigned remote_dead_count,remote_dead_next;
static void remote_dead_id(uint64_t id){
    if(!id)return;
    for(unsigned i=0;i<remote_dead_count;i++)if(remote_dead_ids[i]==id)return;
    remote_dead_ids[remote_dead_next]=id;remote_dead_next=(remote_dead_next+1)%XCX_NATIVE_RETIRED_IDS;
    if(remote_dead_count<XCX_NATIVE_RETIRED_IDS)remote_dead_count++;
}
int xcx_native_enemy_receive_natural_dead_id(uint64_t id){
    for(unsigned i=0;i<remote_dead_count;i++)if(id && remote_dead_ids[i]==id)return 1;
    return 0;
}
unsigned xcx_native_enemy_receive_natural_dead_ids(uint64_t *ids,unsigned capacity){
    unsigned n=remote_dead_count<capacity?remote_dead_count:capacity;
    for(unsigned i=0;i<n;i++)ids[i]=remote_dead_ids[i];
    return n;
}
/* Milestone 2: the host's original removal of id passes inbound when id is a
   natural enemy this guest received (bound to a natural slot) or one whose
   death it followed. */
int xcx_native_enemy_receive_natural_removal(uint64_t id){
    if(!id || (id>>48)!=other_peer())return 0;
    for(unsigned i=0;i<remote_dead_count;i++)if(remote_dead_ids[i]==id)return 1;
    for(unsigned s=1;s<xcx_native_enemy_slots();s++)if(receives[s].enabled&&receives[s].id==id){
        unsigned previous=xcx_native_enemy_slot_select(s);int natural=xcx_native_enemy_slot_natural();
        xcx_native_enemy_slot_select(previous);return natural;
    }
    return 0;
}
/* A copy that is not ready yet ends the same way when its actor is gone or the
   host's removal reached its record. The host removes an enemy that leaves its
   range whether or not this game has started the copy's model (after a fast
   travel the copies of a whole area are created in one update and the host is
   already moving on). Such a slot used to wait for "ready" for good: the
   original retired the actor and took it off its remote-enemy list, the slot
   still counted it (tracked_others), and creation_capacity(), which wants the
   list's used count to equal that number, refused every later copy in every
   slot until a world reset or a new session cleared the slots. Only the HP
   terms wait for a ready copy: before activation its HP is not yet a fact. */
static int remote_dead(void){
    if(!xcx_native_enemy_death_allowed() || !receive.attempted)return 0;
    if(resolve(receive.handle)!=receive.actor)return 1;
    /* The host's original removal (its multiplayer death signal; the host's
       object keeps its last HP) unregistered or flagged this copy's record. */
    uint64_t record=field(receive.object,0x38);uint8_t removed=0;
    if(!record || (rd(record+0xc,&removed,1) && (removed&2)))return 1;
    if(!receive.ready)return 0;
    int32_t hp=1;
    return (receive.accepted.valid && receive.accepted.current[76] && flat_hp(receive.accepted.current,80)<=0) ||
        (field(receive.actor,0x200)==receive.battle && rd(receive.battle+0x250,&hp,4) && hp<=0);
}
static void battle_start_dead(uint64_t id);
static int remote_dying(void){
    if(receive.dying)return 1;
    if(!remote_dead())return 0;
    uint64_t now=plat_now_ms();receive.dying=now?now:1;remote_deaths++;remote_dead_id(receive.id);
    battle_start_dead(receive.id);
    int present=resolve(receive.handle)==receive.actor;
    if(!receive.ready)rt_log("native remote enemy: slot %u id %llx left before its copy was ready; the slot follows the original removal as for a ready copy",
        xcx_native_enemy_slot(),(unsigned long long)receive.id);
    rt_log("native remote enemy: REMOTE NATURAL ENEMY DIED slot %u id %llx handle %x actor %llx present %d record %llx HP %d accepted %d; original death and cleanup continue (deaths %u)",
        xcx_native_enemy_slot(),(unsigned long long)receive.id,receive.handle,(unsigned long long)receive.actor,present,(unsigned long long)field(receive.object,0x38),
        present?(int32_t)word(receive.battle,0x250):-1,receive.accepted.valid?flat_hp(receive.accepted.current,80):-1,remote_deaths);
    return 1;
}
static const char *prepare_refusal(uint64_t id){
    if(!receive.enabled)return "enemy guest disabled";
    if(!receive.initialized)return receive.init_refusal?receive.init_refusal:"enemy guest not initialized";
    if(receive.closing)return "enemy guest closing";
    if(receive.fault)return "enemy guest quarantined";
    if(receive.retired)return "enemy guest retired";
    if(!id||(id>>48)!=other_peer())return "enemy guest host ID";
    if(receive.id&&receive.id!=id){
        if(!relaxed_receive())return "enemy guest ID changed";
        if(guest_retired(id))return "enemy guest retired host identity";
        if(!replace_id){replace_id=id;rt_log("native remote enemy: host published new enemy id %llx while %llx is current; replacement pending",
            (unsigned long long)id,(unsigned long long)receive.id);}
        return "enemy guest replacement pending";
    }
    const char *why=world_refusal(kern_cpu());if(why)return why;
    if(!fresh(receive.master_ms))return "enemy guest master sample stale";
    /* Milestone 2: the host's last publications of a dying enemy pass to the
       original RX; the copy's own death changes its shape. */
    if(receive.dying)return receive.pinned&&receive.id==id?NULL:"enemy guest dying";
    if(receive.object&&!object_owned(receive.object,receive.control,id))return "enemy guest object lifetime/values";
    if(receive.attempted&&!actor_owned(0))return "enemy guest actor lifetime/values";
    return NULL;
}
static int prepared(uint64_t id){return !prepare_refusal(id);}
int xcx_native_enemy_receive_prepare(uint64_t id,uint32_t *map){
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire)){
        atomic_store_explicit(&prepare_failure,"enemy guest receiver busy",memory_order_relaxed);return 0;
    }
    const char *why=prepare_refusal(id);if(!why&&map)*map=receive.map;
    atomic_store_explicit(&prepare_failure,why?why:"none",memory_order_relaxed);
    atomic_flag_clear_explicit(&busy,memory_order_release);return !why;
}
const char *xcx_native_enemy_receive_prepare_refusal(void){return atomic_load_explicit(&prepare_failure,memory_order_relaxed);}
static int terminal_binding_seed(Cpu *c,XcxNativeEnemyTerminalBinding *s){
    if(!receive.enabled||!receive.initialized||!receive.pinned||!receive.ready||!receive.parts_pinned||
       receive.closing||receive.retiring||receive.retired||receive.fault||receive.applying||receive.dispatching||
       !receive.accepted.valid||receive.accepted.native_id!=receive.id||!world(c)||
       !fresh(receive.master_ms)||!fresh(receive.actor_ms))return 0;
    uint32_t token;memcpy(&token,receive.accepted.initial+8,4);
    *s=(XcxNativeEnemyTerminalBinding){.controller=receive.controller,.session=receive.session,
        .manager=receive.manager,.actor=receive.actor,.component=receive.component,.battle=receive.battle,
        .object=receive.object,.control=receive.control,.id=receive.id,.owner_thread=receive.owner,
        .tls=receive.tls,.thread=receive.thread,.role=2,.handle=receive.handle,.token=token,.map=receive.map};
    return 1;
}
int xcx_native_enemy_receive_terminal_binding(Cpu *c,unsigned enabled,XcxNativeEnemyTerminalBinding *out){
    if(!out)return 0;memset(out,0,sizeof *out);if(enabled!=1)return 0;
    XcxNativeEnemyTerminalBinding before={0},after={0},sample={0};
    if(!terminal_binding_seed(c,&before)||!xcx_native_enemy_terminal_binding_snapshot(&before,rd,&sample)||
       !terminal_binding_seed(c,&after)||memcmp(&before,&after,sizeof before))return 0;
    *out=sample;return 1;
}
int xcx_native_enemy_receive_combat_binding(Cpu *c,XcxNativeEnemyCombatBinding *out){
    if(!out)return 0;
    memset(out,0,sizeof *out);
    /* V114: a pending HP application does not withdraw the binding while the
       verified paused world defers it (enemy actions and counters arriving
       during the map were refused and wedged the reliable stream).
       V122 (relaxed): nor at any other time. V121 enemy 2042 fight: the
       binding refused while a host HP target was pending, so the status
       consumer that completes that application was held too - a deadlock
       that refused the enemy's damage and wedged the reliable stream. The
       binding reports the current battle HP; ownership checks remain. */
    if(!receive.ready||(!receive.parts_pinned&&!receive.parts_unverified)||receive.retiring||
       (receive.applying&&!relaxed_receive()&&!xcx_native_players_paused_since(plat_now_ms()))||!world(c)||
       !fresh(receive.actor_ms)||!prepared(receive.id))return 0;
    *out=(XcxNativeEnemyCombatBinding){.controller=receive.controller,.session=receive.session,
        .id=receive.id,.object=receive.object,.control=receive.control,.actor=receive.actor,
        .battle=receive.battle,.handle=receive.handle,.hp=(int32_t)word(receive.battle,0x250),
        .max_hp=(int32_t)word(receive.battle,0x254),.ready=1};
    return 1;
}
void xcx_native_enemy_receive_register(void){
    const char *mode=cfg_get("XCX_NATIVE_ENEMIES");
    local_role=mode&&!strcmp(mode,"receive")?2u:mode&&!strcmp(mode,"spawn")&&xcx_native_guest_enemies_shared()?1u:0u;
    receive.enabled=local_role!=0;
    const char *combat=cfg_get("XCX_NATIVE_COMBAT");receive.combat=combat&&!strcmp(combat,"living");
    unsigned combat_on=receive.combat;   /* receive is the current slot, which the loop rewrites */
    for(unsigned s=0;s<XCX_NATIVE_ENEMY_SLOTS;s++){
        /* the guest copies into the host's slots, the host into the guest's */
        int theirs=local_role==1?xcx_native_enemy_slot_guests(s):!xcx_native_enemy_slot_guests(s);
        receives[s].enabled=s<xcx_native_enemy_slots()&&theirs&&local_role;receives[s].combat=combat_on;
    }
    if(local_role==1)rt_log("native remote enemy: the host copies the guest's own shared enemies into slots %u to %u",
        (unsigned)XCX_NATIVE_GUEST_SLOT_FIRST,(unsigned)XCX_NATIVE_ENEMY_SLOTS-1);
    if(receive.enabled)rt_log("native remote enemy: isolated host-owned enemy receiver enabled; living HP %s",receive.combat?"enabled":"disabled");
    if(receive.enabled)xcx_native_enemy_packet_relaxed_parts(relaxed_receive());
}
static int stage_valid(const XcxNativeEnemyBaseline *next,uint64_t id){
    if(native_receive())return 1;
    if(!next||next->valid!=1||next->native_id!=id||next->max_hp!=xcx_native_enemy_spec_max_hp())return 0;
    if(next->effect_seen){
        uint64_t host=0,guest=0;
        if(!receive.ready || !xcx_native_enemy_status22_authority(id,&host,&guest,NULL))return 0;
        uint64_t source;memcpy(&source,next->effect_row+8,8);
        if(source!=host && source!=guest && !(source==0 && relaxed_receive()))return 0;
    }
    if(!receive.ready)return !next->current[76]||xcx_native_enemy_spec_full(flat_hp(next->current,80));
    if(receive.dying)return receive.accepted.valid&&(!next->current[76]||(flat_hp(next->current,80)>=0&&
        flat_hp(next->current,80)<=flat_hp(receive.accepted.current,80)));
    if(!receive.accepted.valid||!next->current[76]||flat_hp(next->current,80)<xcx_native_enemy_hp_floor()||
       flat_hp(next->current,80)>flat_hp(receive.accepted.current,80))return 0;
    uint64_t count;memcpy(&count,next->current+148,8);if(count!=part_count())return 0;
    for(unsigned i=0;i<part_count();i++)if(flat_hp(next->current,84+4*i)<0||(!flat_hp(next->current,84+4*i)&&!relaxed_receive())||
        flat_hp(next->current,84+4*i)>flat_hp(receive.accepted.current,84+4*i))return 0;
    /* Wait for the ordinary component to confirm the preceding target.
       Relaxed (V114): not while the verified paused world (map or menu)
       cannot run that component; the HP only falls (checked above) and the
       component applies the latest accepted target when the world resumes.
       V112 automated guest map: the next host enemy update failed PRE and
       closed the guest's backend. */
    /* V123 (relaxed): never wait. V122 enemy 2042 fight: the pending target
       was applied between RECEIVE and PRE, the wait refused the next update
       at PRE and the guest's backend closed. HP stays monotonic and bounded. */
    if(receive.applying&&memcmp(next->current,receive.accepted.current,XCX_NATIVE_ENEMY_VALUES)&&
       !relaxed_receive()&&!xcx_native_players_paused_since(plat_now_ms()))return 0;
    return 1;
}
static int staged_object_matches(void){
    const unsigned char *v=receive.staged.current;uint64_t count,owner,counter;uint8_t present;
    memcpy(&owner,v,8);memcpy(&count,v+148,8);memcpy(&counter,v+164,8);
    if(field(receive.object,0x58)!=owner||!rd(receive.object+0x260,&present,1)||present!=v[76]||
       (present&&word(receive.object,0x264)!=(uint32_t)flat_hp(v,80))||field(receive.object,0x2a8)!=count||count>XCX_NATIVE_ENEMY_PARTS_MAX)return 0;
    for(unsigned i=0;i<count;i++)if(word(receive.object,0x268+4*i)!=(uint32_t)flat_hp(v,84+4*i))return 0;
    if(!rd(receive.object+0x2f0,&present,1)||present!=v[156]||
       (present&&field(receive.object,0x2f8)!=counter)||!rd(receive.object+0x340,&present,1)||present!=v[172]||
       (present&&word(receive.object,0x344)!=(uint32_t)flat_hp(v,176)))return 0;
    return xcx_native_enemy_status22_object(receive.object,&receive.staged,NULL);
}
static int natural_record_removing(uint64_t object,uint64_t id);
int xcx_native_enemy_receive_dispatch(Cpu *c,uint64_t id,unsigned phase,int success,const XcxNativeEnemyBaseline *next){
    if(!receive.enabled)return 0;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    int r=0;
    if(phase==2){
        /* Milestone 1 step 2: another slot of the same carrier refused its
           stage, so this staged dispatch is withdrawn before native RX. */
        receive.dispatching=0;r=1;
    }else if(!phase){
        if(!receive.dispatching&&owner(c)&&prepared(id)&&(!receive.combat||stage_valid(next,id))){
            if(receive.combat)receive.staged=*next;
            receive.dispatching=1;receive.dispatch_id=id;receive.readers=0;r=1;
        }
    }else if(receive.dispatching){
        if(success&&id==receive.dispatch_id&&world(c)&&receive.pinned&&receive.id==id&&
           (receive.dying||natural_record_removing(receive.object,id)||
            (object_owned(receive.object,receive.control,id)&&(!receive.combat||staged_object_matches())))){
            if(receive.combat){
                receive.accepted=receive.staged;
                if(receive.ready){
                    receive.applying=flat_hp(receive.accepted.current,80)!=receive.applied_hp;
                    for(unsigned i=0;i<part_count();i++)if(flat_hp(receive.accepted.current,84+4*i)!=receive.applied_parts[i])receive.applying=1;
                }
            }
            r=1;
        }
        else{
            static unsigned notes;
            if(xcx_native_passthrough_note(&notes,"enemy dispatch outcome","native type4 dispatch outcome"))r=1;
            else fail("native type4 dispatch outcome");
        }
        receive.dispatching=0;
    }
    atomic_flag_clear_explicit(&busy,memory_order_release);return r;
}
/* V174 (V173 manual): applying the host's final update of an enemy retired
   alive (record flags 2) makes the original receiver mark this copy's type4
   record removed (+0xc bit 2) - the game's own removal. On a natural slot
   that is not an ownership failure; remote_dead() then retires the copy. */
static int natural_record_removing(uint64_t object,uint64_t id){
    uint8_t removed=0;uint64_t record;
    if(!xcx_native_enemy_slot_natural()||!id||field(object,0x20)!=id)return 0;
    record=field(object,0x38);
    return !record||(rd(record+0xc,&removed,1)&&(removed&2));
}
static int post_read_one(Cpu *c){
    if(!receive.enabled||!receive.dispatching||receive.dying)return 0;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))rt_fatal("native remote enemy: reentrant post-reader");
    uint64_t object=c->x[0],control=field(object,0x10);
    if(receive.pinned&&object==receive.object&&control==receive.control&&natural_record_removing(object,receive.dispatch_id)){
        static unsigned removing_reports;
        if(removing_reports<16){removing_reports++;
            rt_log("native remote enemy: host's final update removes natural enemy %llx natively (record flags); original removal continues",
                (unsigned long long)receive.dispatch_id);}
        atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
    }
    if(c->x[30]!=MAIN(0x3b00d8)||!world(c)||receive.fault||receive.closing||
       !object_owned(object,control,receive.dispatch_id)||
       (receive.object&&(object!=receive.object||control!=receive.control))){
        /* Passthrough: our observer does not touch this read; the original
           post-read continues on its own. */
        static unsigned notes;
        if(xcx_native_passthrough_note(&notes,"enemy post-reader","unexpected owned post-reader tuple")){
            atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
        }
        rt_fatal("native remote enemy: unexpected owned post-reader tuple");
    }
    if(!receive.pinned){
        if(call(c,MAIN(0x1732d30),1,control,0,0)!=control)rt_fatal("native remote enemy: post-reader strong pin failed");
        receive.object=object;receive.control=control;receive.id=receive.dispatch_id;receive.pinned=1;
        xcx_native_enemy_slot_bind_id(receive.id);
        rt_log("native remote enemy: received type4 object pinned id %llx; waiting for native typed publication",(unsigned long long)receive.id);
    }
    if(!receive.active&&active_values(object)){
        receive.active=1;rt_log("native remote enemy: active host properties received; actor creation eligible");
    }
    receive.readers++;
    atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
}
/* Original37dfec uses a64-entry one-based free stack without an empty check.
   This experiment accepts only its initially empty tracking list. */
/* Milestone 1 step 2: other slots' remote actors already on the list. */
static unsigned tracked_others(void){
    unsigned n=0,self=xcx_native_enemy_slot();
    for(unsigned s=0;s<xcx_native_enemy_slots();s++)if(s!=self&&receives[s].attempted&&!receives[s].retired)n++;
    return n;
}
static int creation_capacity(Cpu *c){
    uint64_t ring=MAIN(0x1dc1868)+0x18010,count,head,slot_actor;uint32_t generation,pool[2],again[2],pending,heap_busy;
    uint16_t index;uint8_t tracking,links[2],heap_ready;unsigned char stack[0x2400];
    uint64_t tracker=field(field(MAIN(0x1dfc490),0),0x88),actor_queue=field(MAIN(0x1fefcb0),0);
    /* The one-based free stack's top is entry pool[0]; the used list holds
       exactly the other slots' actors (none for the first or only enemy). */
    unsigned others=tracked_others();
    if(!pointer(tracker)||!rd(tracker+0x108c,pool,8)||pool[1]!=others||pool[0]!=XCX_NATIVE_REMOTE_ENEMY_LIST-others||
       !rd(tracker+0xe45,links,2)||(others?(!links[0]||!links[1]):(links[0]||links[1]))||
       !rd(tracker+0x1048+pool[0],&tracking,1)||!tracking||tracking>XCX_NATIVE_REMOTE_ENEMY_LIST||
       !rd(tracker+0x108c,again,8)||memcmp(pool,again,8)||
       word(receive.controller,0x83f4)!=256||word(receive.controller,0x83f8)||
       !rd(field(receive.controller,8)+0xc98,&pending,4)||pending||!actor_queue||!rd(actor_queue+0x40,&pending,4)||pending||
       c->sp<0x12400||(c->sp&15)||!rd(c->sp-sizeof stack,stack,sizeof stack)||
       !rd(ring+0x2000,&count,8)||!count||count>4096||!rd(ring+0x2008,&head,8)||head>=4096||
       !rd(ring+2*head,&index,2)||index>=4096||
       !rd(MAIN(0x1dc1868)+24*(uint64_t)index+0x10,&slot_actor,8)||slot_actor||
       !rd(MAIN(0x1dc1868)+24*(uint64_t)index+0x20,&generation,4)||generation||
       !rd(MAIN(0x478ce60),&heap_busy,4)||heap_busy||!rd(MAIN(0x278ce44),&heap_ready,1)||!heap_ready)return 0;
    if(!rt_dispatch_lookup(MAIN(0x124360))||!rt_dispatch_lookup(MAIN(0x45a3e0))||
       !rt_dispatch_lookup(SDK(0x5b79f0)))return 0;
    receive.tracker=tracker;receive.tracking_index=tracking;receive.tracker_free=pool[0];receive.tracker_used=pool[1];return 1;
}
static void create_actor(Cpu *c){
    /* Original factory/deferred typed publication precede active properties.
       Retain that object, but never attach an actor to absent constructor HP. */
    if(!receive.active||!active_values(receive.object))return;
    uint64_t typed=field(field(MAIN(0x1d55f48),0),0);
    uint64_t source=field(MAIN(0x1d59838),0),table;uint8_t initialized;uint32_t bank0,bank1,count;
    /* The original final initializer may consume source bank0. Preserve the
       host experiment's empty-bank constraint on the receiving world too. */
    if(!rd(field(MAIN(0x1d59830),0),&initialized,1)||!(initialized&1)||!pointer(source)||!rd(source+0x100,&table,8))return;
    if(table){
        if(!rd(source+0x10,&bank0,4)||!rd(source+0x88,&bank1,4))return;
        if(!bank0){if(!rd(source+0x80,&count,4)||count)return;}
        else if(!bank1){if(!rd(source+0xf8,&count,4)||count)return;}
    }
    if(!typed||typed!=field(MAIN(0x1fefb88),0)||!creation_capacity(c))return;
    if(!receive.scratch)receive.scratch=mem_kernel_alloc(0x100,16);
    if(!receive.scratch){fail("creation scratch");return;}
    memset(receive.scratch,0,0x100);
    (void)call(c,MAIN(0x45a3e0),2,typed,receive.id,(uint64_t)(uintptr_t)receive.scratch);
    uint64_t object,control;memcpy(&object,receive.scratch,8);memcpy(&control,receive.scratch+8,8);
    if(control)(void)call(c,SDK(0x5b79f0),1,control,0,0);
    if(!object&&!control)return;
    if(object!=receive.object||control!=receive.control||!world(c)||!object_owned(object,control,receive.id)){
        fail("typed enemy lookup");return;
    }
    memset(receive.scratch,0,0x100);uint32_t token=word(object,0x60);uint16_t data=xcx_native_enemy_spec_data(),scale=(uint16_t)xcx_native_enemy_spec_scale(),level=xcx_native_enemy_spec_level();
    memcpy(receive.scratch,&receive.id,8);memcpy(receive.scratch+8,&token,4);
    memcpy(receive.scratch+0x1a,&data,2);memcpy(receive.scratch+0x20,&scale,2);memcpy(receive.scratch+0x22,&level,2);
    receive.attempted=1;
    uint64_t result=call(c,MAIN(0x124360),1,(uint64_t)(uintptr_t)receive.scratch,0,0);
    uint64_t node=receive.tracker+0xe40+8*(uint64_t)receive.tracking_index;
    receive.handle=word(node,0);receive.actor=resolve(receive.handle);
    receive.component=field(receive.actor,0x1d8);receive.battle=field(receive.actor,0x200);receive.parts=field(receive.actor,0x208);
    /* Keep a valid inactive actor while its native activation initializes the
       parts. The component entry guard validates parts before consumption. */
    /* Milestone 1 step 2: with other slots' actors on the list the new node
       is one end of it (its head or tail); the counts move by exactly one. */
    int appended=receive.tracker_used?
        (byte_is(receive.tracker,0xe45,receive.tracking_index)||byte_is(receive.tracker,0xe46,receive.tracking_index)):
        (byte_is(receive.tracker,0xe45,receive.tracking_index)&&byte_is(receive.tracker,0xe46,receive.tracking_index));
    if(receive.tracker_used)rt_log("native remote enemy: slot %u tracking index %u list ends %u/%u counts %u/%u",
        xcx_native_enemy_slot(),receive.tracking_index,(unsigned)(word(receive.tracker,0xe44)>>8&255),
        (unsigned)(word(receive.tracker,0xe44)>>16&255),word(receive.tracker,0x108c),word(receive.tracker,0x1090));
    {
        /* Our own creation call's postconditions (result, world, native
           tracking list counts and links) stay fatal in every mode; in
           passthrough the ownership/HP value check after it only logs. */
        static unsigned notes;
        int structural=!result&&(world(c)||xcx_native_passthrough())&&word(receive.tracker,0x108c)==receive.tracker_free-1&&
            word(receive.tracker,0x1090)==receive.tracker_used+1&&appended;
        if(!structural||((!object_owned(object,control,receive.id)||!actor_owned(0))&&
           !xcx_native_passthrough_note(&notes,"enemy creation","ownership/HP values after creation")))
            rt_fatal("native remote enemy: creation/ownership/appendage boundary failed before ordinary consumption");
    }
    rt_log("native remote enemy: CREATED remote type4 id %llx actor %llx handle %x; waiting for ordinary activation",
        (unsigned long long)receive.id,(unsigned long long)receive.actor,receive.handle);
}
/* Native1feaf0 is the ordinary network component update, not actor destruction.
   After the retained world is lost, an exact surviving component can remain
   inert while ordinary actor cleanup proceeds elsewhere. Never run its old
   publisher/property consumer or release its retained object on this path. */
typedef struct SuspendedComponent {
    uint64_t actor_vtable,object,control,component,component_vtable,cached;
    uint64_t object_vtable,self,object_control,id,control_vtable,strong;
    uint32_t handle,component_handle,flags;
    uint16_t data;
    uint8_t type,cleanup;
} SuspendedComponent;
static int suspended_component_sample(SuspendedComponent *s) {
    memset(s,0,sizeof *s);
    return receive.initialized && receive.pinned && !receive.retired &&
        resolve(receive.handle)==receive.actor &&
        rd(receive.actor,&s->actor_vtable,8) && s->actor_vtable==MAIN(0x1c33200) &&
        rd(receive.actor+0xb4,&s->type,1) && s->type==5 &&
        rd(receive.actor+0x130,&s->handle,4) && s->handle==receive.handle &&
        rd(receive.actor+0x28c,&s->data,2) && s->data==xcx_native_enemy_spec_data() &&
        rd(receive.actor+0xd0,&s->flags,4) && (s->flags&(1u<<6)) &&
        rd(receive.actor+0xd6,&s->cleanup,1) && !(s->cleanup&4) &&
        rd(receive.actor+0x1c8,&s->object,8) && s->object==receive.object &&
        rd(receive.actor+0x1d0,&s->control,8) && s->control==receive.control &&
        rd(receive.actor+0x1d8,&s->component,8) && s->component==receive.component &&
        rd(receive.component,&s->component_vtable,8) && s->component_vtable==MAIN(0x1c33958) &&
        rd(receive.component+8,&s->component_handle,4) && s->component_handle==receive.handle &&
        rd(receive.component+0x10,&s->cached,8) && s->cached==receive.actor &&
        pointer(receive.control) && receive.object==receive.control+0x20 &&
        rd(receive.control,&s->control_vtable,8) && s->control_vtable==MAIN(0x1c56aa8) &&
        rd(receive.control+8,&s->strong,8) && s->strong<=0x100000 &&
        rd(receive.object,&s->object_vtable,8) && s->object_vtable==MAIN(0x1c557f8) &&
        rd(receive.object+8,&s->self,8) && s->self==receive.object &&
        rd(receive.object+0x10,&s->object_control,8) && s->object_control==receive.control &&
        rd(receive.object+0x20,&s->id,8) && s->id==receive.id && s->id;
}
static int suspend_component(Cpu *c,int current_world_valid) {
    if(!c || c!=kern_cpu() || !c->thread || !c->tpidr || c->x[30]!=MAIN(0x1edd64) ||
       receive.owner!=plat_thread_id() || receive.tls!=c->tpidr || receive.thread!=(uint64_t)(uintptr_t)c->thread ||
       (receive.fault && !receive.world_lost) || (!receive.world_lost && current_world_valid))return 0;
    SuspendedComponent a,b;
    if(!suspended_component_sample(&a) || !suspended_component_sample(&b) || memcmp(&a,&b,sizeof a))return 0;
    receive.world_lost=1;fail("world/session changed; network component suspended");
    if(!receive.component_suspended) {
        receive.component_suspended=1;
        rt_log("native remote enemy: original network component suspended after world/session loss; actor %llx handle %08x retained object %llx; no native updates, frees or retry; restart required",
            (unsigned long long)receive.actor,receive.handle,(unsigned long long)receive.object);
    }
    return 1;
}
static int component_one(Cpu *c){
    if(!receive.enabled||!receive.attempted||c->x[0]!=receive.component)return 0;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))rt_fatal("native remote enemy: reentrant component guard");
    int current_world_valid=world(c);
    if(suspend_component(c,current_world_valid)){atomic_flag_clear_explicit(&busy,memory_order_release);return 1;}
    if(current_world_valid&&!receive.fault&&remote_dying()){atomic_flag_clear_explicit(&busy,memory_order_release);return 0;}
    if(receive.fault||!current_world_valid||!object_owned(receive.object,receive.control,receive.id)||!actor_owned(receive.retiring)){
        /* Passthrough: the original component runs without our checks. */
        static unsigned notes;
        /* A transient world-readiness failure (not a world/session loss,
           handled above) also leaves the original component running. */
        if(!receive.world_lost&&xcx_native_passthrough_note(&notes,"enemy component","lifetime/HP/appendage or world readiness")){
            atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
        }
        rt_fatal("native remote enemy: unsafe lifetime/HP/appendage state before original component");
    }
    uint8_t enabled;
    if(!rd(receive.component+0x60,&enabled,1)||enabled>1)
        rt_fatal("native remote enemy: component activation read failed");
    /* Native1eda0c initializes the part rows before1edb5c invokes network
       activation1feadc. Before activation original1feaf0 skips consumption.
       The first ACTIVE entry, not construction/actor observation, pins the
       completed native parts and proves equality before any native setter. */
    if(native_receive()){
        /* V256: the original component owns HP and parts (the V234 route,
           now for every copy); nothing of ours is pinned or compared. */
        if(enabled&&!receive.parts_unverified){receive.parts_unverified=1;receive.parts=0;}
        atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
    }
    if(!receive.parts_pinned&&enabled){
        if(!rd(receive.actor+0x208,&receive.parts,8)||!parts_owned(1)){
            static unsigned notes;
            if(xcx_native_passthrough_note(&notes,"enemy component","first active part identity/HP state")){
                /* V234 (V233 manual: the guest did no damage). This check
                   expects the part layout of the configured test enemy
                   (count, full part HP, full state). A natural enemy with
                   another layout, or one already hurt, failed it on every
                   update, was never pinned and so never became ready; the
                   combat binding needs ready, and without it the guest's
                   original damage requests were not handed on. Passthrough
                   lets the original component own the parts: the copy counts
                   as unverified, not pinned, and readiness follows the
                   original facts alone (component active, model started). */
                if(!receive.parts_unverified){
                    uint32_t count=0;int32_t state=0;uint64_t wire=0;
                    (void)rd(receive.parts+0xd8,&count,4);(void)rd(receive.battle+0x268,&state,4);(void)rd(receive.object+0x2a8,&wire,8);
                    receive.parts_unverified=1;
                    rt_log("native remote enemy: id %llx handle %x parts not verified (actor parts %u, record parts %llu, expected %u; state %d, expected %d); the original component owns them, readiness follows the original component",
                        (unsigned long long)receive.id,receive.handle,count,(unsigned long long)wire,part_count(),state,xcx_native_enemy_spec_full_state());
                }
                receive.parts=0;atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
            }
            rt_fatal("native remote enemy: first active part identity/HP state refused before consumption");
        }
    }
    confirm_applied();
    if(receive.accepted.effect_seen){
        /* Ordinary1febb0 consumes this row after packet dispatch. Revalidate
           the current owners and complete null-resource route at that later
           boundary too. A transient refusal holds only this update; it must
           not execute an unchecked effect or turn a read failure into a crash. */
        XcxNativePlayerCombatBinding p={0},again={0};
        XcxNativeEnemyCombatBinding e={.controller=receive.controller,.session=receive.session,
            .id=receive.id,.object=receive.object,.control=receive.control,.actor=receive.actor,
            .battle=receive.battle,.handle=receive.handle,.hp=(int32_t)word(receive.battle,0x250),
            .max_hp=(int32_t)word(receive.battle,0x254),.ready=receive.ready};
        const char *why="enemy status22 component player ownership";
        uint64_t source;memcpy(&source,receive.accepted.effect_row+8,8);
        XcxNativeEnemyStatus22Applied observed={0};
        int allowed=xcx_native_player_flow_combat_binding(c,&p) &&
            (source==p.local_id || source==p.remote_id || (!source && relaxed_receive())) &&
            xcx_native_enemy_status22_object(receive.object,&receive.accepted,&why) &&
            xcx_native_enemy_status22_inspect(&p,&e,&observed,&why) &&
            xcx_native_player_flow_combat_binding(c,&again) && !memcmp(&p,&again,sizeof p);
        if(!allowed){
            uint64_t now=plat_now_ms();
            if(now-receive.status_last_log>=2000){receive.status_last_log=now;rt_log("native remote enemy: status consumer held: %s",why);}
            static unsigned notes;
            if(xcx_native_passthrough_note(&notes,"enemy status consumer",why)){
                atomic_flag_clear_explicit(&busy,memory_order_release);return 0;   /* the original consumes it */
            }
            atomic_flag_clear_explicit(&busy,memory_order_release);return 1;
        }
        if(observed.state && receive.status_reports<8 &&
           memcmp(&observed,&receive.status_observed,sizeof observed)){
            receive.status_reports++;receive.status_observed=observed;
            rt_log("native remote enemy: status22 bank state %u source-handle %08x remote %u local-revision %u received-revision %u; cached validated bank, no visual claim",
                observed.state,observed.source,observed.remote,observed.revision,observed.received);
        }
    }
    atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
}
static void actor_one(Cpu *c,uint64_t actor,float dt){
    /* A closing slot is close_copy()'s alone: the world it watched goes away with the session. */
    if(!receive.enabled||!receive.initialized||receive.retired||receive.fault||receive.closing||
       (actor!=receive.master&&actor!=receive.actor)||!isfinite(dt)||dt<=0||
       atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return;
    if(!world(c)){receive.world_lost=1;fail("actor world/session");goto done;}
    if(actor==receive.master)receive.master_ms=plat_now_ms();
    else if(!receive.retiring){
        if(remote_dying())goto done;   /* milestone 2: the controller tick follows the death */
        int owned=object_owned(receive.object,receive.control,receive.id)&&actor_owned(0);
        if(!owned){
            static unsigned notes;
            if(!xcx_native_passthrough_note(&notes,"enemy actor","lifetime/HP/appendage shape changed"))
                rt_fatal("native remote enemy: actor lifetime/HP/appendage shape changed");
            /* V234: a copy whose parts the original owns (unverified) keeps
               its liveness stamp and may become ready; our HP and part
               bookkeeping does not run for it. Any other copy: as before. */
            if(!receive.parts_unverified)goto done;
        }
        receive.actor_ms=plat_now_ms();
        if(owned)confirm_applied();
        if(!receive.ready&&(receive.parts_pinned||receive.parts_unverified)&&byte_is(receive.component,0x60,1)&&(word(field(actor,0x1f0),0x18)&(1u<<17))){
            receive.ready=1;rt_log("native remote enemy: REMOTE %sACTOR READY id %llx handle %x HP %u",
                xcx_native_enemy_slot_natural()?"NATURAL ":"",(unsigned long long)receive.id,receive.handle,word(receive.battle,0x250));
        }
        if(receive.ready&&plat_now_ms()-receive.last_log>=2000){
            receive.last_log=plat_now_ms();rt_log("native remote enemy: observed actor HP %u object HP %u; living HP %u",word(receive.battle,0x250),word(receive.object,0x264),receive.combat);
        }
    }
done:atomic_flag_clear_explicit(&busy,memory_order_release);
}
static const char *initialize_refusal(Cpu *c,uint64_t controller,int ready){
    uint64_t a;uint32_t h,map;XcxCoopAreaSnapshot area={0};const char *why;
    if(!ready)return "enemy guest session not ready";
    if(!xcx_native_player_flow_ready())return "enemy guest player flow not ready";
    if(!c||c!=kern_cpu())return "enemy guest CPU owner";
    if(!c->thread||!c->tpidr)return "enemy guest CPU thread/TLS absent";
    why=current_master_refusal(&a,&h,&area);if(why)return why;
    if(!rd(MAIN(0x1f97dbc),&map,4))return "enemy guest map read";
    if(map>UINT16_MAX)return "enemy guest map width";
    receive.controller=controller;receive.session=field(controller,0x18);receive.manager=field(receive.session,0x78);
    receive.interface=field(controller,0x10f0);receive.interface_control=field(controller,0x10f8);
    receive.master=a;receive.master_handle=h;receive.map=map;receive.area=area;
    receive.owner=plat_thread_id();receive.tls=c->tpidr;receive.thread=(uint64_t)(uintptr_t)c->thread;
    if(!pointer(receive.interface_control))return "enemy guest interface control pointer";
    return world_refusal(c);
}
static void engage_one(Cpu *c);
static void battle_start_one(Cpu *c);
static void death_relationships(Cpu *c);
/* The end of a session for a slot that holds a host enemy.

   What a slot holds is one strong reference to the enemy's network object (taken with the original's lock,
   main+0x1732d30, in post_read_one or claim_native) so that the object outlives our reads of it; the copy's
   actor, its network component and its place in the original's remote-enemy list are the game's. Until now
   a closing slot kept the reference ("close held with retained type4 owner pending verified remote
   retirement") and never reported quiet, so the guest's close could not finish the ordinary way and one
   reference per shared enemy stayed behind every session.

   The slot now gives the copy back the way a replaced one is given back (controller_one, "host replaced
   enemy"): the game's own retirement of an actor with its children, main+0x1ef7e0, once, for the actor that
   still carries this slot's object. When the actor's generation has ended and the object is unregistered,
   the reference is released (the release half of the lock, sdk+0x5b7970) and the slot holds nothing. The world checks of a living slot are not
   made: a copy is given back whatever this game's world does meanwhile, and a slot that was quarantined
   closes the same way. Only the session's own thread may do it. Returns 1 when the slot holds nothing. */
enum { CLOSE_COPY_WAIT_MS=2000 };
static unsigned close_copy_reports,close_copy_released,close_copy_kept;
/* References close_copy() kept because their object was still registered: released after the session is
   gone (xcx_native_enemy_receive_release_kept). */
static struct { uint64_t object,control; } kept_owners[256];static unsigned kept_owner_count;
/* The end of a slot's reference to a host enemy whose copy is gone (close_copy, and the ordinary retirement
   in controller_one): released now when the object is this slot's pinned one and is out of the property
   manager (record and its control, +0x38 and +0x40, cleared), as the host does (coop_native_enemies.c
   natural_death); else remembered for xcx_native_enemy_receive_release_kept. 1 released, 0 kept. Before,
   the ordinary retirement kept every such reference for good: one object per enemy that died or left. */
static int owner_release(Cpu *c){
    uint64_t object=receive.object,control=receive.control;
    int valid=pointer(control)&&object==control+0x20&&field(control,0)==MAIN(0x1c56aa8)&&field(object,0x10)==control;
    if(valid&&!field(object,0x38)&&!field(object,0x40)&&c&&c==kern_cpu()&&receive.owner==plat_thread_id()&&
       rt_dispatch_lookup(SDK(0x5b7970))){(void)call(c,SDK(0x5b7970),1,control,0,0);return 1;}
    if(valid&&kept_owner_count<sizeof kept_owners/sizeof *kept_owners){
        kept_owners[kept_owner_count].object=object;kept_owners[kept_owner_count].control=control;kept_owner_count++;}
    return 0;
}
static int close_copy(Cpu *c){
    if(!receive.pinned)return 1;
    if(!c||c!=kern_cpu()||!c->thread||!c->tpidr||receive.owner!=plat_thread_id()||receive.tls!=c->tpidr||
       receive.thread!=(uint64_t)(uintptr_t)c->thread||receive.dispatching)return 0;
    uint64_t now=plat_now_ms();
    if(receive.attempted&&receive.handle&&resolve(receive.handle)==receive.actor){
        if(!receive.close_requested&&byte_is(receive.actor,0xb4,5)&&word(receive.actor,0x130)==receive.handle&&
           field(receive.actor,0x1c8)==receive.object&&field(receive.actor,0x1d0)==receive.control){
            receive.close_requested=now?now:1;receive.retiring=1;
            (void)call(c,MAIN(0x1ef7e0),1,receive.actor,0,0);
            if(close_copy_reports<4){close_copy_reports++;
                rt_log("native remote enemy: close: slot %u id %llx copy %llx handle %x: original retirement requested (1ef7e0)",
                    xcx_native_enemy_slot(),(unsigned long long)receive.id,(unsigned long long)receive.actor,receive.handle);}
        }else if(!receive.close_requested&&!receive.held){receive.held=1;
            rt_log("native remote enemy: close held: slot %u id %llx: the actor at handle %x no longer carries this slot's object (type %u holder %llx/%llx, expected %llx/%llx)",
                xcx_native_enemy_slot(),(unsigned long long)receive.id,receive.handle,(unsigned)(word(receive.actor,0xb4)&0xff),
                (unsigned long long)field(receive.actor,0x1c8),(unsigned long long)field(receive.actor,0x1d0),
                (unsigned long long)receive.object,(unsigned long long)receive.control);}
        return 0;
    }
    /* No actor (never created, or its generation has ended): only our reference is left. */
    if(!pointer(receive.control)||receive.object!=receive.control+0x20||field(receive.control,0)!=MAIN(0x1c56aa8)||
       field(receive.object,0x10)!=receive.control){
        if(!receive.held){receive.held=1;rt_log("native remote enemy: close held: slot %u id %llx: the retained object %llx/%llx is not the one pinned",
            xcx_native_enemy_slot(),(unsigned long long)receive.id,(unsigned long long)receive.object,(unsigned long long)receive.control);}
        return 0;
    }
    /* The reference is released only once the object is out of the property manager (its record and the
       record's control, +0x38 and +0x40, are cleared by the original's unregistration, as on the host:
       coop_native_enemies.c natural_death). An object still registered CLOSE_COPY_WAIT_MS after the copy
       went keeps this reference for the rest of the process, as every closed slot did before: the session's
       own teardown may still read it. */
    uint64_t id=receive.id,requested=receive.close_requested;unsigned slot=xcx_native_enemy_slot();
    int registered=field(receive.object,0x38)||field(receive.object,0x40);
    if(registered){
        if(!receive.close_waiting)receive.close_waiting=now?now:1;
        if(now-receive.close_waiting<CLOSE_COPY_WAIT_MS)return 0;
    }
    registered=!owner_release(c);
    if(registered)close_copy_kept++;else close_copy_released++;
    if(close_copy_reports<8||(registered&&close_copy_kept<=4)){close_copy_reports++;
        rt_log("native remote enemy: close: slot %u id %llx: %s; %s (released %u, kept %u)",slot,(unsigned long long)id,
            requested?"copy gone":"no copy",registered?"object still registered, reference kept, slot free":"reference released, slot holds nothing",
            close_copy_released,close_copy_kept);}
    guest_retire(id);
    unsigned enabled=receive.enabled,combat=receive.combat;unsigned char *scratch=receive.scratch;
    memset(&receive,0,sizeof receive);receive.enabled=enabled;receive.combat=combat;receive.scratch=scratch;receive.closing=1;
    xcx_native_enemy_slot_bind_id(0);xcx_native_enemy_wire_reset();
    return 1;
}
/* After the session has been retired and the world rebuilt (coop_native_session.c after_session, on the
   session's thread, before the modules' state is put back): the references close_copy() kept are released
   for the objects the original's teardown has unregistered meanwhile. Our reference kept each object's
   memory valid, so it can be read here; one that is still registered keeps its reference for good. */
void xcx_native_enemy_receive_release_kept(Cpu *c){
    unsigned kept=0,released=0;
    if(!c||c!=kern_cpu()||!rt_dispatch_lookup(SDK(0x5b7970)))return;
    for(unsigned i=0;i<kept_owner_count;i++){
        uint64_t object=kept_owners[i].object,control=kept_owners[i].control;
        if(!object)continue;
        kept++;kept_owners[i].object=kept_owners[i].control=0;
        if(!pointer(control)||object!=control+0x20||field(control,0)!=MAIN(0x1c56aa8)||field(object,0x10)!=control||
           field(object,0x38)||field(object,0x40))continue;
        (void)call(c,SDK(0x5b7970),1,control,0,0);released++;
    }
    kept_owner_count=0;
    if(kept)rt_log("native remote enemy: after the session: %u of %u kept references released (their objects are unregistered); %u stay",
        released,kept,kept-released);
}
/* This game's own travel (a fast travel, a join's coordinate travel): the session and its controller stay, while
   the party leader's handle stops resolving during the load and the world comes back with a new leader actor. The
   world check then quarantined the slot for the rest of the session ("enemy guest master generation"; in a pair run
   every slot of both games after their first travel), and relaxed_receive_rebind restarts only when the leader's
   handle number changes, which a travel does not do. Here the slot waits while this game loads and then starts over
   as that rebind does, except that it keeps the other player's enemy ids: a travel does not replace them, so their
   copies are made again in the new world. A copy actor that outlived the travel is retired first with the original
   request (main+0x1ef7e0), as a replacement does. Returns 1 while it handles the slot. */
static int own_travel(Cpu *c,uint64_t controller){
    uint64_t a=0;uint32_t h=0,map=0;XcxCoopAreaSnapshot area={0};
    if(!relaxed_receive() || !receive.initialized || receive.closing || (receive.fault && !receive.world_lost) ||
       controller!=receive.controller || owner_refusal(c) ||
       field(field(field(MAIN(0x1e0cc48),0),0x78),0xcf0)!=receive.controller)return 0;
    static unsigned notes;
    if(current_master_refusal(&a,&h,&area)) {   /* this game is loading */
        if(!receive.travel_wait){receive.travel_wait=plat_now_ms()|1;
            if(notes<8){notes++;rt_log("native remote enemy: slot %u: this game's world went away under the same session (its own travel); the copy waits for the new world",xcx_native_enemy_slot());}}
        return 1;
    }
    if(!rd(MAIN(0x1f97dbc),&map,4))return receive.travel_wait!=0;
    if(!receive.travel_wait && a==receive.master && h==receive.master_handle && map==receive.map)return 0;   /* the same world: not a travel */
    uint64_t old=receive.id,actor=receive.actor;int retire=receive.attempted && actor && actor_owned(0);
    if(retire)(void)call(c,MAIN(0x1ef7e0),1,actor,0,0);
    if(notes<16){notes++;rt_log("native remote enemy: slot %u: the new world is ready (leader %08x, map %u); copy of %llx starts over%s",
        xcx_native_enemy_slot(),h,map,(unsigned long long)old,retire?", its old actor's retirement requested (original 1ef7e0)":"");}
    unsigned enabled=receive.enabled,combat=receive.combat;
    memset(&receive,0,sizeof receive);receive.enabled=enabled;receive.combat=combat;
    xcx_native_enemy_slot_bind_id(0);xcx_native_enemy_wire_reset();
    return 1;
}
int xcx_native_enemy_receive_guest_copy_near(unsigned data,const float xyz[3],float radius){
    if(local_role!=1 || !xyz)return 0;
    unsigned saved=xcx_native_enemy_slot();int found=0;
    for(unsigned s=XCX_NATIVE_GUEST_SLOT_FIRST;s<XCX_NATIVE_ENEMY_SLOTS && !found;s++){
        xcx_native_enemy_slot_select(s);
        float at[3];
        if(!receive.enabled || receive.fault || !receive.actor || resolve(receive.handle)!=receive.actor ||
           xcx_native_enemy_spec_data()!=data || !rd(receive.actor+0x50,at,sizeof at))continue;
        float dx=at[0]-xyz[0],dz=at[2]-xyz[2];
        found=dx*dx+dz*dz<=radius*radius;
    }
    xcx_native_enemy_slot_select(saved);
    return found;
}
static int controller_one(Cpu *c,uint64_t controller,unsigned role,int ready,int closing){
    if(!receive.enabled||role!=local_role||receive.retired)return 1;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    int quiet=0;if(closing)receive.closing=1;
    if(receive.closing){quiet=close_copy(c);goto done;}
    if(receive.fault && receive.world_lost && (own_travel(c,controller) || relaxed_receive_rebind(c,controller)))goto done;
    if(replace_id && relaxed_receive() && !receive.fault && !receive.closing && receive.initialized &&
       controller==receive.controller && world(c) && !receive.dispatching) {
        uint64_t old=receive.id,actor=receive.actor;int retire=receive.attempted && actor && actor_owned(0);
        if(retire)(void)call(c,MAIN(0x1ef7e0),1,actor,0,0);
        rt_log("native remote enemy: host replaced enemy %llx with %llx; old actor %llx %s; receive restarting",
            (unsigned long long)old,(unsigned long long)replace_id,(unsigned long long)actor,
            retire?"retirement requested (original 1ef7e0)":"not created or not owned, left alone");
        guest_retire(old);replace_id=0;
        unsigned enabled=receive.enabled,combat=receive.combat;
        memset(&receive,0,sizeof receive);receive.enabled=enabled;receive.combat=combat;
        xcx_native_enemy_slot_bind_id(0);xcx_native_enemy_wire_reset();
        goto done;
    }
    if(receive.fault)goto done;
    if(!receive.initialized){
        const char *before=receive.init_refusal;
        receive.init_refusal=initialize_refusal(c,controller,ready);
        if(local_role==1&&receive.init_refusal&&receive.init_refusal!=before){
            static unsigned notes;
            if(notes<24){notes++;rt_log("native remote enemy: host slot %u for the guest's enemies not ready: %s",xcx_native_enemy_slot(),receive.init_refusal);}
        }
        if(receive.init_refusal)goto done;
        receive.initialized=1;
    }
    if(controller!=receive.controller||!world(c)){
        if(own_travel(c,controller) || relaxed_receive_rebind(c,controller))goto done;
        {static unsigned reasons;const char *why=controller!=receive.controller?"another controller":world_refusal(c);
         if(!receive.fault&&reasons<24){reasons++;rt_log("native remote enemy: slot %u world check failed: %s",xcx_native_enemy_slot(),why?why:"(passed again)");}}
        receive.world_lost=1;fail("controller world/session");goto done;
    }
    if(!receive.closing&&receive.attempted&&remote_dying()){
        uint64_t now=plat_now_ms();
        int present=resolve(receive.handle)==receive.actor;
        if(present)death_relationships(c);
        if(present){
            /* The host's death removed its enemy; if the copy has not left on
               its own after 20 s, ask with the same original retirement
               request (1ef7e0) a host replacement uses. */
            if(!receive.dying_retire&&now-receive.dying>=20000&&byte_is(receive.actor,0xb4,5)&&word(receive.actor,0x130)==receive.handle){
                receive.dying_retire=1;(void)call(c,MAIN(0x1ef7e0),1,receive.actor,0,0);
                rt_log("native remote enemy: dead copy %llx still present after 20 s (d4 %08x d6 %02x record %llx); original retirement requested (1ef7e0)",
                    (unsigned long long)receive.actor,word(receive.actor,0xd4),word(receive.actor,0xd6)&0xff,(unsigned long long)field(receive.object,0x38));
            }
            if(now-receive.dying>=60000&&!receive.held){receive.held=1;
                rt_log("native remote enemy: dead copy %llx still present after 60 s",(unsigned long long)receive.actor);}
            goto done;
        }
        uint64_t id=receive.id,record=field(receive.object,0x38);unsigned slot=xcx_native_enemy_slot();
        int released=owner_release(c);
        rt_log("native remote enemy: REMOTE NATURAL ENEMY RETIRED slot %u id %llx after %llu ms: copy gone natively%s; type4 record %s; reference %s; slot free",
            slot,(unsigned long long)id,(unsigned long long)(now-receive.dying),receive.dying_retire?" after the retirement request":"",
            record?"still registered":"removed",released?"released":"kept until the session has ended");
        guest_retire(id);
        unsigned enabled=receive.enabled,combat=receive.combat;unsigned char *scratch=receive.scratch;
        memset(&receive,0,sizeof receive);receive.enabled=enabled;receive.combat=combat;receive.scratch=scratch;
        xcx_native_enemy_slot_bind_id(0);xcx_native_enemy_wire_reset();
        goto done;
    }
    if(ready&&receive.pinned&&!receive.attempted&&prepared(receive.id))create_actor(c);
    if(ready&&receive.ready&&receive.attempted&&world(c))engage_one(c);
    if(ready&&receive.ready&&receive.attempted&&world(c))battle_start_one(c);
done:atomic_flag_clear_explicit(&busy,memory_order_release);return quiet;
}
/* V182 guest engagement (V181 probe: the host's own human and the guest's
   character on the host both hold the fought enemy in their native battle
   relationship lists and the combat manager records participation; on the
   guest nothing does, during and after a fight - so the guest's battle never
   starts natively, never ends, keeps its weapon out and gets no results).
   The original append 0x52050(list, &other, kind, propagate) adds a row and
   counts it on the other actor; for a player row it queues a reason-20
   request so the player's own AI adds the reverse row. The host's
   engagement adapter (coop_native_enemies.c engagement_one) completes the
   host human's relationship with exactly that call. Here the guest does the
   same once per copy when its own attack at that copy leaves through the
   combat drain: append the guest's human (party record +0xc) to the copy's
   AI owner list (kind 2, no propagation), or, if the copy has no AI owner,
   append the copy to the guest human's own list (kind 8, the row kind the
   host's reverse request produces). Cleanup is the game's own. */
static uint64_t engage_pending[8];static unsigned engage_next,engage_reports;
static uint64_t engage_done[XCX_NATIVE_ENEMY_SLOTS];
void xcx_native_enemy_receive_engage(uint64_t id){
    if(!id)return;
    for(unsigned i=0;i<8;i++)if(engage_pending[i]==id)return;
    engage_pending[engage_next]=id;engage_next=(engage_next+1)%8;
}
static uint64_t engage_ai(uint32_t handle){
    uint8_t ready=0,index=0;uint64_t q=field(MAIN(0x1d55620),0);
    if(!pointer(q) || !rd(MAIN(0x1dfc430),&ready,1) || !(ready&1) || !rd(q+0x21,&index,1))return 0;
    for(unsigned n=0;index && n<82;n++){
        uint64_t node=q+0x18+16*(uint64_t)index,owner=field(node,0);
        if(pointer(owner) && field(owner,0)==MAIN(0x1c25288)){
            uint32_t h=word(owner,8);
            if(!((h^handle)&0x80000000u) && !((h^handle)&0x7ffffu))return owner;
        }
        if(!rd(node+9,&index,1))return 0;
    }
    return 0;
}
static int engage_has(uint64_t ai,uint32_t handle){
    uint64_t rows=field(ai,0x208);
    if(rows>20)return -1;
    for(unsigned i=0;i<rows;i++){
        uint32_t h=word(ai,0x168+8*i);
        if(!((h^handle)&0x80000000u) && !((h^handle)&0x7ffffu))return 1;
    }
    return 0;
}
/* V248 (automated V247 runs native-auto-v247-20261122-100904 and -101428,
   Skell save: the guest's Skell fought and killed, the guest's own death
   handler ran with participation 0 and granted nothing, while the host was
   rewarded). The combat manager (0x68c00) reads the relationship counter of
   the controlled slot's active actor: the Skell while riding (0x175504).
   On the guest the copy's list held the guest's human only, so a riding
   guest was never in the battle on its own game. The original's party
   propagation 0x524dc adds a member's character AND its Skell (two calls of
   0x52050, 0x52530..0x5256c); the host step does both since V238. The
   guest step now makes the second call too, for the Skell the original
   party table names (entry +4, a live actor of type 4). */
static uint64_t engage_skell_done[XCX_NATIVE_ENEMY_SLOTS];
static void engage_skell(Cpu *c,uint64_t copy_ai){
    unsigned slot=xcx_native_enemy_slot();
    if(engage_skell_done[slot]==receive.id)return;
    uint32_t skell=0;uint8_t type=0;
    if(!rd(MAIN(0x1df58d0)+0x10,&skell,4))return;
    uint64_t actor=skell?resolve(skell):0;
    if(!actor || !rd(actor+0xb4,&type,1) || type!=4){engage_skell_done[slot]=receive.id;return;}   /* no Skell in the party */
    int has=engage_has(copy_ai,skell);
    if(has){engage_skell_done[slot]=receive.id;return;}
    if(field(copy_ai,0x208)>=20 || !rt_dispatch_lookup(MAIN(0x52050)))return;
    static uint32_t *scratch;
    if(!scratch)scratch=mem_kernel_alloc(16,16);
    if(!scratch)return;
    uint32_t before=word(actor,0x2c0);
    *scratch=skell;
    Cpu saved=*c;
    (void)rt_call(c,MAIN(0x52050),4,copy_ai+0x158,(uint64_t)(uintptr_t)scratch,UINT64_C(2),UINT64_C(0));
    *c=saved;rt_fpcr_sync(c);
    engage_skell_done[slot]=receive.id;
    if(engage_reports<48){engage_reports++;
        rt_log("native remote enemy: guest engagement: copy %llx handle %x; guest Skell %08x counter %u -> %u, copy rows %llu (original 0x52050 kind 2, as 0x524dc does for a member's Skell)",
            (unsigned long long)receive.id,receive.handle,skell,before,word(actor,0x2c0),(unsigned long long)field(copy_ai,0x208));}
}
/* V266. The original receiver of an actor event record (0x44139c, record
   subtype 2: 0x4413d8..0x441438) looks the record's network id up
   (0x1f57d0) and, when no actor answers, drops the record (0x441408); with
   an actor it posts {event, movement, parameter} to it (0x1f07dc). In a
   mission every enemy stands long before its battle starts. In the shared
   world this adapter creates the guest's copy some hundred milliseconds
   after the host's enemy (adoption, a free slot, the object's arrival, the
   copy's activation), and an enemy a quest spawns already in battle
   publishes its battle start (event 0x14, script BattleStart 0x3c7830)
   once, at its spawn. V262 session: the host handed the affinity boss's
   batch on at ms 216530559, the guest took the boss's object at 216530653
   and its copy was ready near 216530859. The event's handler (0x1a3b58)
   sets the enemy's battle flag (+0xb6 bit 5, 0x1a5284) and starts its
   battle motion only when the actor's motion part is ready (0x1f8068); the
   copy never got the flag, so the guest saw no attack, and the original
   granted it no reward and made no "enemy defeated" broadcast at the
   death (0x1a4270).
   What this does: the battle start records of host enemies that the guest
   receives are remembered by id (the original's own values), and when that
   id's copy is ready, its motion part is ready and its battle flag is
   still clear, the same record is posted to it with the original's own
   call, as 0x441414..0x441434 does. A copy whose flag is set got the event
   from the original; nothing is posted. Nothing is written to the actor by
   the adapter. A record is kept XCX_BATTLE_START_KEEP ms; a host enemy that is
   never mirrored here simply lets it lapse. */
enum { BATTLE_START_PENDING=16 };
static struct { uint64_t id,parameter,ms;uint16_t movement;uint32_t answered; } battle_start[BATTLE_START_PENDING];
static unsigned battle_start_next,battle_start_reports;
static unsigned char *battle_start_event;
static atomic_flag battle_start_busy=ATOMIC_FLAG_INIT;   /* the table is written on the receive thread, read on the game thread */
static void battle_start_lock(void){while(atomic_flag_test_and_set_explicit(&battle_start_busy,memory_order_acquire)){}}
static void battle_start_unlock(void){atomic_flag_clear_explicit(&battle_start_busy,memory_order_release);}
void xcx_native_enemy_receive_battle_start(uint64_t id,uint16_t movement,uint64_t parameter){
    if(!id || (id>>48)!=other_peer())return;
    battle_start_lock();
    unsigned at=BATTLE_START_PENDING;
    for(unsigned i=0;i<BATTLE_START_PENDING;i++)if(battle_start[i].id==id)at=i;
    if(at==BATTLE_START_PENDING)at=battle_start_next++%BATTLE_START_PENDING;
    battle_start[at].id=id;battle_start[at].parameter=parameter;battle_start[at].movement=movement;battle_start[at].ms=plat_now_ms();
    battle_start[at].answered=0;
    battle_start_unlock();
    /* V287 readout: every battle start record the guest's scan finds (48 lines). */
    static unsigned stored_reports;
    if(stored_reports<48){stored_reports++;
        rt_log("native remote enemy: battle start record of host enemy %llx remembered (event 0x14, movement %u, parameter %llx), table entry %u",
            (unsigned long long)id,(unsigned)movement,(unsigned long long)parameter,at);}
}
/* V286: this copy has been answered (posted to, or found with its flag set);
   the record stays for a copy made again. */
static void battle_start_answered(unsigned at,uint64_t id,uint64_t stored,uint32_t handle){
    battle_start_lock();
    if(battle_start[at].id==id && battle_start[at].ms==stored)battle_start[at].answered=handle;
    battle_start_unlock();
}
/* V286: the enemy's death ends its record. */
static void battle_start_dead(uint64_t id){
    battle_start_lock();
    for(unsigned i=0;i<BATTLE_START_PENDING;i++)if(battle_start[i].id==id)battle_start[i].id=0;
    battle_start_unlock();
}
static void battle_start_one(Cpu *c){
    uint64_t now=plat_now_ms();unsigned at=BATTLE_START_PENDING;
    uint64_t stored=0,parameter=0;uint16_t movement=0;
    battle_start_lock();
    for(unsigned i=0;i<BATTLE_START_PENDING;i++){
        if(!battle_start[i].id)continue;
        if(battle_start[i].id==receive.id && xcx_native_battle_start_due(battle_start[i].answered,receive.handle))at=i;
    }
    if(at!=BATTLE_START_PENDING){stored=battle_start[at].ms;parameter=battle_start[at].parameter;movement=battle_start[at].movement;}
    battle_start_unlock();
    if(at==BATTLE_START_PENDING || resolve(receive.handle)!=receive.actor)return;
    uint16_t flags=0;int32_t hp=0;
    if(!rd(receive.actor+0xb6,&flags,2) || field(receive.actor,0x200)!=receive.battle || !rd(receive.battle+0x250,&hp,4))return;
    /* the handler's own readiness test (0x1f8068): the motion part's child and its active byte */
    uint64_t motion=field(receive.actor,0x1f8),child=pointer(motion)?field(motion,0x20):0;uint8_t active=0;
    int motion_ready=pointer(child) && rd(child+0x20,&active,1) && active;
    int verdict=xcx_native_battle_start_verdict((flags>>5)&1u,hp,motion_ready);
    if(verdict==XCX_BATTLE_START_WAIT){
        /* V287 readout: a copy the record waits for, once per copy (48 lines). */
        static uint32_t waiting_handle;static unsigned waiting_reports;
        if(waiting_handle!=receive.handle && waiting_reports<48){waiting_handle=receive.handle;waiting_reports++;
            rt_log("native remote enemy: battle start of host enemy %llx waits for its copy %x: battle flag clear, HP %d, motion part %llx child %llx active %u (the original handler's readiness test 0x1f8068)",
                (unsigned long long)receive.id,receive.handle,hp,(unsigned long long)motion,(unsigned long long)child,(unsigned)active);}
        return;
    }
    if(verdict==XCX_BATTLE_START_DROP){
        if(battle_start_reports<48){battle_start_reports++;
            rt_log("native remote enemy: battle start of host enemy %llx: the copy %s; nothing posted",(unsigned long long)receive.id,
                (flags&0x20u)?"already has its battle flag (the original delivered the event)":"has no HP left");}
        battle_start_answered(at,receive.id,stored,receive.handle);return;
    }
    if(!rt_dispatch_lookup(MAIN(0x1f07dc)))return;
    if(!battle_start_event)battle_start_event=mem_kernel_alloc(0x18,16);
    if(!battle_start_event)return;
    xcx_native_battle_start_event(battle_start_event,movement,parameter);
    uint64_t waited=now-stored;
    battle_start_answered(at,receive.id,stored,receive.handle);
    Cpu saved=*c;
    (void)rt_call(c,MAIN(0x1f07dc),2,receive.actor,(uint64_t)(uintptr_t)battle_start_event);
    *c=saved;rt_fpcr_sync(c);
    uint16_t after=0;(void)rd(receive.actor+0xb6,&after,2);
    if(battle_start_reports<48){battle_start_reports++;
        rt_log("native remote enemy: battle start of host enemy %llx (event 0x14, movement %u, parameter %llx) arrived %llu ms before its copy was ready; posted to the copy %x with the original call 0x1f07dc; battle flag %u -> %u",
            (unsigned long long)receive.id,(unsigned)movement,(unsigned long long)parameter,(unsigned long long)waited,receive.handle,
            (unsigned)((flags>>5)&1u),(unsigned)((after>>5)&1u));}
}
static void engage_one(Cpu *c){
    unsigned slot=xcx_native_enemy_slot();int wanted=0;
    for(unsigned i=0;i<8;i++)if(engage_pending[i] && engage_pending[i]==receive.id){engage_pending[i]=0;wanted=1;}
    if(!wanted)return;
    if(engage_done[slot]==receive.id){
        /* The human's row is there; the Skell's may still be owed. */
        int32_t hp0=0;
        if(engage_skell_done[slot]!=receive.id && resolve(receive.handle)==receive.actor &&
           field(receive.actor,0x200)==receive.battle && rd(receive.battle+0x250,&hp0,4) && hp0>0){
            uint64_t ai=engage_ai(receive.handle);
            if(ai)engage_skell(c,ai);
        }
        return;
    }
    uint32_t local=0;int32_t hp=0;
    if(!rd(MAIN(0x1df58d0)+0xc,&local,4) || !local || (local&0x80000000u))return;
    uint64_t local_actor=resolve(local);
    if(!local_actor || resolve(receive.handle)!=receive.actor || !byte_is(receive.actor,0xb4,5) ||
       field(receive.actor,0x200)!=receive.battle || !rd(receive.battle+0x250,&hp,4) || hp<=0)return;
    uint64_t copy_ai=engage_ai(receive.handle),local_ai=engage_ai(local);
    uint32_t count_before=word(local_actor,0x2c0);
    uint64_t list=0;uint32_t other=0,kind=0;
    if(copy_ai){
        int has=engage_has(copy_ai,local);
        if(has){engage_done[slot]=receive.id;engage_skell(c,copy_ai);return;}
        if(field(copy_ai,0x208)>=20)return;
        list=copy_ai+0x158;other=local;kind=2;
    } else if(local_ai){
        int has=engage_has(local_ai,receive.handle);
        if(has){engage_done[slot]=receive.id;return;}
        if(field(local_ai,0x208)>=20)return;
        list=local_ai+0x158;other=receive.handle;kind=8;
    } else return;
    if(!rt_dispatch_lookup(MAIN(0x52050)))return;
    static uint32_t *scratch;
    if(!scratch)scratch=mem_kernel_alloc(16,16);
    if(!scratch)return;
    *scratch=other;
    Cpu saved=*c;
    (void)rt_call(c,MAIN(0x52050),4,list,(uint64_t)(uintptr_t)scratch,(uint64_t)kind,UINT64_C(0));
    *c=saved;rt_fpcr_sync(c);
    engage_done[slot]=receive.id;
    if(engage_reports<32){engage_reports++;
        rt_log("native remote enemy: guest engagement: copy %llx handle %x %s; guest human %08x counter %u -> %u, own rows %llu, copy rows %llu (original 0x52050 kind %u)",
            (unsigned long long)receive.id,receive.handle,copy_ai?"has an AI owner":"has no AI owner (guest human list)",local,
            count_before,word(local_actor,0x2c0),(unsigned long long)(local_ai?field(local_ai,0x208):0),
            (unsigned long long)(copy_ai?field(copy_ai,0x208):0),kind);}
    if(copy_ai)engage_skell(c,copy_ai);
}
/* V183 (V182 battle probe): on the host, an enemy's own AI clears its battle
   relationship list the moment it dies (the host human's counter +0x2c0 drops
   1 -> 0 on the death tick), and the combat manager then runs the battle end
   (participation 4, 11, 12: the results screen) and returns to 0. On the
   guest the dead copy's AI kept its list until the copy was destroyed, and
   the guest human's counter never reached 0 (2 -> 1 at destruction), so the
   guest's battle never ended: weapon out, red corners, battle commands on
   Start, no results screen. When a copy dies (HP 0 accepted), the guest now
   clears the copy AI's list with the original clear 0x51fd0(list, 0) the
   enemy AI's own state machine uses (0x4beac), once per copy; each row's
   counter is released by the game's own 0x526f0. The rows are logged. */
static uint64_t death_cleared[XCX_NATIVE_ENEMY_SLOTS];static unsigned death_reports;
static void death_relationships(Cpu *c){
    unsigned slot=xcx_native_enemy_slot();int32_t hp=1;
    if(death_cleared[slot]==receive.id || field(receive.actor,0x200)!=receive.battle ||
       !rd(receive.battle+0x250,&hp,4) || hp>0)return;
    death_cleared[slot]=receive.id;
    uint64_t ai=engage_ai(receive.handle);
    uint32_t local=0;(void)rd(MAIN(0x1df58d0)+0xc,&local,4);
    uint64_t local_actor=local?resolve(local):0;
    uint32_t before=word(local_actor,0x2c0);
    uint64_t rows=ai?field(ai,0x208):0;
    char text[400];int n=0;text[0]=0;
    for(unsigned i=0;i<rows && i<20 && n>=0 && (size_t)n<sizeof text;i++)
        n+=snprintf(text+n,sizeof text-(size_t)n,"%s%08x/%u",i?",":"",word(ai,0x168+8*i),word(ai,0x16c+8*i));
    if(ai && rows && rows<=20 && rt_dispatch_lookup(MAIN(0x51fd0))){
        Cpu saved=*c;
        (void)rt_call(c,MAIN(0x51fd0),2,ai+0x158,UINT64_C(0));
        *c=saved;rt_fpcr_sync(c);
    }
    if(death_reports<32){death_reports++;
        rt_log("native remote enemy: dead copy %llx relationships %s: copy AI %llx rows %llu [%s] -> %llu; guest human %08x counter %u -> %u (original 0x51fd0)",
            (unsigned long long)receive.id,ai&&rows?"cleared":"none to clear",(unsigned long long)ai,(unsigned long long)rows,text,
            (unsigned long long)(ai?field(ai,0x208):0),local,before,word(local_actor,0x2c0));}
}
/* Milestone 1 step 2: selecting entry points. One slot behaves as before. */
/* V256 (stage 3): the guest learns of a host enemy from the original network
   object, not from our reading of the carrier. The original reader builds a
   type 4 object for any id it does not hold (0xbaf760 -> 0xbafe20), applies
   the record (0xbbcc10) and calls the object's post-read, where this runs.
   A free slot then takes the object: the copy's descriptor (data id, level,
   scale) is read from the object the original has just filled (key 6 at
   +0x218, key 4 at +0x180), where until V255 it came from our own decoding
   of the record before the original had read it. Nothing is held back from
   the original for this, so a carrier never waits for a slot (the V201 hold)
   and a record our parser does not know cannot hide an enemy (V252).
   An id that cannot be taken at this moment (the slot's world is being
   rebuilt, the object is still in its constructor state) is remembered and
   tried again from the controller tick through the original typed lookup
   (0x45a3e0), because an enemy that stands still publishes nothing more. */
static uint64_t unclaimed[128];static unsigned unclaimed_next;
static void unclaimed_note(uint64_t id){
    for(unsigned i=0;i<128;i++)if(unclaimed[i]==id)return;
    for(unsigned i=0;i<128;i++)if(!unclaimed[i]){unclaimed[i]=id;return;}
    unclaimed[unclaimed_next++&127]=id;
}
static void unclaimed_drop(uint64_t id){for(unsigned i=0;i<128;i++)if(unclaimed[i]==id)unclaimed[i]=0;}
static int slot_holding(uint64_t id){
    for(unsigned s=0;id&&s<xcx_native_enemy_slots();s++)if(receives[s].enabled&&receives[s].id==id)return (int)s;
    return -1;
}
/* 1 taken, 0 not now (try again), -1 never (not a host enemy object, or one this guest already followed to its end). */
static int claim_native(Cpu *c,uint64_t object,uint64_t id){
    uint64_t control=field(object,0x10);
    if(!id||(id>>48)!=other_peer()||field(object,0x20)!=id||field(object,0)!=MAIN(0x1c557f8))return -1;
    if(xcx_native_enemy_receive_natural_dead_id(id)||guest_retired(id))return -1;
    uint16_t data=0;uint8_t level=0;uint32_t scale=0;
    if(!rd(object+0x21a,&data,2)||!rd(object+0x21e,&level,1)||!rd(object+0x180,&scale,4)||
       !data||!level||level>99||!scale||scale>1000)return 0;   /* the constructor's record: the descriptor follows */
    int chosen=-1;
    for(unsigned s=0;s<xcx_native_enemy_slots()&&chosen<0;s++){
        struct ReceiveSlot *r=&receives[s];
        if(!r->enabled||!r->initialized||r->id||r->pinned||r->attempted||r->fault||r->closing||r->retired||r->dying||r->dispatching)continue;
        unsigned previous=xcx_native_enemy_slot_select(s);
        int natural=xcx_native_enemy_slot_natural();
        /* A natural slot is free while it has no descriptor; a configured (scripted) one takes its own enemy only. */
        if(natural?!xcx_native_enemy_spec_data():(xcx_native_enemy_spec_data()==data&&xcx_native_enemy_spec_level()==level))chosen=(int)s;
        xcx_native_enemy_slot_select(previous);
    }
    if(chosen<0){
        static unsigned reports;
        if(reports<8){reports++;rt_log("native remote enemy: host enemy %llx (data %u level %u) has no free slot of the %u this adapter keeps; not mirrored until one frees",
            (unsigned long long)id,data,level,xcx_native_enemy_slots());}
        return 0;
    }
    unsigned previous=xcx_native_enemy_slot_select((unsigned)chosen);int taken=0;
    if(!atomic_flag_test_and_set_explicit(&busy,memory_order_acquire)){
        if(world(c)&&fresh(receive.master_ms)){
            xcx_native_enemy_slot_bind_identity(data,level,scale);
            if(object_owned(object,control,id)&&call(c,MAIN(0x1732d30),1,control,0,0)==control){
                receive.object=object;receive.control=control;receive.id=id;receive.pinned=1;
                xcx_native_enemy_slot_bind_id(id);taken=1;
                rt_log("native remote enemy: slot %u takes the host's type4 object id %llx data %u level %u scale %u from the object the original reader filled",
                    (unsigned)chosen,(unsigned long long)id,data,level,scale);
            }else xcx_native_enemy_slot_bind_identity(0,0,0);
        }
        atomic_flag_clear_explicit(&busy,memory_order_release);
    }
    xcx_native_enemy_slot_select(previous);
    return taken;
}
/* The slot's own bookkeeping after a read of its object. */
static void read_native(uint64_t object){
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return;
    if(!receive.dying&&receive.pinned&&object==receive.object){
        if(natural_record_removing(object,receive.id)){
            static unsigned removing_reports;
            if(removing_reports<16){removing_reports++;
                rt_log("native remote enemy: host's final update removes natural enemy %llx natively (record flags); original removal continues",
                    (unsigned long long)receive.id);}
        }else if(!receive.active&&active_values(object)){
            receive.active=1;
            /* The values other modules ask this slot for (as the first whole
               record used to bind them): maximum HP, part count, full state. */
            uint32_t hp=word(object,0x264),state=word(object,0x344);uint64_t parts=field(object,0x2a8);
            if(hp&&hp<=INT32_MAX&&!xcx_native_enemy_spec_max_hp())(void)xcx_native_enemy_spec_bind_max((int32_t)hp);
            if(parts<=XCX_NATIVE_ENEMY_PARTS_MAX)(void)xcx_native_enemy_spec_bind_parts(parts);
            if(byte_is(object,0x340,1))(void)xcx_native_enemy_spec_bind_full_state(state);
            rt_log("native remote enemy: active host properties received; actor creation eligible");
        }
        receive.readers++;
    }
    atomic_flag_clear_explicit(&busy,memory_order_release);
}
static int post_read_native(Cpu *c){
    uint64_t object=c->x[0],id=field(object,0x20);
    if(c->x[30]!=MAIN(0x3b00d8)||!id||(id>>48)!=other_peer())return 0;
    int s=slot_holding(id);
    if(s<0){
        int r=claim_native(c,object,id);
        if(r==0)unclaimed_note(id);
        if(r<=0)return 0;
        unclaimed_drop(id);s=slot_holding(id);
        if(s<0)return 0;
    }
    unsigned previous=xcx_native_enemy_slot_select((unsigned)s);
    read_native(object);
    xcx_native_enemy_slot_select(previous);
    return 0;
}
/* Controller tick: the remembered ids, through the original typed lookup. */
static void claim_unclaimed(Cpu *c){
    static unsigned char *scratch;static uint64_t last;uint64_t now=plat_now_ms();
    if(now-last<100)return;
    last=now;
    uint64_t typed=field(field(MAIN(0x1d55f48),0),0);
    if(!typed||typed!=field(MAIN(0x1fefb88),0)||!rt_dispatch_lookup(MAIN(0x45a3e0))||!rt_dispatch_lookup(SDK(0x5b79f0)))return;
    if(!scratch)scratch=mem_kernel_alloc(0x100,16);
    if(!scratch)return;
    for(unsigned i=0;i<128;i++){
        uint64_t id=unclaimed[i];
        if(!id)continue;
        if(slot_holding(id)>=0){unclaimed[i]=0;continue;}
        memset(scratch,0,0x100);
        (void)call(c,MAIN(0x45a3e0),2,typed,id,(uint64_t)(uintptr_t)scratch);
        uint64_t object,control;memcpy(&object,scratch,8);memcpy(&control,scratch+8,8);
        int r=object?claim_native(c,object,id):-1;   /* no such object any more: the original removed it */
        if(control)(void)call(c,SDK(0x5b79f0),1,control,0,0);
        if(r){
            unclaimed[i]=0;
            if(r>0){
                int s=slot_holding(id);
                if(s>=0){unsigned previous=xcx_native_enemy_slot_select((unsigned)s);read_native(object);xcx_native_enemy_slot_select(previous);}
            }
        }
    }
}
int xcx_native_enemy_receive_post_read(Cpu *c){
    if(c)xcx_native_guest_enemies_read_probe(c->x[0]);
    if(native_receive()&&c)return post_read_native(c);
    /* The dispatching slot whose host id the read object carries; otherwise
       the first dispatching slot, whose original checks then refuse it. */
    int chosen=-1;uint64_t id=c?field(c->x[0],0x20):0;
    for(unsigned s=0;s<xcx_native_enemy_slots();s++)if(receives[s].enabled&&receives[s].dispatching){
        if(id&&receives[s].dispatch_id==id){chosen=(int)s;break;}
        if(chosen<0)chosen=(int)s;
    }
    if(chosen<0)return 0;
    /* Milestone 2: the original removal of a natural enemy no slot is
       dispatching reads that object too (V162 late join: a removal shared a
       carrier with another enemy's update, and the first dispatching slot
       met the removed object). That read is the game's own. */
    if(id && receives[chosen].dispatch_id!=id && xcx_native_enemy_receive_natural_removal(id))return 0;
    unsigned previous=xcx_native_enemy_slot_select((unsigned)chosen);
    int r=post_read_one(c);
    xcx_native_enemy_slot_select(previous);return r;
}
int xcx_native_enemy_receive_component(Cpu *c){
    unsigned slot=0;
    for(unsigned s=0;s<xcx_native_enemy_slots();s++)if(receives[s].attempted&&c->x[0]==receives[s].component)slot=s;
    unsigned previous=xcx_native_enemy_slot_select(slot);
    int r=component_one(c);
    xcx_native_enemy_slot_select(previous);return r;
}
void xcx_native_enemy_receive_actor(Cpu *c,uint64_t actor,float dt){
    for(unsigned s=0;s<xcx_native_enemy_slots();s++){
        unsigned previous=xcx_native_enemy_slot_select(s);
        actor_one(c,actor,dt);
        xcx_native_enemy_slot_select(previous);
    }
}
static uint64_t bound[16];static unsigned bound_count;
/* V196 (V195 manual: the bound boss copy stood still at its spawn point while
   the host's boss fought elsewhere): the placement path's post-spawn setup
   0x384f70 (bl at 0x384bc8) re-applies level/stats from the placement (0xfe3f4,
   level 0 here) and registers the actor with the field's enemy manager; the
   copy already got that setup when the guest created it (0x12453c). Skip the
   second run for a bound copy so it stays the host's. */
int xcx_native_enemy_receive_placement_setup(Cpu *c){
    if(!c || c->x[30]!=MAIN(0x384bcc) || !c->x[0])return 0;
    for(unsigned i=0;i<bound_count;i++)if(bound[i]==c->x[0]){
        static unsigned reports;
        if(reports<16){reports++;rt_log("native remote enemy: placement setup 0x384f70 skipped for the bound host copy %llx",(unsigned long long)c->x[0]);}
        return 1;
    }
    return 0;
}
/* V198 (V197 manual: the host started the quest first and its boss copy was
   fighting 20 m from the placement point when the guest's own quest asked for
   the boss; the 8 m limit refused it, the guest's event waited for a boss that
   never came and the guest lost control): the scripted placement takes the
   nearest live, unbound copy of the same enemy data within 150 m. */
static uint64_t placement_copy(uint16_t data,const float xyz[3],int bind);
uint64_t xcx_native_enemy_receive_bind_placement(uint16_t data,const float xyz[3]){return placement_copy(data,xyz,1);}
/* V274: the same search without taking the copy (coop_native_quest_placement.c). */
uint64_t xcx_native_enemy_receive_placement_copy(uint16_t data,const float xyz[3]){return placement_copy(data,xyz,0);}
static uint64_t placement_copy(uint16_t data,const float xyz[3],int bind){
    if(!data || !xyz)return 0;
    /* V460: a bound copy is remembered only while it is a slot's living actor. The list was never emptied:
       after 16 bindings in one process no further binding was recorded (two spawners could then take one
       copy), and the address of a copy long gone kept a new actor at that address from being bound. */
    {unsigned keep=0;
     for(unsigned i=0;i<bound_count;i++){int alive=0;
         for(unsigned s=0;s<xcx_native_enemy_slots() && !alive;s++)
             alive=receives[s].actor==bound[i] && !receives[s].dying && resolve(receives[s].handle)==bound[i];
         if(alive)bound[keep++]=bound[i];}
     bound_count=keep;}
    uint64_t best=0;float best_d=150.0f*150.0f;
    for(unsigned s=0;s<xcx_native_enemy_slots();s++){
        const struct ReceiveSlot *r=&receives[s];float at[3];uint16_t d=0;int32_t hp=0;
        /* V258 (user's V257 session native-manual-v257-quest-20261123-135725814-51228:
           the guest's quest asked for the boss 2 ms before this slot called
           its copy "ready" - the copy had been created 134 ms earlier - was
           refused, and the guest stood frozen; on V204 the request came 9 s
           after the host's and found a ready copy). "Ready" is a state of
           ours (component active, model started). The original placement
           path hands the script an actor it has just created, before any
           activation, so a created copy is what the script expects; the
           HP term applies once the copy is active. */
        if(!r->attempted || !r->actor || r->dying || resolve(r->handle)!=r->actor || !rd(r->actor+0x28c,&d,2) || d!=data ||
           !rd(r->actor+0x50,at,12) || !pointer(field(r->actor,0x200)) ||
           (r->ready && (!rd(field(r->actor,0x200)+0x250,&hp,4) || hp<=0)))continue;
        float dx=at[0]-xyz[0],dy=at[1]-xyz[1],dz=at[2]-xyz[2];
        float dist=dx*dx+dy*dy+dz*dz;
        if(dist>best_d)continue;
        int seen=0;for(unsigned i=0;i<bound_count;i++)if(bound[i]==r->actor)seen=1;
        if(seen)continue;
        best=r->actor;best_d=dist;
    }
    if(bind && best && bound_count<16)bound[bound_count++]=best;
    return best;
}
uint32_t xcx_native_enemy_receive_nearest_handle(void){
    float from[3];uint64_t master=0;uint32_t best=0;float best_d=0;
    for(unsigned s=0;s<xcx_native_enemy_slots() && !master;s++)if(receives[s].master)master=receives[s].master;
    if(!master || !rd(master+0x50,from,12))return 0;
    for(unsigned s=0;s<xcx_native_enemy_slots();s++){
        const struct ReceiveSlot *r=&receives[s];float at[3];
        if(!r->ready || !r->actor || r->dying || resolve(r->handle)!=r->actor || !rd(r->actor+0x50,at,12))continue;
        float dx=at[0]-from[0],dz=at[2]-from[2],d=dx*dx+dz*dz;
        if(!best || d<best_d){best=r->handle;best_d=d;}
    }
    return best;
}
/* V192 diagnostic (V191 manual: a lake enemy the guest had created was not
   drawn where the host's stood): every 10 s, the guest's copies within 150 m
   of its player, by id, position and distance, to compare with the host's
   'shared near' line. Read-only, 60 reports at most. */
static void copies_near(void){
    static uint64_t last;static unsigned reports;uint64_t now=plat_now_ms();
    /* V455: 720 reports (two hours), was 60 */
    if(reports>=720 || now-last<10000)return;
    float from[3];uint64_t master=0;
    for(unsigned s=0;s<xcx_native_enemy_slots() && !master;s++)if(receives[s].master)master=receives[s].master;
    if(!xcx_native_skell_own_place(from) && (!master || !rd(master+0x50,from,12)))return;   /* V456: a rider's place is its Skell's */
    last=now;reports++;
    char text[900];int n=0;text[0]=0;unsigned listed=0,ready=0;
    for(unsigned s=0;s<xcx_native_enemy_slots();s++){
        const struct ReceiveSlot *r=&receives[s];float at[3];
        if(!r->ready || !r->actor || resolve(r->handle)!=r->actor || !rd(r->actor+0x50,at,12))continue;
        ready++;
        float dx=at[0]-from[0],dz=at[2]-from[2],d=sqrtf(dx*dx+dz*dz);
        if(d>150.0f || n<0 || (size_t)n>=sizeof text-60)continue;
        n+=snprintf(text+n,sizeof text-(size_t)n," %llx@%.0f,%.0f,%.0f/%.0f",(unsigned long long)(r->id&0xffffffu),at[0],at[1],at[2],d);listed++;
    }
    rt_log("native remote enemy: copies near: player %.0f,%.0f,%.0f ready %u within 150 m %u:%s",from[0],from[1],from[2],ready,listed,text);
    rt_log("native remote enemy: copies near count: ms %llu ready %u within 150 m %u",(unsigned long long)now,ready,listed);
}
int xcx_native_enemy_receive_controller(Cpu *c,uint64_t controller,unsigned role,int ready,int closing){
    int quiet=1;
    for(unsigned s=0;s<xcx_native_enemy_slots();s++){
        unsigned previous=xcx_native_enemy_slot_select(s);
        if(!controller_one(c,controller,role,ready,closing))quiet=0;
        xcx_native_enemy_slot_select(previous);
    }
    if(local_role&&role==local_role&&native_receive()&&c&&c==kern_cpu()&&!closing)claim_unclaimed(c);
    if(role==2)copies_near();
    if(role==2&&c&&c==kern_cpu()&&!closing)xcx_native_guest_enemies_tick(c,controller,xcx_native_enemies_guest_in_session());
    return quiet;
}
