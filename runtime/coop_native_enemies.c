#include <stdlib.h>
#include "coop_native_skell.h"
#include "coop_native_admission.h"
#include "coop_native_enemies.h"
#include "coop_native_guest_enemies.h"
#include "coop_native_enemy_floor.h"
#include "coop_native_combat_runtime.h"
#include "coop_native_enemy_action_observe.h"
#include "coop_native_enemy_status22.h"
#include "coop_native_player_flow.h"
#include "coop_native_player_packet.h"
#include "coop_native_players.h"
#include "coop_area_gate.h"
#include "cfg.h"
#include "coop_native_enemy_wire.h"
#include "coop_native_enemy_receive.h"
#include "coop_native_enemy_spec.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define SDK(x) (MOD_SDK_BASE+UINT64_C(x))
/* Milestone 1 step 2: one state per shared enemy slot; `enemy` is the
   current slot's. Exported entry points select the slot (by actor, object,
   handle or id) and restore the caller's slot. */
static struct EnemySlot {
    unsigned enabled,initialized,attempted,pinned,ready,publishing,closing,retiring,retired,fault,held;
    uint64_t controller,session,manager,interface,interface_control,owner,tls,thread;
    uint64_t master,master_ms,actor_ms,actor,component,battle,object,control,id,last_log,dying;
    uint64_t awaiting_removal;   /* milestone 2: previous natural occupant (V166) */
    uint64_t releasing;          /* V181: ms the slot's far idle enemy was chosen to give way to a nearer one */
    unsigned release_requested;  /* V181: the game's retirement request was made */
    uint32_t master_handle,handle,area_class,map;
    XcxCoopAreaSnapshot area;
    XcxCoopAreaGate gate;
    unsigned char *scratch;
    const char *wait_reason;
    unsigned wait_reports;
    unsigned char initial_values[XCX_NATIVE_ENEMY_VALUES];
} enemies[XCX_NATIVE_ENEMY_SLOTS];
#define enemy (enemies[xcx_native_enemy_slot()])
static atomic_flag busy=ATOMIC_FLAG_INIT;
static atomic_flag retirement_trace_busy=ATOMIC_FLAG_INIT;
static unsigned retirement_trace_count[3];
static unsigned release_trace_count;
static const char *engagement_refusals[4];
static unsigned engagement_refusal_count,engagement_count;

static int pointer(uint64_t p) { return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7); }
static int rd(uint64_t p,void *v,size_t n) {
    return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);
}
static uint64_t field(uint64_t p,unsigned off) {
    uint64_t v=0;if(pointer(p))(void)rd(p+off,&v,8);return v;
}
static uint32_t word(uint64_t p,unsigned off) {
    uint32_t v=0;if(pointer(p))(void)rd(p+off,&v,4);return v;
}
static int byte_is(uint64_t p,unsigned off,unsigned want) {
    uint8_t v;return pointer(p) && rd(p+off,&v,1) && v==want;
}
static int half_is(uint64_t p,unsigned off,unsigned want) {
    uint16_t v;return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && rd(p+off,&v,2) && v==want;
}
static uint64_t resolve(uint32_t h) {
    uint8_t ready;uint32_t generation;uint64_t actor;
    if(!(h&0x7ffffu) || !rd(MAIN(0x1df58c0),&ready,1) || !(ready&1))return 0;
    uint64_t p=MAIN(0x1dc1868)+(uint64_t)((h>>19)&0xfff)*0x18;
    if(h&0x80000000u)p+=0x1a028;
    return rd(p+0x20,&generation,4) && generation==(h&0x7ffffu) &&
        rd(p+0x10,&actor,8) && pointer(actor)?actor:0;
}
static void fail(const char *why) {
    if(!enemy.fault)rt_log("native enemy: quarantined: %s; no retry or forced cleanup",why);
    enemy.fault=1;
}
/* Passthrough (experimental): a gameplay-state check of our own adapter step
   logs and skips only that step instead of quarantining the slot. */
static int pass(const char *why){static unsigned notes;return xcx_native_passthrough_note(&notes,"host enemy",why);}
/* Relaxed admission: a world reset (new slot0 master generation) retires the
   spawned enemy natively (request-1ef7e0 and unregister-bae8b0 are logged by
   the original code). Start over from the initial state so the ordinary
   spawn path runs again once the remote player is ready; the enemy wire
   baseline is cleared for the new object identity. */
static int relaxed_enemy_rebind(void){const char *v=cfg_get("XCX_NATIVE_ADMISSION");return v && (!strcmp(v,"relaxed")||!strcmp(v,"passthrough"));}
static unsigned respawns;
static uint64_t retired_ids[XCX_NATIVE_ENEMY_SLOTS],world_waits[XCX_NATIVE_ENEMY_SLOTS];
#define retired_id (retired_ids[xcx_native_enemy_slot()])
#define world_wait_ms (world_waits[xcx_native_enemy_slot()])
uint64_t xcx_native_enemies_retired_id(void){return retired_id;}
/* V191 (V190 manual: a level 28 Tyrant 'follows everywhere'): slot 0 spawned
   the milestone-1 test enemy (data 2139) next to the host at session start and
   again after every world reset, which now includes every fast travel. With
   natural sharing in passthrough, slot 0 keeps its session role (controller,
   master, owner thread; natural sharing and swaps run on its tick) but spawns
   no test enemy; its readiness gates stand in for the test enemy's readiness. */
static int session_test_enemy(void){return !(xcx_native_enemy_natural_enabled() && xcx_native_passthrough());}
static int slot0_anchor;
static int world_reset(Cpu *c,uint64_t controller) {
    if(!relaxed_enemy_rebind() || !enemy.initialized || enemy.closing || controller!=enemy.controller ||
       !c || c!=kern_cpu())return 0;
    uint32_t slot0=word(MAIN(0x1df58d0),0xc);
    if(!slot0 || slot0==enemy.master_handle)return 0;
    respawns++;
    rt_log("native enemy: world reset (master %08x -> %08x); previous enemy id %llx retired natively; respawn %u pending",
        enemy.master_handle,slot0,(unsigned long long)enemy.id,respawns);
    if(enemy.id)retired_id=enemy.id;
    if(xcx_native_enemy_slot()==0)slot0_anchor=0;
    unsigned enabled=enemy.enabled;memset(&enemy,0,sizeof enemy);enemy.enabled=enabled;
    xcx_native_enemy_slot_bind_id(0);xcx_native_enemy_slot_bind_identity(0,0,0);
    world_wait_ms=0;
    xcx_native_enemy_wire_reset();
    return 1;
}
static int wait_gate(const char *why) {
    if(enemy.wait_reason!=why && enemy.wait_reports<8) {
        enemy.wait_reason=why;enemy.wait_reports++;
        rt_log("native enemy: waiting: %s",why);
    }
    return 0;
}
static int master(uint64_t *actor,uint32_t *handle,XcxCoopAreaSnapshot *area) {
    unsigned char party[0x54],again[0x54];uint32_t h,flags;uint8_t cleanup;
    /* V212: selector 0 (riding the Skell, 0x174d14) keeps the same master. */
    if(!rd(MAIN(0x1df58d0),party,sizeof party) || party[0x15]!=1 || party[0x16]>1)return 0;
    memcpy(&h,party+0xc,4);uint64_t a=resolve(h);
    if(!a || !byte_is(a,0xb4,2) || word(a,0x130)!=h || !half_is(a,0x28e,0) ||
       !rd(a+0xd0,&flags,4) || (flags&((1u<<6)|(1u<<16))) ||
       !rd(a+0xd6,&cleanup,1) || (cleanup&6) ||
       !xcx_coop_observe_area(MOD_MAIN_BASE,rd,area) ||
       !rd(MAIN(0x1df58d0),again,sizeof again) || memcmp(party,again,sizeof party))return 0;
    *actor=a;*handle=h;return 1;
}
static int owner(Cpu *c) {
    return c && c==kern_cpu() && c->thread && c->tpidr && enemy.owner==plat_thread_id() &&
        enemy.tls==c->tpidr && enemy.thread==(uint64_t)(uintptr_t)c->thread &&
        field(enemy.controller,0)==MAIN(0x1c56bc0) && field(enemy.controller,0x18)==enemy.session &&
        field(enemy.session,0x78)==enemy.manager && field(enemy.manager,0)==MAIN(0x1ca1e68) &&
        field(enemy.manager,0x38)==1 && field(enemy.controller,0x10f0)==enemy.interface &&
        field(enemy.controller,0x10f8)==enemy.interface_control &&
        field(enemy.interface,0)==MAIN(0x1c55fe8);
}
static int world_uncached(Cpu *c) {
    uint64_t a;uint32_t h,map;XcxCoopAreaSnapshot area={0};
    uint64_t service=field(field(MAIN(0x1e0cc48),0),0x78);
    return owner(c) && field(service,0xcf0)==enemy.controller &&
        rd(MAIN(0x1f97dbc),&map,4) && map==enemy.map &&
        master(&a,&h,&area) && a==enemy.master && h==enemy.master_handle &&
        !memcmp(&area,&enemy.area,sizeof area) && byte_is(enemy.controller,0x10e9,0) &&
        byte_is(enemy.interface,0x21,0);
}
/* Step 3 (16 slots): every slot verifies the same world - the same
   controller, master, map and area - so a result is reused for the same
   inputs within the same millisecond (V146: 16 identical verifications per
   tick and per master update cut the frame rate to ~18 fps). */
typedef struct WorldKey {Cpu *c;uint64_t ms,controller,session,manager,interface,interface_control,owner,tls,thread,master;
    uint32_t master_handle,map,live_map,slot0;uint8_t gate,interface_flag;XcxCoopAreaSnapshot area;} WorldKey;
static WorldKey world_key;static int world_result;
static int world(Cpu *c) {
    if(xcx_native_enemy_slots()<=1)return world_uncached(c);
    WorldKey k;memset(&k,0,sizeof k);
    (void)rd(MAIN(0x1f97dbc),&k.live_map,4);(void)rd(MAIN(0x1df58d0)+0xc,&k.slot0,4);
    (void)rd(enemy.controller+0x10e9,&k.gate,1);(void)rd(enemy.interface+0x21,&k.interface_flag,1);
    k.c=c;k.ms=plat_now_ms();k.controller=enemy.controller;k.session=enemy.session;k.manager=enemy.manager;
    k.interface=enemy.interface;k.interface_control=enemy.interface_control;k.owner=enemy.owner;k.tls=enemy.tls;
    k.thread=enemy.thread;k.master=enemy.master;k.master_handle=enemy.master_handle;k.map=enemy.map;k.area=enemy.area;
    if(k.ms && !memcmp(&k,&world_key,sizeof k))return world_result;
    world_result=world_uncached(c);world_key=k;return world_result;
}
/* V109: also current while the verified paused world froze the callback. */
static int fresh(uint64_t now,uint64_t when) { return (when && now>=when && now-when<=250) || xcx_native_players_paused_since(when); }
static uint64_t call(Cpu *c,uint64_t fn,unsigned n,const uint64_t *a,int zero_yaw) {
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    if(zero_yaw)c->v[0]=0;
    uint64_t result=rt_call(c,fn,(int)n,a[0],a[1],a[2],a[3],a[4],a[5],a[6],a[7]);
    *c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return result;
}
static uint64_t call1(Cpu *c,uint64_t fn,uint64_t value) {
    uint64_t a[8]={value};return call(c,fn,1,a,0);
}
/* key1 (object +0xa8): a scripted enemy carries (map, 0); a natural
   placement enemy (step 3) carries (0, placement bank). */
static int key1_owned(uint64_t object,uint32_t map) {
    if(!xcx_native_enemy_slot_natural())return half_is(object,0xa8,map) && half_is(object,0xaa,0);
    uint16_t key1[2];
    return rd(object+0xa8,key1,4) && (key1[0]==map || !key1[0]) && key1[1]<=15;
}
static int object_owned(void) {
    uint64_t strong,record_strong,record=field(enemy.object,0x38),control=field(enemy.object,0x40);
    uint8_t removed;
    return pointer(enemy.control) && enemy.object==enemy.control+0x20 &&
        field(enemy.control,0)==MAIN(0x1c56410) && rd(enemy.control+8,&strong,8) && strong<=0x100000 &&
        field(enemy.object,0)==MAIN(0x1c557f8) && field(enemy.object,8)==enemy.object &&
        field(enemy.object,0x10)==enemy.control && field(enemy.object,0x18)==enemy.manager+0x28 &&
        field(enemy.object,0x20)==enemy.id && enemy.id && (enemy.id>>48)==1 &&
        field(enemy.object,0x28)==1 && byte_is(enemy.object,0x30,1) && byte_is(enemy.object,0x48,1) &&
        record && control && record==control+0x20 && field(record,0)==enemy.id &&
        rd(control+8,&record_strong,8) && record_strong<=0x100000 &&
        half_is(record,8,4) && half_is(MAIN(0x1d869cc),0,4) &&
        rd(record+0xc,&removed,1) && !(removed&2) &&
        (!(enemy.handle&0x80000000u) || xcx_native_enemy_slot_natural()) && word(enemy.object,0x60)==(enemy.handle&0x7ffffu) &&
        key1_owned(enemy.object,enemy.map) &&
        (xcx_native_enemy_slot_natural() || half_is(enemy.object,0x218,0)) && half_is(enemy.object,0x21a,xcx_native_enemy_spec_data()) &&
        word(enemy.object,0x180)==xcx_native_enemy_spec_scale() && byte_is(enemy.object,0x21e,xcx_native_enemy_spec_level());
}
/* Step 3 diagnostic: the first object_owned term that fails. */
static const char *object_owned_why(void) {
    uint64_t strong,record_strong,record=field(enemy.object,0x38),control=field(enemy.object,0x40);uint8_t removed;
    if(!pointer(enemy.control) || enemy.object!=enemy.control+0x20)return "object/control layout";
    if(field(enemy.control,0)!=MAIN(0x1c56410))return "control vtable";
    if(!rd(enemy.control+8,&strong,8) || strong>0x100000)return "control strong count";
    if(field(enemy.object,0)!=MAIN(0x1c557f8) || field(enemy.object,8)!=enemy.object || field(enemy.object,0x10)!=enemy.control)return "object header";
    if(field(enemy.object,0x18)!=enemy.manager+0x28)return "object manager";
    if(field(enemy.object,0x20)!=enemy.id || !enemy.id || (enemy.id>>48)!=1)return "object id";
    if(field(enemy.object,0x28)!=1 || !byte_is(enemy.object,0x30,1) || !byte_is(enemy.object,0x48,1))return "object state bytes";
    if(!record || !control || record!=control+0x20 || field(record,0)!=enemy.id)return "registration record";
    if(!rd(control+8,&record_strong,8) || record_strong>0x100000)return "record strong count";
    if(!half_is(record,8,4) || !half_is(MAIN(0x1d869cc),0,4))return "record type/global";
    if(!rd(record+0xc,&removed,1) || (removed&2))return "record removed";
    /* Natural enemies live in the second actor bank (handle bit 31). */
    if(((enemy.handle&0x80000000u) && !xcx_native_enemy_slot_natural()) || word(enemy.object,0x60)!=(enemy.handle&0x7ffffu))return "object token";
    if(!key1_owned(enemy.object,enemy.map))return "object map";
    if((!xcx_native_enemy_slot_natural() && !half_is(enemy.object,0x218,0)) || !half_is(enemy.object,0x21a,xcx_native_enemy_spec_data()))return "object data";
    if(word(enemy.object,0x180)!=xcx_native_enemy_spec_scale())return "object scale";
    if(!byte_is(enemy.object,0x21e,xcx_native_enemy_spec_level()))return "object level";
    return "ok";
}
static int actor_owned(int retiring) {
    uint32_t flags;uint8_t cleanup,enabled,gate;int32_t hp,maximum;uint64_t cached;
    return resolve(enemy.handle)==enemy.actor && field(enemy.actor,0)==MAIN(0x1c33200) &&
        byte_is(enemy.actor,0xb4,5) && word(enemy.actor,0x130)==enemy.handle &&
        half_is(enemy.actor,0x28c,xcx_native_enemy_spec_data()) && rd(enemy.actor+0xd0,&flags,4) &&
        /* V354 (user's V353 session: the worm was promoted and adopted, and every
           update of its actor ended in "own enemy update binding", passed on
           and then skipped, so the slot was never ready and nothing was
           published; this comparison refused actor flag bit 16, which that
           enemy carries, flags 0217200d, 0205200f). Bit 16 is the enemy's own
           state and says nothing about whose actor this is; only bit 6, the
           mark of another game's copy, is refused. */
        !(flags&(1u<<6)) && rd(enemy.actor+0xd6,&cleanup,1) &&
        !(cleanup&4) && (retiring || !(cleanup&2)) &&
        field(enemy.actor,0x1c8)==enemy.object && field(enemy.actor,0x1d0)==enemy.control &&
        field(enemy.actor,0x1d8)==enemy.component && field(enemy.component,0)==MAIN(0x1c33958) &&
        word(enemy.component,8)==enemy.handle && field(enemy.component,0x10)==enemy.actor &&
        rd(enemy.component+0x60,&enabled,1) && enabled<=1 &&
        rd(enemy.component+0x20,&gate,1) && !gate &&
        pointer(field(enemy.actor,0x1f0)) && field(enemy.actor,0x200)==enemy.battle &&
        field(enemy.battle,0)==MAIN(0x1c31748) && word(enemy.battle,8)==enemy.handle &&
        rd(enemy.battle+0x10,&cached,8) && (!cached || cached==enemy.actor) &&
        half_is(enemy.battle,0x3e3e,xcx_native_enemy_spec_level()) && rd(enemy.battle+0x250,&hp,4) &&
        rd(enemy.battle+0x254,&maximum,4) && (hp>0 || (!hp && xcx_native_enemy_death_allowed())) && hp<=maximum;
}
/* Read the serializer's exact eleven value spans. Never serialize host memory
   ourselves: this snapshot is authority for admission of the native wire. */
typedef struct {
    uint64_t count,host,guest;
    unsigned char row[XCX_NATIVE_ENEMY_EFFECT_BYTES];
} WireStatus;
static int wire_values(unsigned char out[XCX_NATIVE_ENEMY_VALUES],WireStatus *status) {
    static const unsigned offsets[11]={0x58,0xa8,0xe8,0x138,0x180,0x1c0,0x218,0x260,0x2f0,0x340,0x388};
    static const unsigned lengths[11]={16,4,12,8,4,24,8,80,16,8,1};
    unsigned offset=0;uint64_t count_again;uint8_t marker_again;
    memset(status,0,sizeof *status);
    /* Relaxed (milestone 1): up to 8 status rows on the enemy; the first is
       validated and published as before, later rows by the decoder. */
    {
        const char *admission=cfg_get("XCX_NATIVE_ADMISSION");
        int relaxed=admission && (!strcmp(admission,"relaxed")||!strcmp(admission,"passthrough"));
        if(!rd(enemy.object+0x1740,&status->count,8) || status->count>(relaxed?8u:1u))return 0;
    }
    for(unsigned i=0;i<11;i++) {
        if(!rd(enemy.object+offsets[i],out+offset,lengths[i]))return 0;
        offset+=lengths[i];
    }
    if(status->count){
        /* The current-owner adapter requires explicit living native mode and
           proves the exact status22 null-resource route. Its host binding
           does not acquire this lock or call wire_values. The constructor
           cannot pass that ready/publishing authority. */
        unsigned char row_again[XCX_NATIVE_ENEMY_EFFECT_BYTES];
        if(out[180]!=1 || !rd(enemy.object+0x390,status->row,sizeof status->row) ||
           !xcx_native_enemy_status22_authority(enemy.id,&status->host,&status->guest,NULL) ||
           !xcx_native_enemy_status22_row(status->row,sizeof status->row,status->host,status->guest) ||
           !rd(enemy.object+0x390,row_again,sizeof row_again) || memcmp(status->row,row_again,sizeof row_again))return 0;
    }
    return rd(enemy.object+0x1740,&count_again,8) && count_again==status->count &&
        rd(enemy.object+0x388,&marker_again,1) && marker_again==out[180];
}
int xcx_native_enemies_wire_snapshot(XcxNativeEnemyWireSnapshot *out) {
    if(!out || !enemy.enabled || !enemy.initialized || !enemy.pinned || enemy.closing || enemy.fault ||
       atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    XcxNativeEnemyWireSnapshot s={0};unsigned char again[XCX_NATIVE_ENEMY_VALUES];int32_t hp_again[2];WireStatus status,status_again;
    int ok=world(kern_cpu()) && fresh(plat_now_ms(),enemy.master_ms) && object_owned() && actor_owned(0) &&
        rd(enemy.battle+0x250,&s.hp,8) && wire_values(s.current,&status) && wire_values(again,&status_again) &&
        !memcmp(s.current,again,sizeof again) && !memcmp(&status,&status_again,sizeof status) && rd(enemy.battle+0x250,hp_again,8) &&
        hp_again[0]==s.hp && hp_again[1]==s.max_hp && (s.hp>0 || (!s.hp && xcx_native_enemy_death_allowed())) && s.hp<=s.max_hp;
    if(ok) {
        s.id=enemy.id;
        memcpy(s.initial,enemy.initial_values,sizeof s.initial);*out=s;
    }
    atomic_flag_clear_explicit(&busy,memory_order_release);return ok;
}
static int terminal_binding_seed(Cpu *c,XcxNativeEnemyTerminalBinding *s){
    if(!enemy.enabled||!enemy.initialized||!enemy.pinned||!enemy.ready||
       enemy.closing||enemy.retiring||enemy.retired||enemy.fault||!world(c)||
       !fresh(plat_now_ms(),enemy.master_ms)||!fresh(plat_now_ms(),enemy.actor_ms))return 0;
    *s=(XcxNativeEnemyTerminalBinding){.controller=enemy.controller,.session=enemy.session,
        .manager=enemy.manager,.actor=enemy.actor,.component=enemy.component,.battle=enemy.battle,
        .object=enemy.object,.control=enemy.control,.id=enemy.id,.owner_thread=enemy.owner,
        .tls=enemy.tls,.thread=enemy.thread,.role=1,.handle=enemy.handle,
        .token=enemy.handle&0x7ffffu,.map=enemy.map};
    return 1;
}
int xcx_native_enemies_terminal_binding(Cpu *c,unsigned enabled,XcxNativeEnemyTerminalBinding *out){
    if(!out)return 0;memset(out,0,sizeof *out);if(enabled!=1)return 0;
    XcxNativeEnemyTerminalBinding before={0},after={0},sample={0};
    if(!terminal_binding_seed(c,&before)||!xcx_native_enemy_terminal_binding_snapshot(&before,rd,&sample)||
       !terminal_binding_seed(c,&after)||memcmp(&before,&after,sizeof before))return 0;
    *out=sample;return 1;
}
/* V272: how many slots hold a shared enemy of this session at all, whether
   or not its liveness stamps are fresh at this instant (see
   rt_native_action_drain). */
unsigned xcx_native_enemies_shared_present(void) {
    unsigned n=0;
    for(unsigned s=0;s<xcx_native_enemy_slots();s++) {
        const struct EnemySlot *e=&enemies[s];
        if(e->enabled && e->initialized && e->pinned && e->ready && e->publishing && !e->closing && !e->retiring && !e->retired && !e->fault)n++;
    }
    return n;
}
int xcx_native_enemies_combat_binding(Cpu *c,XcxNativeEnemyCombatBinding *out) {
    if(!out)return 0;
    memset(out,0,sizeof *out);
    if(!enemy.enabled||!enemy.initialized||!enemy.pinned||!enemy.ready||!enemy.publishing||
       enemy.closing||enemy.retiring||enemy.retired||enemy.fault||!world(c)||
       !fresh(plat_now_ms(),enemy.master_ms)||!fresh(plat_now_ms(),enemy.actor_ms)||
       !object_owned()||!actor_owned(0))return 0;
    int32_t hp[2],again[2];
    if(!rd(enemy.battle+0x250,hp,sizeof hp)||!rd(enemy.battle+0x250,again,sizeof again)||
       memcmp(hp,again,sizeof hp)||hp[0]<=0||hp[0]>hp[1])return 0;
    *out=(XcxNativeEnemyCombatBinding){.controller=enemy.controller,.session=enemy.session,
        .id=enemy.id,.object=enemy.object,.control=enemy.control,.actor=enemy.actor,
        .battle=enemy.battle,.handle=enemy.handle,.hp=hp[0],.max_hp=hp[1],.ready=1};
    return 1;
}
/* V241 (V240 manual: the host got its kill rewards, the guest none). The
   original raises the enemy's death event (0x2f, the case at 0x1a4204 that
   grants a kill's rewards) when its HP reaches 0 and publishes it like every
   other action record of that enemy. The combat binding above ends at HP 0,
   so the host's action drain no longer named this enemy and dropped exactly
   that record; the guest's copy was then removed without ever running the
   original death handler. This is the same enemy for as long as its slot
   holds it: an identity for forwarding its last records, with HP 0, until the
   slot retires. Not a combat authority (no living HP). */
int xcx_native_enemies_dying_binding(Cpu *c,XcxNativeEnemyCombatBinding *out) {
    if(!out)return 0;
    memset(out,0,sizeof *out);
    if(!enemy.enabled||!enemy.initialized||!enemy.pinned||!enemy.ready||!enemy.id||
       enemy.closing||enemy.retired||enemy.fault||!world(c))return 0;
    int dead=enemy.dying!=0;
    if(!dead) {
        /* Not yet noticed by the controller tick: the actor is still there
           with HP 0. A living enemy is never a dying one. */
        int32_t hp=1;
        if(resolve(enemy.handle)!=enemy.actor||field(enemy.actor,0x200)!=enemy.battle||
           !rd(enemy.battle+0x250,&hp,4)||hp>0)return 0;
    }
    *out=(XcxNativeEnemyCombatBinding){.controller=enemy.controller,.session=enemy.session,
        .id=enemy.id,.object=enemy.object,.control=enemy.control,.actor=enemy.actor,
        .battle=enemy.battle,.handle=enemy.handle,.hp=0,.max_hp=0,.ready=1};
    return 1;
}
/* Diagnostic identity only. ready deliberately stays zero: callers cannot use
   this looser observation as an admission/dispatch authority binding. */
static int combat_target_one(Cpu *c,uint32_t handle,
    XcxNativeEnemyCombatBinding *out,const char **why) {
    if(why)*why="target identity unavailable";
    if(!out)return 0;
    memset(out,0,sizeof *out);
    if(!enemy.enabled||!enemy.initialized||!enemy.pinned||handle!=enemy.handle||
       !owner(c)||!object_owned()||!actor_owned(1))return 0;
    int32_t hp[2],again[2];
    if(!rd(enemy.battle+0x250,hp,sizeof hp)||!rd(enemy.battle+0x250,again,sizeof again)||
       memcmp(hp,again,sizeof hp)||hp[0]<=0||hp[0]>hp[1]||
       !owner(c)||!object_owned()||!actor_owned(1))return 0;
    *out=(XcxNativeEnemyCombatBinding){.controller=enemy.controller,.session=enemy.session,
        .id=enemy.id,.object=enemy.object,.control=enemy.control,.actor=enemy.actor,
        .battle=enemy.battle,.handle=enemy.handle,.hp=hp[0],.max_hp=hp[1]};
    if(why)*why=!enemy.ready?"enemy not ready":!enemy.publishing?"enemy not publishing":
        enemy.closing?"enemy closing":enemy.retiring?"enemy retiring":enemy.retired?"enemy retired":
        enemy.fault?"enemy quarantined":!world(c)?"enemy world changed":
        !fresh(plat_now_ms(),enemy.master_ms)?"enemy master observation stale":
        !fresh(plat_now_ms(),enemy.actor_ms)?"enemy actor observation stale":
        !actor_owned(0)?"enemy cleanup requested":"enemy binding current";
    return 1;
}
static int publication_target_one(Cpu *c,uint64_t id,
    XcxNativeEnemyCombatBinding *out,const char **why) {
    if(why)*why="publication source is not retained enemy";
    if(!out)return 0;
    memset(out,0,sizeof *out);
    return id && id==enemy.id && combat_target_one(c,enemy.handle,out,why);
}

typedef struct RetirementSample {
    uint64_t manager,record,record_control;
    uint32_t actor_present,actor_flags,actor_cleanup,token;
    int32_t hp,max_hp,object_hp;
    uint16_t appearance;
    uint8_t key10,ready,record_flags,record_known;
    uint64_t model;
    uint32_t fade[4],battle_countdown[2];
    uint64_t movement,action,action_count,actions[16],kind;
    uint32_t action_known,action_1b,action_e8,event_known,event_index,event_count;
    uint8_t action_active,kind13b0,event_ends[2],event[32],rules[48];
} RetirementSample;
/* A retained type4 owner survives actor retirement. Never read the old actor
   storage after its exact generation stops resolving, even for diagnostics. */
static int retirement_identity(Cpu *c) {
    uint64_t strong;
    return enemy.enabled&&enemy.initialized&&enemy.pinned&&owner(c)&&enemy.id&&
        (enemy.id>>48)==1&&pointer(enemy.control)&&enemy.object==enemy.control+0x20&&
        field(enemy.control,0)==MAIN(0x1c56410)&&rd(enemy.control+8,&strong,8)&&strong<=0x100000&&
        field(enemy.object,0)==MAIN(0x1c557f8)&&field(enemy.object,8)==enemy.object&&
        field(enemy.object,0x10)==enemy.control&&field(enemy.object,0x20)==enemy.id&&
        field(enemy.object,0x28)==1&&byte_is(enemy.object,0x30,1);
}
static int retirement_sample(Cpu *c,unsigned site,RetirementSample *s) {
    memset(s,0,sizeof *s);
    if(!retirement_identity(c)||
       !rd(enemy.object+0x18,&s->manager,8)||!rd(enemy.object+0x38,&s->record,8)||
       !rd(enemy.object+0x40,&s->record_control,8)||!rd(enemy.object+0x48,&s->ready,1)||
       !rd(enemy.object+0x60,&s->token,4)||!rd(enemy.object+0x64,&s->appearance,2)||
       !rd(enemy.object+0x264,&s->object_hp,4)||!rd(enemy.object+0x388,&s->key10,1))return 0;
    if(s->record||s->record_control) {
        uint64_t strong;
        if(!pointer(s->record_control)||s->record!=s->record_control+0x20||
           field(s->record,0)!=enemy.id||!half_is(s->record,8,4)||
           !rd(s->record_control+8,&strong,8)||strong>0x100000||
           !rd(s->record+0xc,&s->record_flags,1))return 0;
        s->record_known=1;
    }
    if(resolve(enemy.handle)==enemy.actor) {
        if(field(enemy.actor,0)!=MAIN(0x1c33200)||!byte_is(enemy.actor,0xb4,5)||
           word(enemy.actor,0x130)!=enemy.handle||!half_is(enemy.actor,0x28c,xcx_native_enemy_spec_data())||
           field(enemy.actor,0x1c8)!=enemy.object||field(enemy.actor,0x1d0)!=enemy.control||
           !rd(enemy.actor+0xd0,&s->actor_flags,4)||!rd(enemy.actor+0xd4,&s->actor_cleanup,4))return 0;
        s->actor_present=1;
        if(field(enemy.actor,0x200)!=enemy.battle||field(enemy.battle,0)!=MAIN(0x1c31748)||
           word(enemy.battle,8)!=enemy.handle||!rd(enemy.battle+0x250,&s->hp,8))return 0;
    } else if(site!=1)return 0;
    if(site==2) {
        if(!rd(enemy.actor+0x1f0,&s->model,8)||!pointer(s->model)||
           !rd(s->model+0x1ad8,s->fade,sizeof s->fade)||
           !rd(enemy.battle+0x3cf0,s->battle_countdown,sizeof s->battle_countdown)||
           !rd(enemy.actor+0x1f8,&s->movement,8)||!rd(enemy.actor+0x1e0,&s->kind,8))return 0;
        /* Original1f8068 reads this active byte;20bdf0 searches low32 codes
           in inline qwords at+c0. Counts above the16 inline slots are unknown,
           never followed into adjacent state by this diagnostic. */
        s->action_known=1;
        if(s->movement) {
            if(!pointer(s->movement)||!rd(s->movement+0x20,&s->action,8))return 0;
            if(s->action) {
                if(!pointer(s->action)||!rd(s->action+0x20,&s->action_active,1)||
                   !rd(s->action+0x140,&s->action_count,8))return 0;
                if(s->action_count>16)s->action_known=0;
                else if(s->action_count && !rd(s->action+0xc0,s->actions,(size_t)s->action_count*8))return 0;
                for(unsigned i=0;s->action_known&&i<s->action_count;i++) {
                    s->action_1b|=(uint32_t)s->actions[i]==0x1b;
                    s->action_e8|=(uint32_t)s->actions[i]==0xe8;
                }
            }
        }
        if(s->kind) {
            if(!pointer(s->kind)||!rd(s->kind+0x10f0,s->rules,sizeof s->rules)||
               !rd(s->kind+0x13b0,&s->kind13b0,1))return 0;
            /* Only this verified derived event-handler return identifies x20
               as a node. Other callers retain raw x19/x20 without following. */
            if(c->x[30]==MAIN(0x1a43b8)&&c->x[19]==s->kind&&
               c->x[20]>=s->kind+0x58&&c->x[20]<=s->kind+0x1038&&
               !((c->x[20]-s->kind-0x38)%32)) {
                s->event_index=(uint32_t)((c->x[20]-s->kind-0x38)/32);
                if(!rd(s->kind+0x10e0,&s->event_count,4)||
                   !rd(s->kind+0x51,s->event_ends,2)||!rd(c->x[20],s->event,sizeof s->event))return 0;
                s->event_known=s->event_count<=128&&s->event[0x18]==s->event_index;
            }
        }
    }
    return 1;
}
static int native_return(uint64_t pc) {
    return !(pc&3)&&((pc>=MOD_MAIN_BASE&&pc<MOD_MAIN_BASE+MOD_MAIN_SIZE)||
        (pc>=MOD_SDK_BASE&&pc<MOD_SDK_BASE+MOD_SDK_SIZE));
}
static int retirement_observe(Cpu *c,unsigned site) {
    if(!enemy.enabled||!enemy.initialized||!enemy.pinned||!c||
       c->x[0]!=(site==1?enemy.object:enemy.actor))return 0;
    const char *mode=cfg_get("XCX_NATIVE_COMBAT"),*session=cfg_get("XCX_NATIVE_SESSION");
    if(!mode||strcmp(mode,"living")||!session||strcmp(session,"host")||
       atomic_flag_test_and_set_explicit(&retirement_trace_busy,memory_order_acquire))return 0;
    RetirementSample first,again;uint64_t chain[4]={0};unsigned depth=0;
    if(retirement_trace_count[site]>=4||!native_return(c->x[30])||
       !retirement_sample(c,site,&first))goto done;
    uint64_t fp=c->x[29];
    if(pointer(c->sp)&&!(c->sp&15))for(;depth<4;depth++) {
        uint64_t frame[2],after[2];
        if((fp&15)||fp<c->sp||fp-c->sp>0x4000||!rd(fp,frame,sizeof frame)||
           !rd(fp,after,sizeof after)||memcmp(frame,after,sizeof frame)||!native_return(frame[1]))break;
        chain[depth]=frame[1];
        if(frame[0]<=fp){depth++;break;}
        fp=frame[0];
    }
    if(!retirement_sample(c,site,&again)||memcmp(&first,&again,sizeof first))goto done;
    retirement_trace_count[site]++;
    if(site==2) {
        static const char hex[]="0123456789abcdef";
        char actions[16*17+1];unsigned at=0;
        for(unsigned i=0;first.action_known&&i<first.action_count;i++) {
            if(i)actions[at++]=',';
            for(unsigned n=0;n<16;n++)actions[at++]=hex[(first.actions[i]>>(60-4*n))&15];
        }
        actions[at]=0;
        uint64_t predicates[2],handlers[2],event_argument;uint32_t arguments[2],event_code,event_completion;uint16_t event_movement;
        for(unsigned i=0;i<2;i++) {
            memcpy(&arguments[i],first.rules+24*i+4,4);memcpy(&predicates[i],first.rules+24*i+8,8);
            memcpy(&handlers[i],first.rules+24*i+16,8);
        }
        memcpy(&event_code,first.event,4);memcpy(&event_argument,first.event+8,8);
        memcpy(&event_completion,first.event+0x10,4);memcpy(&event_movement,first.event+4,2);
        /* Keep all floating inputs as raw IEEE bits: even signaling NaNs or
           denormals must not change host FP status in this read-only hook. */
        rt_log("native enemy fade: ms %llu trace %u id %llx handle %08x actor %llx object %llx control %llx caller %llx depth %u frames %llx,%llx,%llx,%llx direction %08x duration-bits %08x x19 %llx x20 %llx d0 %08x d4 %08x d6 %02x hp %d/%d object-hp %d model %llx model-direction %08x rate-bits %08x progress-bits %08x alpha-bits %08x battle3cf0-bits %08x battle3cf4-bits %08x movement %llx action %llx active %u action-count %llu membership-known %u has1b %u hase8 %u entries %s kind %llx kind13b0 %u rule0 %u/%08x/%llx/%llx rule1 %u/%08x/%llx/%llx event-known %u event-index %u event-count %u event-ends %u/%u event-code %08x event-arg %llx event-movement %04x event-completion %08x event-links %u/%u closing %u retiring %u fault %u; before native1efec0, observation only",
            (unsigned long long)plat_now_ms(),retirement_trace_count[site],(unsigned long long)enemy.id,enemy.handle,
            (unsigned long long)enemy.actor,(unsigned long long)enemy.object,(unsigned long long)enemy.control,
            (unsigned long long)c->x[30],depth,(unsigned long long)chain[0],(unsigned long long)chain[1],
            (unsigned long long)chain[2],(unsigned long long)chain[3],(unsigned)c->x[1],(unsigned)c->v[0],
            (unsigned long long)c->x[19],(unsigned long long)c->x[20],first.actor_flags,first.actor_cleanup,
            (first.actor_cleanup>>16)&255,first.hp,first.max_hp,first.object_hp,(unsigned long long)first.model,
            first.fade[0],first.fade[1],first.fade[2],first.fade[3],first.battle_countdown[0],first.battle_countdown[1],
            (unsigned long long)first.movement,(unsigned long long)first.action,first.action_active,
            (unsigned long long)first.action_count,first.action_known,first.action_1b,first.action_e8,actions,
            (unsigned long long)first.kind,first.kind13b0,first.rules[0],arguments[0],(unsigned long long)predicates[0],(unsigned long long)handlers[0],
            first.rules[24],arguments[1],(unsigned long long)predicates[1],(unsigned long long)handlers[1],
            first.event_known,first.event_index,first.event_count,first.event_ends[0],first.event_ends[1],event_code,
            (unsigned long long)event_argument,event_movement,event_completion,first.event[0x19],first.event[0x1a],
            enemy.closing,enemy.retiring,enemy.fault);
    } else rt_log("native enemy retirement: ms %llu site %s trace %u id %llx handle %08x actor %llx object %llx control %llx caller %llx depth %u frames %llx,%llx,%llx,%llx actor-present %u d0 %08x d4 %08x d6 %02x hp %d/%d object-hp %d token %08x appearance %u key10 %u ready %u manager %llx record %llx record-control %llx record-known %u record-flags %02x closing %u retiring %u fault %u; observation only",
        (unsigned long long)plat_now_ms(),site?"unregister-bae8b0":"request-1ef7e0",retirement_trace_count[site],
        (unsigned long long)enemy.id,enemy.handle,(unsigned long long)enemy.actor,(unsigned long long)enemy.object,
        (unsigned long long)enemy.control,(unsigned long long)c->x[30],depth,
        (unsigned long long)chain[0],(unsigned long long)chain[1],(unsigned long long)chain[2],(unsigned long long)chain[3],
        first.actor_present,first.actor_flags,first.actor_cleanup,(first.actor_cleanup>>16)&255,
        first.hp,first.max_hp,first.object_hp,first.token,first.appearance,first.key10,first.ready,
        (unsigned long long)first.manager,(unsigned long long)first.record,(unsigned long long)first.record_control,
        first.record_known,first.record_flags,enemy.closing,enemy.retiring,enemy.fault);
done:atomic_flag_clear_explicit(&retirement_trace_busy,memory_order_release);return 0;
}
/* The slot whose object (site 1) or actor (sites 0, 2) is x0. */
static int observe_slot(Cpu *c,unsigned site) {
    if(!c)return -1;
    for(unsigned s=0;s<xcx_native_enemy_slots();s++)
        if(enemies[s].initialized && enemies[s].pinned && c->x[0]==(site==1?enemies[s].object:enemies[s].actor))return (int)s;
    return -1;
}
static int retirement_observe_slot(Cpu *c,unsigned site) {
    int s=observe_slot(c,site);if(s<0)return 0;
    unsigned previous=xcx_native_enemy_slot_select((unsigned)s);
    int r=retirement_observe(c,site);
    xcx_native_enemy_slot_select(previous);return r;
}
int xcx_native_enemies_retire_observe(Cpu *c) { return retirement_observe_slot(c,0); }
int xcx_native_enemies_unregister_observe(Cpu *c) { return retirement_observe_slot(c,1); }
int xcx_native_enemies_fade_observe(Cpu *c) { return retirement_observe_slot(c,2); }
typedef struct ReleaseSample {
    uint64_t config_root,config;
    uint32_t state,return_state,previous_result,elapsed,mode,override,scales[4];
    uint32_t actor_xyz[3],master_xyz[3],owner_center[3],battle_center[3],limits[4];
    uint32_t master_handle,master_flags;
    int32_t hp,max_hp;
    uint16_t master_type_flags;
    uint8_t explicit_release,center_selector,mode_ready,party_ready,party[0x54];
} ReleaseSample;
static int release_sample(Cpu *c,uint64_t ai,ReleaseSample *s) {
    memset(s,0,sizeof *s);
    /* This is the original owner object, not an assumed actor component.
       4b8fc installs1c25288;4df98 installs its generation-bearing handle. */
    if(!owner(c)||!object_owned()||!actor_owned(0)||!pointer(ai)||
       field(ai,0)!=MAIN(0x1c25288)||word(ai,8)!=enemy.handle||
       !rd(ai+0x2c,&s->state,4)||s->state!=2||
       !rd(ai+0x21c,&s->return_state,4)||!rd(ai+0x220,&s->previous_result,4)||
       !rd(ai+0x224,&s->elapsed,4)||!rd(ai+0x22d,&s->explicit_release,1)||
       !rd(ai+0x130,s->owner_center,12)||!rd(enemy.actor+0x50,s->actor_xyz,12)||
       !rd(enemy.battle+0x3d30,s->battle_center,12)||!rd(enemy.battle+0x3d55,&s->center_selector,1)||
       !rd(enemy.battle+0x3d9c,s->limits,16)||!rd(enemy.battle+0x250,&s->hp,8))return 0;
    /* In the supported foot-player scope,17573c selects slot0 and175c08
       chooses its+c handle. Capture these selectors rather than assuming it. */
    if(!rd(MAIN(0x1df5950),&s->party_ready,1)||!(s->party_ready&1)||
       !rd(MAIN(0x1df58d0),s->party,sizeof s->party)||!s->party[0x15]||!s->party[0x16])return 0;
    memcpy(&s->master_handle,s->party+0xc,4);
    if(s->master_handle!=enemy.master_handle||resolve(s->master_handle)!=enemy.master||
       !byte_is(enemy.master,0xb4,2)||word(enemy.master,0x130)!=s->master_handle||
       !rd(enemy.master+0xd0,&s->master_flags,4)||(s->master_flags&((1u<<6)|(1u<<16)))||
       !rd(enemy.master+0xb6,&s->master_type_flags,2)||!rd(enemy.master+0x50,s->master_xyz,12)||
       !rd(MAIN(0x1dc1620),&s->mode_ready,1)||!(s->mode_ready&1)||!rd(MAIN(0x1dc1618),&s->mode,4)||
       !rd(MAIN(0x1d55678),&s->config_root,8)||s->config_root!=MAIN(0x1e0cc38)||
       !rd(s->config_root,&s->config,8)||!pointer(s->config)||
       !rd(s->config+0x2e8,&s->override,4)||!rd(s->config+0x350,s->scales,16))return 0;
    return 1;
}
static int release_observe_one(Cpu *c) {
    if(!enemy.enabled||!enemy.initialized||!enemy.pinned||enemy.closing||enemy.retiring||enemy.fault||
       !c||c->x[30]!=MAIN(0x4bd1c)||(c->x[0]!=1&&c->x[0]!=3))return 0;
    const char *combat=cfg_get("XCX_NATIVE_COMBAT"),*session=cfg_get("XCX_NATIVE_SESSION");
    if(!combat||strcmp(combat,"living")||!session||strcmp(session,"host")||
       atomic_flag_test_and_set_explicit(&retirement_trace_busy,memory_order_acquire))return 0;
    ReleaseSample a,b;
    if(release_trace_count>=4||!release_sample(c,c->x[19],&a)||
       !release_sample(c,c->x[19],&b)||memcmp(&a,&b,sizeof a))goto done;
    release_trace_count++;
    /* Raw IEEE inputs only: do not recompute the predicate or change host FP. */
    rt_log("native enemy release predicate: ms %llu trace %u id %llx handle %08x actor %llx owner %llx result %u state %u return-state %u previous-result %u elapsed-bits %08x explicit %u hp %d/%d mode %u mode-ready %02x config-root %llx config %llx override %u center-selector %u actor-xyz-bits %08x,%08x,%08x owner-center-bits %08x,%08x,%08x battle-center-bits %08x,%08x,%08x limit-bits %08x,%08x,%08x,%08x master %llx master-handle %08x master-flags %08x master-type-flags %04x master-xyz-bits %08x,%08x,%08x scale-bits %08x,%08x,%08x,%08x; after native4c3a8 before original4bd1c store, observation only",
        (unsigned long long)plat_now_ms(),release_trace_count,(unsigned long long)enemy.id,enemy.handle,
        (unsigned long long)enemy.actor,(unsigned long long)c->x[19],(unsigned)c->x[0],a.state,a.return_state,a.previous_result,
        a.elapsed,a.explicit_release,a.hp,a.max_hp,a.mode,a.mode_ready,(unsigned long long)a.config_root,(unsigned long long)a.config,a.override,a.center_selector,
        a.actor_xyz[0],a.actor_xyz[1],a.actor_xyz[2],a.owner_center[0],a.owner_center[1],a.owner_center[2],
        a.battle_center[0],a.battle_center[1],a.battle_center[2],a.limits[0],a.limits[1],a.limits[2],a.limits[3],
        (unsigned long long)enemy.master,a.master_handle,a.master_flags,a.master_type_flags,
        a.master_xyz[0],a.master_xyz[1],a.master_xyz[2],a.scales[0],a.scales[1],a.scales[2],a.scales[3]);
done:atomic_flag_clear_explicit(&retirement_trace_busy,memory_order_release);return 0;
}
typedef struct EngagementSample {
    XcxNativePlayerCombatBinding players;
    unsigned char manager[0xcd4],list[0xb8],party[0x54],master_ai_bytes[0x2c0];
    uint64_t frame[2],player_battles[2],player_components[2],character_party,master_ai,combat;
    uint32_t state,local_count,remote_count,owner_handles[83],enemy_count,enemy_flags;
    int32_t hp[6];
    uint8_t local_changed,remote_changed,local_present,enemy_changed,reciprocal_present;
    uint64_t reciprocal_count; /* V171: rows in the master's reciprocal list */
    uint64_t list_count;       /* V237: rows in the enemy's list at the sample */
    uint8_t local_skell_present; /* V238: the local player's Skell has a row */
    uint32_t skells[2];        /* V237: the local and the remote player's Skell (party +4), 0 when none */
} EngagementSample;
/* V237. A party member's Skell, as the original party table records it
   (entry +4), when it is a live Skell actor (type 4). 0 otherwise: a member
   without a Skell (the original test save), or a handle that does not resolve
   to a Skell, is never treated as that member. */
static uint32_t engagement_skell(const unsigned char *party,unsigned slot) {
    uint32_t h;memcpy(&h,party+0x10+0x14*slot,4);
    uint64_t actor=h?resolve(h):0;uint8_t type=0;
    return actor&&rd(actor+0xb4,&type,1)&&type==4?h:0;
}
static uint32_t engagement_u32(const unsigned char *p) { uint32_t v;memcpy(&v,p,4);return v; }
/* V288: the party slot index the other game's player holds here (1 in every
   build up to V287), and whether a handle is another member of this game's
   party: a companion's character or Skell in one of the remaining slots. The
   original propagation 0x524dc adds such followers (party record mode bit 1)
   to an enemy's list by itself while a session is ready. */
#define RS xcx_native_player_flow_slot()
static int engagement_follower(const unsigned char *party,uint32_t h) {
    for(unsigned i=1;i<4;i++) if(i!=RS && h &&
        (engagement_u32(party+0xc+0x14*i)==h || engagement_u32(party+0x10+0x14*i)==h))return 1;
    return 0;
}
static uint64_t engagement_u64(const unsigned char *p) { uint64_t v;memcpy(&v,p,8);return v; }
/* The two original fixed pools have byte indices, one sentinel and a complete
   active/free partition. Only the owner pool carries pointers in its payload. */
static int engagement_pool(const unsigned char *nodes,unsigned stride,unsigned meta,
    unsigned capacity,const unsigned char *free_indices,unsigned active,unsigned available,
    unsigned wanted,uint64_t owned_pointer) {
    if(active>capacity||available>capacity||active+available!=capacity||nodes[meta])return 0;
    unsigned char seen[83]={0};unsigned at=nodes[meta+1],tail=nodes[meta+2],previous=0,count=0,matches=0;
    while(at) {
        if(at>capacity||seen[at]||++count>active)return 0;
        seen[at]=1;const unsigned char *node=nodes+stride*at;
        if(node[meta]!=at||node[meta+2]!=previous)return 0;
        if(owned_pointer) {
            uint64_t value=engagement_u64(node);
            if(!pointer(value))return 0;
            matches+=value==owned_pointer;
        } else matches+=at==wanted;
        previous=at;at=node[meta+1];
    }
    if(count!=active||previous!=tail||matches!=1)return 0;
    for(unsigned i=1;i<=available;i++) {
        unsigned index=free_indices[i];
        if(!index||index>capacity||seen[index])return 0;
        seen[index]=1;
    }
    for(unsigned i=1;i<=capacity;i++)if(!seen[i])return 0;
    return 1;
}
typedef struct {
    const char *fields;
    uint64_t values[6];
    unsigned count;
} EngagementDiagnostic;
static void engagement_details(EngagementDiagnostic *d,const char *fields) {
    memset(d,0,sizeof *d);d->fields=fields;
}
static uint64_t engagement_observed(EngagementDiagnostic *d,uint64_t value) {
    if(d->count<6)d->values[d->count++]=value;
    return value;
}
static int engagement_sample(Cpu *c,EngagementSample *s,const char **why,EngagementDiagnostic *detail) {
    memset(s,0,sizeof *s);uint64_t ai=c->x[19],request=c->x[21],q=MAIN(0x1dfb610);uint8_t ready;
    engagement_details(detail,"none");
    *why="owner/player/enemy binding";
    if(!world(c)||!object_owned()||!actor_owned(0)||!enemy.ready||
       !xcx_native_player_flow_combat_binding(c,&s->players)||s->players.role!=1||
       s->players.controller!=enemy.controller||s->players.session!=enemy.session||
       s->players.local_actor!=enemy.master||s->players.local_handle!=enemy.master_handle||
       ((s->players.local_handle|s->players.remote_handle)&0x80000000u)||
       !((s->players.local_handle^s->players.remote_handle)&0x7ffffu)||
       resolve(s->players.remote_handle)!=s->players.remote_actor)return 0;
    *why="native AI identity";
    engagement_details(detail,"ai/vtable/handle");engagement_observed(detail,ai);
    if(!pointer(ai)||engagement_observed(detail,field(ai,0))!=MAIN(0x1c25288)||
       engagement_observed(detail,word(ai,8))!=enemy.handle)return 0;
    *why="native AI state";
    engagement_details(detail,"read/state");
    if(!engagement_observed(detail,rd(ai+0x2c,&s->state,4))||
       (engagement_observed(detail,s->state)!=1&&s->state!=2))return 0;
    *why="native relationship caller frame";
    engagement_details(detail,"sp/fp/read/saved-fp/lr");
    engagement_observed(detail,c->sp);engagement_observed(detail,c->x[29]);
    if(!pointer(c->sp)||(c->sp&15)||c->x[29]!=c->sp+0x30||
       !engagement_observed(detail,rd(c->x[29],s->frame,sizeof s->frame)))return 0;
    engagement_observed(detail,s->frame[0]);
    if(engagement_observed(detail,s->frame[1])!=MAIN(0x4b2bc))return 0;
    *why="native AI manager pointers";
    engagement_details(detail,"manager/ready-address");
    if(engagement_observed(detail,field(MAIN(0x1d55620),0))!=q||
       engagement_observed(detail,field(MAIN(0x1d55618),0))!=MAIN(0x1dfc430))return 0;
    *why="native AI manager readiness";
    engagement_details(detail,"read/ready");
    if(!engagement_observed(detail,rd(MAIN(0x1dfc430),&ready,1))||
       !(engagement_observed(detail,ready)&1))return 0;
    *why="native AI manager header";
    engagement_details(detail,"read/vtable0/vtable8/vtable10");
    if(!engagement_observed(detail,rd(q,s->manager,sizeof s->manager))||
       engagement_observed(detail,engagement_u64(s->manager))!=MAIN(0x1c251b8)||
       engagement_observed(detail,engagement_u64(s->manager+8))!=MAIN(0x1c25210)||
       engagement_observed(detail,engagement_u64(s->manager+16))!=MAIN(0x1c25258))return 0;
    *why="native relationship request address";
    engagement_details(detail,"request/queue-base");
    engagement_observed(detail,request);engagement_observed(detail,q+0x670);
    if(request<q+0x688||request>q+0x670+64*24||(request-q-0x670)%24)return 0;
    *why="native AI owner pool";
    engagement_details(detail,"active/free/head/tail/ai");
    engagement_observed(detail,engagement_u32(s->manager+0x5a0));
    engagement_observed(detail,engagement_u32(s->manager+0x59c));
    engagement_observed(detail,s->manager[0x21]);engagement_observed(detail,s->manager[0x22]);
    engagement_observed(detail,ai);
    if(!engagement_pool(s->manager+0x18,16,8,82,s->manager+0x548,
        engagement_u32(s->manager+0x5a0),engagement_u32(s->manager+0x59c),0,ai))return 0;
    *why="native relationship request pool";
    engagement_details(detail,"active/free/head/tail/request-index");
    engagement_observed(detail,engagement_u32(s->manager+0xcd0));
    engagement_observed(detail,engagement_u32(s->manager+0xccc));
    engagement_observed(detail,s->manager[0x685]);engagement_observed(detail,s->manager[0x686]);
    engagement_observed(detail,(request-q-0x670)/24);
    if(!engagement_pool(s->manager+0x670,24,20,64,s->manager+0xc88,
        engagement_u32(s->manager+0xcd0),engagement_u32(s->manager+0xccc),(unsigned)((request-q-0x670)/24),0))return 0;
    /* Foot humans have a native AI owner too. Retain only the unique exact
       master owner: 52050 resolves positive handles by their lower19 bits. */
    for(unsigned index=s->manager[0x21];index;index=s->manager[0x18+16*index+9]) {
        uint64_t other=engagement_u64(s->manager+0x18+16*index);
        *why="native AI owner handle read";
        engagement_details(detail,"index/owner/read/handle/master-handle");
        engagement_observed(detail,index);engagement_observed(detail,other);
        if(!engagement_observed(detail,rd(other+8,&s->owner_handles[index],4)))return 0;
        uint32_t h=s->owner_handles[index];
        engagement_observed(detail,h);engagement_observed(detail,s->players.local_handle);
        *why="native master AI identity";
        if(!(h&0x80000000u)&&!((h^s->players.local_handle)&0x7ffffu)) {
            if(h!=s->players.local_handle||s->master_ai||other==ai)return 0;
            s->master_ai=other;
        }
    }
    const unsigned char *r=s->manager+(size_t)(request-q);
    /* V237 (V236 readout). The original lists a party member's Skell on the
       enemy together with the character (`rows 2: 00308004/2 8b100163/2`,
       also with the guest on foot), and names the Skell as the request's
       source when the hit comes from it. The step used to require a list of
       exactly the two humans and the guest's character as the source, which
       holds only on a save without Skells; held, the host is no combat
       participant and the original releases the enemy (0x4c3a8). Who belongs
       to whom is taken from the original party table: slot 0 is the local
       player, slot 1 the remote player, each entry's +4 its Skell. Every row
       must be one of those four, kind 2, at most once; anything else is
       still refused. */
    *why="two human party";
    engagement_details(detail,"local/remote/slot2/slot3");
    if(!rd(MAIN(0x1df58d0),s->party,sizeof s->party))return 0;
    engagement_observed(detail,engagement_u32(s->party+0xc));engagement_observed(detail,engagement_u32(s->party+0x20));
    engagement_observed(detail,engagement_u32(s->party+0x34));engagement_observed(detail,engagement_u32(s->party+0x48));
    /* V288: the two humans are identified by the party table (slot 0 and the
       slot the other player holds). The other slots are no longer required
       to be empty: they may hold this game's companions. */
    if(engagement_u32(s->party+0xc)!=s->players.local_handle||
       engagement_u32(s->party+0xc+0x14*RS)!=s->players.remote_handle)return 0;
    s->skells[0]=engagement_skell(s->party,0);s->skells[1]=engagement_skell(s->party,RS);
    if(s->skells[0]&&(s->skells[0]==s->skells[1]||s->skells[0]==s->players.local_handle||s->skells[0]==s->players.remote_handle))return 0;
    if(s->skells[1]&&(s->skells[1]==s->players.local_handle||s->skells[1]==s->players.remote_handle))return 0;
    *why="native relationship request bytes";
    engagement_details(detail,"source/target/kind/reason/argument");
    for(unsigned i=0;i<5;i++)engagement_observed(detail,engagement_u32(r+4*i));
    uint32_t source=engagement_u32(r);
    /* V330 (run native-auto-v329-20261125-090806: a follower's Skell made the
       first hit, source 89100123; this step was held on the request's
       source, the battle probe showed participation 0 and the original
       released the enemy 3 s later, 0x4c3a8). The original's party
       propagation 0x524dc leaves the local human out while a session is
       ready (mask 1) and adds the followers; a mission has no followers,
       so there the local human is never the one left behind by its own
       party. A request whose source is one of this game's followers or a
       follower's Skell (party table, engagement_follower) is taken like
       the other player's: the host's human and Skell are added with the
       same original calls. */
    /* V344 (run native-auto-v343-20261125-114800, original sender: the host's
       own Skell made the first hit, request source 859800b4; held on the
       source, and the original released the enemy). With followers in the
       party the host's own first hit no longer leaves the host's human in
       the enemy's list either; the request of the host's own character or
       Skell is taken like the others. */
    int own_source=source==s->players.local_handle||(s->skells[0]&&source==s->skells[0]);
    if((source!=s->players.remote_handle&&!(s->skells[1]&&source==s->skells[1])&&!engagement_follower(s->party,source)&&!own_source)||engagement_u32(r+4)!=enemy.handle||
       engagement_u32(r+8)!=1||engagement_u32(r+12)!=5||engagement_u32(r+16))return 0;
    *why="enemy relationship list";
    engagement_details(detail,"count/row0/kind0/row1/kind1");
    if(!rd(ai+0x158,s->list,sizeof s->list)||engagement_u64(s->list)!=MAIN(0x1c25320)||
       engagement_u32(s->list+8)!=enemy.handle)return 0;
    uint64_t count=engagement_u64(s->list+0xb0);unsigned seen[4]={0,0,0,0},followers=0;
    engagement_observed(detail,count);
    engagement_observed(detail,engagement_u32(s->list+0x10));engagement_observed(detail,engagement_u32(s->list+0x14));
    engagement_observed(detail,engagement_u32(s->list+0x18));engagement_observed(detail,engagement_u32(s->list+0x1c));
    /* V288: the list holds at most 20 rows (the original 0x52050); rows of
       this game's companions and their Skells stand beside the humans'. */
    if(!count||count>20)return 0;
    for(unsigned i=0;i<count;i++) {
        uint32_t h=engagement_u32(s->list+0x10+8*i),kind=engagement_u32(s->list+0x14+8*i);
        if(kind!=2||!h)return 0;
        if(engagement_follower(s->party,h)){followers++;continue;}
        unsigned who=h==s->players.local_handle?0:h==s->players.remote_handle?1:
            (s->skells[0]&&h==s->skells[0])?2:(s->skells[1]&&h==s->skells[1])?3:4;
        if(who==4||seen[who]++)return 0;
    }
    /* The remote participant is present as its character, its Skell or both. */
    if(!seen[1]&&!seen[3]&&!followers&&!seen[0]&&!seen[2])return 0;   /* V330: or one of this game's followers; V344: or the host itself */
    s->list_count=count;
    s->local_present=(uint8_t)seen[0]; unsigned local=seen[0];
    s->local_skell_present=(uint8_t)seen[2];
    *why="native master AI snapshot";
    if(s->master_ai) {
        /* Original reason20 adds enemy/kind8 to this owner. Permit only an
           empty list or that exact single relationship, with both native
           exclusion bytes clear. Other AI policy and list entries stay out. */
        const unsigned char *m=s->master_ai_bytes;uint8_t blocked;
        if(!rd(s->master_ai,s->master_ai_bytes,sizeof s->master_ai_bytes)||
           engagement_u64(m)!=MAIN(0x1c25288)||engagement_u32(m+8)!=s->players.local_handle||
           engagement_u64(m+0x158)!=MAIN(0x1c25320)||engagement_u32(m+0x160)!=s->players.local_handle)return 0;
        *why="native reciprocal exclusion gates";
        engagement_details(detail,"master-ai-blocked");engagement_observed(detail,m[0x2b6]);
        if(m[0x2b6]||field(MAIN(0x1d55678),0)!=MAIN(0x1e0cc38)||
           !rd(MAIN(0x1e0cc38),&s->combat,8)||!pointer(s->combat)||
           field(s->combat,0)!=MAIN(0x1c257b8)||!rd(s->combat+0x334,&blocked,1)||blocked)return 0;
        uint64_t reciprocal=engagement_u64(m+0x208);
        *why="native master reciprocal list";
        engagement_details(detail,"count/handle/kind/local-present");
        engagement_observed(detail,reciprocal);engagement_observed(detail,engagement_u32(m+0x168));
        engagement_observed(detail,engagement_u32(m+0x16c));engagement_observed(detail,local);
        /* V171 (V170 manual, relaxed): the master's list may already hold
           other rows - the enemy the host just killed, or another enemy it is
           fighting - and a guest-first engagement was refused, so the enemy
           kept no target and faded out. Relaxed admits any rows (capacity 20)
           with this enemy at most once; strict keeps the empty-or-exact rule. */
        unsigned present=0;
        if(relaxed_enemy_rebind()){
            if(reciprocal>20)return 0;
            for(unsigned i=0;i<reciprocal;i++)
                if(engagement_u32(m+0x168+8*i)==enemy.handle){
                    if(engagement_u32(m+0x16c+8*i)!=8)return 0;
                    present++;
                }
            if(present>1||(local&&!present))return 0;
        } else {
            if(reciprocal>1||(reciprocal&&(engagement_u32(m+0x168)!=enemy.handle||
               engagement_u32(m+0x16c)!=8))||(local&&!reciprocal))return 0;
            present=(unsigned)reciprocal;
        }
        s->reciprocal_present=(uint8_t)present;s->reciprocal_count=reciprocal;
        /* Native1f0a30 clears actor flag23 on a zero-to-positive count. The
           supported live case starts clear, so no other flag may change. */
        *why="native reciprocal enemy counter";
        engagement_details(detail,"none");
        if(!rd(enemy.actor+0xd0,&s->enemy_flags,4)||(s->enemy_flags&(1u<<23))||
           !rd(enemy.actor+0x2c0,&s->enemy_count,4)||s->enemy_count>82||
           !rd(enemy.actor+0x2c4,&s->enemy_changed,1)||s->enemy_changed>1||
           (reciprocal?!s->enemy_count:s->enemy_count==82))return 0;
    }
    *why="native human party record modes";
    uint8_t local_mode,remote_mode;
    engagement_details(detail,"local-vtable/local-mode/remote-vtable/remote-mode");
    /* Original462c30 installs primary modes5/32 through34c380. Its remote
       appearance discriminator4 is a separate backing-record field. */
    if(!rd(MAIN(0x1f90530),&s->character_party,8)||!pointer(s->character_party)||
       engagement_observed(detail,field(s->character_party+0x28,0))!=MAIN(0x1c49248)||
       !rd(s->character_party+0x3a,&local_mode,1)||engagement_observed(detail,local_mode)!=5||
       engagement_observed(detail,field(s->character_party+0x28+0xb0*RS,0))!=MAIN(0x1c49248)||
       !rd(s->character_party+0x28+0xb0*RS+0x12,&remote_mode,1)||engagement_observed(detail,remote_mode)!=32)return 0;
    *why="living participant counters";
    engagement_details(detail,"none");
    uint64_t actors[2]={s->players.local_actor,s->players.remote_actor};
    for(unsigned i=0;i<2;i++) {
        uint64_t battle=field(actors[i],0x200);
        s->player_battles[i]=battle;
        if(!rd(actors[i]+0x1d8,&s->player_components[i],8)||!pointer(s->player_components[i])||
           !pointer(battle)||field(battle,0)!=MAIN(0x1c32150)||field(battle,0x10)!=actors[i]||
           word(battle,8)!=(i?s->players.remote_handle:s->players.local_handle)||
           !rd(battle+0x250,s->hp+2*i,8)||s->hp[2*i]<=0||s->hp[2*i+1]<s->hp[2*i])return 0;
    }
    if(!rd(enemy.battle+0x250,s->hp+4,8)||s->hp[4]<xcx_native_enemy_hp_floor()||s->hp[5]!=xcx_native_enemy_spec_max_hp()||
       !rd(actors[0]+0x2c0,&s->local_count,4)||s->local_count>82||
       !rd(actors[1]+0x2c0,&s->remote_count,4)||!s->remote_count||s->remote_count>82||
       !rd(actors[0]+0x2c4,&s->local_changed,1)||s->local_changed>1||
       !rd(actors[1]+0x2c4,&s->remote_changed,1)||s->remote_changed>1||
       (local?!s->local_count:s->local_count==82))return 0;
    return 1;
}
static int engagement_reciprocal_result(const EngagementSample *before,const EngagementSample *after) {
    if(before->master_ai!=after->master_ai||before->combat!=after->combat)return 0;
    if(!before->master_ai)return 1;
    if(!after->reciprocal_present||after->enemy_flags!=before->enemy_flags||
       after->enemy_count!=before->enemy_count+!before->reciprocal_present||
       after->enemy_changed!=(before->reciprocal_present?before->enemy_changed:1))return 0;
    if(before->reciprocal_present)
        return !memcmp(before->master_ai_bytes,after->master_ai_bytes,sizeof before->master_ai_bytes);
    /* Only the appended row (at the old count) and the u64 count may change;
       the row is this enemy, kind8 (V171: other rows may precede it). */
    uint64_t n=before->reciprocal_count;
    if(n>=20 || after->reciprocal_count!=n+1)return 0;
    unsigned row=0x168+8*(unsigned)n;
    const unsigned char *a=after->master_ai_bytes;
    if(engagement_u32(a+row)!=enemy.handle || engagement_u32(a+row+4)!=8)return 0;
    return !memcmp(before->master_ai_bytes,a,row)&&
        !memcmp(before->master_ai_bytes+row+8,a+row+8,0x208-(row+8))&&
        !memcmp(before->master_ai_bytes+0x210,a+0x210,0xb0);
}
static void engagement_held(const char *why,const EngagementDiagnostic *detail) {
    for(unsigned i=0;i<engagement_refusal_count;i++)if(engagement_refusals[i]==why)return;
    if(engagement_refusal_count<4) {
        engagement_refusals[engagement_refusal_count++]=why;
        if(detail&&detail->count)
            rt_log("native enemy engagement held: %s; observed %s count %u hex %llx,%llx,%llx,%llx,%llx,%llx; original relationship unchanged",
                why,detail->fields,detail->count,(unsigned long long)detail->values[0],
                (unsigned long long)detail->values[1],(unsigned long long)detail->values[2],
                (unsigned long long)detail->values[3],(unsigned long long)detail->values[4],
                (unsigned long long)detail->values[5]);
        else rt_log("native enemy engagement held: %s; original relationship unchanged",why);
    }
}
/* V236, read-only (V235 manual: an enemy the guest attacks alone is released;
   the step below was held and no log shows by which term). At a hold: the
   request words, the party entries, the enemy list's rows, the two players'
   handles and Skells. Nothing is written and no original routine is called. */
static void engagement_readout(Cpu *c,const char *why) {
    static unsigned reports;
    if(reports>=24||!c||c!=kern_cpu())return;
    uint64_t ai=c->x[19],request=c->x[21];
    unsigned char r[20]={0},party[0x54]={0},list[0xb8]={0};XcxNativePlayerCombatBinding p;
    int have_request=pointer(request)&&rd(request,r,sizeof r),have_party=rd(MAIN(0x1df58d0),party,sizeof party);
    int have_list=pointer(ai)&&rd(ai+0x158,list,sizeof list),have_players=xcx_native_player_flow_combat_binding(c,&p);
    if(!have_players)memset(&p,0,sizeof p);
    /* The host's own attack asks too (source = the local player); that hold is
       the expected one and would use up the reports. */
    if(have_players&&have_request&&engagement_u32(r)==p.local_handle)return;
    uint32_t state=0;if(pointer(ai))(void)rd(ai+0x2c,&state,4);
    uint64_t count=have_list?engagement_u64(list+0xb0):0;
    char rows[400];size_t used=0;rows[0]=0;
    for(unsigned i=0;have_list&&i<count&&i<20&&used<sizeof rows-24;i++)
        used+=(size_t)snprintf(rows+used,sizeof rows-used," %08x/%u",engagement_u32(list+0x10+8*i),engagement_u32(list+0x14+8*i));
    {   /* V237: the values the later terms compare (party record modes, the
           humans' relationship counters, the enemy's HP against its spec). */
        uint64_t cp=field(MAIN(0x1f90530),0);uint8_t lm=0,rm=0;uint32_t lc=0,rc=0;int32_t hp[2]={0,0};
        if(pointer(cp)){(void)rd(cp+0x3a,&lm,1);(void)rd(cp+0xea,&rm,1);}
        if(have_players){(void)rd(p.local_actor+0x2c0,&lc,4);(void)rd(p.remote_actor+0x2c0,&rc,4);}
        if(resolve(enemy.handle)==enemy.actor)(void)rd(enemy.battle+0x250,hp,8);   /* never a stale enemy's memory */
        rt_log("native enemy engagement readout %u (values): party record modes local %u remote %u (expected 5 and 32); relationship counters local %u remote %u; enemy HP %d/%d spec max %d floor %d",
            reports+1,lm,rm,lc,rc,hp[0],hp[1],xcx_native_enemy_spec_max_hp(),xcx_native_enemy_hp_floor());
    }
    reports++;
    rt_log("native enemy engagement readout %u: held by \"%s\"; enemy id %llx handle %08x ai-handle %08x ai-state %u; request %d source %08x target %08x kind %u reason %u argument %u; "
           "players %d local %08x remote %08x; party %d 0:%08x/%08x/%u 1:%08x/%08x/%u 2:%08x/%08x/%u 3:%08x/%08x/%u; enemy list %d vtable-ok %d handle %08x rows %llu:%s; read-only",
        reports,why?why:"?",(unsigned long long)enemy.id,enemy.handle,pointer(ai)?word(ai,8):0,state,
        have_request,engagement_u32(r),engagement_u32(r+4),engagement_u32(r+8),engagement_u32(r+12),engagement_u32(r+16),
        have_players,p.local_handle,p.remote_handle,have_party,
        engagement_u32(party+0xc),engagement_u32(party+0x10),party[0x16],engagement_u32(party+0x20),engagement_u32(party+0x24),party[0x2a],
        engagement_u32(party+0x34),engagement_u32(party+0x38),party[0x3e],engagement_u32(party+0x48),engagement_u32(party+0x4c),party[0x52],
        have_list,have_list&&engagement_u64(list)==MAIN(0x1c25320),have_list?engagement_u32(list+8):0,(unsigned long long)count,rows);
}
static int engagement_one(Cpu *c) {
    if(!enemy.enabled||!enemy.initialized||!enemy.pinned||enemy.closing||enemy.retiring||enemy.fault||
       !c||c->x[30]!=MAIN(0x4cd10))return 0;
    const char *combat=cfg_get("XCX_NATIVE_COMBAT"),*session=cfg_get("XCX_NATIVE_SESSION"),*custom=cfg_get("XCX_COOP_MODE");
    if(!combat||strcmp(combat,"living")||!session||strcmp(session,"host")||
       !custom||strcmp(custom,"off")||atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    EngagementSample before,again,after;EngagementDiagnostic detail;const char *why="coherent engagement sample";
    if(!engagement_sample(c,&before,&why,&detail)||!engagement_sample(c,&again,&why,&detail)) {
        engagement_held(why,&detail);engagement_readout(c,why);goto done;
    }
    if(memcmp(&before,&again,sizeof before)) {engagement_held("engagement state changed during sample",NULL);goto done;}
    /* V238 (V237 manual: the guest attacked from its Skell while the host sat
       in its own; the host's human was added, `participation` stayed 0 and
       the original released the enemy). The original's party propagation
       0x524dc adds, for every party member it handles, the member's
       character AND its Skell: 0x52050(list,&character,kind,0) then
       0x52050(list,&skell,kind,0) (0x52530..0x5256c per slot). Online it
       leaves out the member whose party record reports mask 1, the local
       human, with its Skell. The step makes those same two calls for that
       member: the character as before, and its Skell when the party table
       names one. While the host rides, the Skell is the actor the game counts. */
    int need_human=!before.local_present,need_skell=before.skells[0]&&!before.local_skell_present;
    if(!need_human&&!need_skell)goto done;
    if(!enemy.scratch||!rt_dispatch_lookup(MAIN(0x52050))) {engagement_held("native relationship call capacity",NULL);goto done;}
    /* V329 (run native-auto-v328-20261125-085054: the guest attacked with the
       host's two followers in the party, this step was held with "enemy
       relationship list" and the original released the enemy 3 s later).
       The bound here was 4 rows, the two humans and their Skells; the
       original list has 20 (the count this step accepts when it reads the
       list, above), and the followers' rows are the original's. */
    if(before.list_count+(unsigned)need_human+(unsigned)need_skell>20) {engagement_held("enemy relationship list",NULL);goto done;}
    after=before;
    uint64_t args[8]={c->x[19]+0x158,(uint64_t)(uintptr_t)enemy.scratch,2,0};
    if(!need_human)goto skell_step;
    /* Online native party propagation excludes its local human. Complete the
       same enemy relationship with the original append/dedup/counter routine;
       its ordinary51fd0 cleanup owns the matching decrement. No damage or
       combat singleton state is manufactured here. */
    memcpy(enemy.scratch,&before.players.local_handle,4);
    (void)call(c,MAIN(0x52050),4,args,0);
    if(!engagement_sample(c,&after,&why,&detail)||!after.local_present||
       after.local_count!=before.local_count+1||after.local_changed!=1||
       after.remote_count!=before.remote_count||after.remote_changed!=before.remote_changed||
       !engagement_reciprocal_result(&before,&after)||
       memcmp(&after.players,&before.players,sizeof before.players)||after.state!=before.state||
       memcmp(after.manager,before.manager,sizeof before.manager)||memcmp(after.owner_handles,before.owner_handles,sizeof before.owner_handles)||
       memcmp(after.party,before.party,sizeof before.party)||
       memcmp(after.frame,before.frame,sizeof before.frame)||memcmp(after.hp,before.hp,sizeof before.hp)||
       memcmp(after.player_battles,before.player_battles,sizeof before.player_battles)||
       memcmp(after.player_components,before.player_components,sizeof before.player_components)||
       after.character_party!=before.character_party||
       /* V237: the host's human appended once behind the rows that were
          there; nothing else in the list changed. */
       /* V350 (user's V345 session native-manual-v345-companions-split-20261125-130859578-2264:
          the guest's first hit lowered the enemy's HP, every later hit left
          it unchanged, "invincible" on the guest's screen, and the original
          released the enemy; host log: "refusal overridden: native human
          engagement outcome" after each first hit). This comparison still
          refused a list of four or more rows, the two humans and their
          Skells of V237; with the host's followers the list is longer. The
          bound is the original list's 20 rows, as above. */
       before.list_count>=20||after.list_count!=before.list_count+1||
       memcmp(after.list,before.list,0x10+8*(size_t)before.list_count)||
       engagement_u32(after.list+0x10+8*before.list_count)!=before.players.local_handle||
       engagement_u32(after.list+0x14+8*before.list_count)!=2||
       memcmp(after.list+0x18+8*before.list_count,before.list+0x18+8*before.list_count,0xb0-(0x18+8*(size_t)before.list_count))||
       memcmp(after.skells,before.skells,sizeof before.skells)) {
        /* V350: an outcome our comparison does not recognise, passed on in
           passthrough, no longer skips the Skell's call below; while the
           host rides, its Skell is the actor the original counts (V238). */
        if(!pass("native human engagement outcome")){fail("native human engagement outcome; no retry");goto done;}
    }
skell_step:
    if(need_skell) {
        /* The same original call for the local player's Skell. Verified by
           the list alone: its row appended once behind the rows that are
           there, nothing else in the list, the party or the bindings changed.
           The Skell's own counters are the original's. */
        EngagementSample last;
        memcpy(enemy.scratch,&before.skells[0],4);
        (void)call(c,MAIN(0x52050),4,args,0);
        if(!engagement_sample(c,&last,&why,&detail)||!last.local_skell_present||last.local_present!=after.local_present||
           after.list_count>=20||last.list_count!=after.list_count+1||
           memcmp(last.list,after.list,0x10+8*(size_t)after.list_count)||
           engagement_u32(last.list+0x10+8*after.list_count)!=before.skells[0]||
           engagement_u32(last.list+0x14+8*after.list_count)!=2||
           memcmp(last.list+0x18+8*after.list_count,after.list+0x18+8*after.list_count,0xb0-(0x18+8*(size_t)after.list_count))||
           memcmp(&last.players,&before.players,sizeof before.players)||last.state!=before.state||
           memcmp(last.party,before.party,sizeof before.party)||memcmp(last.skells,before.skells,sizeof before.skells)||
           memcmp(last.frame,before.frame,sizeof before.frame)||last.character_party!=before.character_party||
           memcmp(last.player_battles,before.player_battles,sizeof before.player_battles)||
           memcmp(last.player_components,before.player_components,sizeof before.player_components)||
           last.local_count!=after.local_count||last.remote_count!=after.remote_count) {
            if(!pass("native Skell engagement outcome"))fail("native Skell engagement outcome; no retry");goto done;
        }
    }
    if(engagement_count++<8)rt_log("native enemy engagement: ms %llu id %llx guest %08x host %08x counter %u to %u master-ai %llx reciprocal %u to %u enemy-counter %u to %u; original local relationship added once (human %s, Skell %08x %s)",
        (unsigned long long)plat_now_ms(),(unsigned long long)enemy.id,before.players.remote_handle,before.players.local_handle,
        before.local_count,after.local_count,(unsigned long long)before.master_ai,before.reciprocal_present,
        after.reciprocal_present,before.enemy_count,after.enemy_count,
        need_human?"added":"already there",before.skells[0],!before.skells[0]?"none":need_skell?"added":"already there");
done:atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
}
/* Scripted385310 supplies bank0/ordinal0. Do not apply an unexpected populated
   bank0 configuration to this isolated enemy through384f70. */
static int empty_source_bank(void) {
    uint64_t initialized=field(MAIN(0x1d59830),0),source=field(MAIN(0x1d59838),0),table;
    uint8_t ready;uint32_t bank0,bank1,count;
    if(!rd(initialized,&ready,1) || !(ready&1) || !pointer(source) || !rd(source+0x100,&table,8))return 0;
    if(!table)return 1;
    if(!rd(source+0x10,&bank0,4) || !rd(source+0x88,&bank1,4))return 0;
    if(!bank0)return rd(source+0x80,&count,4) && !count;
    if(!bank1)return rd(source+0xf8,&count,4) && !count;
    return 1;
}
static int spawn_capacity(Cpu *c) {
    uint64_t free_count,head,slot_actor;uint32_t generation,heap_busy;uint16_t index;uint8_t heap_ready;
    uint64_t registry=MAIN(0x1dc1868),ring=registry+0x18010;
    unsigned char stack[0x2400];
    if(c->sp<0x12400 || (c->sp&15) || !rd(c->sp-sizeof stack,stack,sizeof stack))return wait_gate("native creation stack");
    if(!rd(ring+0x2000,&free_count,8) || !free_count || free_count>4096 ||
       !rd(ring+0x2008,&head,8) || head>=4096 || !rd(ring+2*head,&index,2) || index>=4096)
        return wait_gate("native actor bank capacity");
    if(!rd(registry+24*(uint64_t)index+0x10,&slot_actor,8) || slot_actor ||
       !rd(registry+24*(uint64_t)index+0x20,&generation,4) || generation)
        return wait_gate("native actor bank free-slot identity");
    if(!rd(MAIN(0x478ce60),&heap_busy,4) || heap_busy || !rd(MAIN(0x278ce44),&heap_ready,1) || !heap_ready)
        return wait_gate("native heap readiness");
    if(!empty_source_bank())return wait_gate("scripted bank0 configuration");
    if(!rt_dispatch_lookup(MAIN(0x384c60)) || !rt_dispatch_lookup(MAIN(0x384f70)) ||
       !rt_dispatch_lookup(MAIN(0x1d3d0c)) ||
       !rt_dispatch_lookup(MAIN(0x1732d30)) || !rt_dispatch_lookup(MAIN(0x461210)) ||
       !rt_dispatch_lookup(MAIN(0x43b0f0)) || !rt_dispatch_lookup(MAIN(0xbae8b0)) ||
       !rt_dispatch_lookup(SDK(0x5b7970)))return wait_gate("native function dispatch");
    return 1;
}
static void spawn(Cpu *c) {
    float xyz[3];uint32_t level=xcx_native_enemy_spec_level();
    if(!world(c)){(void)wait_gate("spawn world/session owner");return;}
    if(!byte_is(enemy.controller,0x10e8,1)){(void)wait_gate("native host creation gate10e8");return;}
    if(!spawn_capacity(c))return;
    if(!rd(enemy.master+0x50,xyz,12)){(void)wait_gate("master spawn position read");return;}
    for(unsigned i=0;i<3;i++)if(!isfinite(xyz[i]) || fabsf(xyz[i])>200000){(void)wait_gate("master spawn position bounds");return;}
    xyz[0]+=8+8*(float)xcx_native_enemy_slot();
    if(!enemy.scratch)enemy.scratch=mem_kernel_alloc(0x100,16);
    if(!enemy.scratch){fail("spawn scratch allocation");return;}
    memset(enemy.scratch,0,0x100);memcpy(enemy.scratch,&level,4);memcpy(enemy.scratch+0x10,xyz,12);
    enemy.attempted=1;
    uint64_t a[8]={(uint64_t)(uintptr_t)enemy.scratch,0,0,xcx_native_enemy_spec_data(),
        (uint64_t)(uintptr_t)(enemy.scratch+0x10),100,1,0};
    enemy.actor=call(c,MAIN(0x384c60),8,a,1);
    if(!pointer(enemy.actor) || !world(c)){fail("native creation result or execution owner");return;}
    enemy.handle=word(enemy.actor,0x130);enemy.object=field(enemy.actor,0x1c8);
    enemy.control=field(enemy.actor,0x1d0);enemy.component=field(enemy.actor,0x1d8);
    enemy.battle=field(enemy.actor,0x200);enemy.id=field(enemy.object,0x20);
    if(!object_owned() || resolve(enemy.handle)!=enemy.actor || !byte_is(enemy.actor,0xb4,5) ||
       field(enemy.component,0)!=MAIN(0x1c33958) || word(enemy.component,8)!=enemy.handle ||
       field(enemy.component,0x10)!=enemy.actor || field(enemy.battle,0)!=MAIN(0x1c31748)) {
        fail("new type4 identity or component");return;
    }
    if(call1(c,MAIN(0x1732d30),enemy.control)!=enemy.control) {fail("native strong retain");return;}
    enemy.pinned=1;
    uint64_t init[8]={enemy.actor,0,0,xcx_native_enemy_spec_data(),xcx_native_enemy_spec_level()};
    (void)call(c,MAIN(0x384f70),5,init,0);
    if(!world(c) || !object_owned() || !actor_owned(0)){
        /* Milestone 1 diagnostic: the fields the ownership checks compare. */
        uint8_t type=0,cleanup=0,gate=0,enabled=0,object_level=0;uint16_t data=0,object_data=0,battle_level=0;uint32_t flags=0;int32_t hp[2]={0};
        (void)rd(enemy.actor+0xb4,&type,1);(void)rd(enemy.actor+0x28c,&data,2);(void)rd(enemy.actor+0xd0,&flags,4);
        (void)rd(enemy.actor+0xd6,&cleanup,1);(void)rd(enemy.component+0x20,&gate,1);(void)rd(enemy.component+0x60,&enabled,1);
        (void)rd(enemy.battle+0x3e3e,&battle_level,2);(void)rd(enemy.battle+0x250,hp,8);
        (void)rd(enemy.object+0x21a,&object_data,2);(void)rd(enemy.object+0x21e,&object_level,1);
        rt_log("native enemy: initialization outcome world %d object %d actor %d: actor vt %llx type %u data %u flags %08x cleanup %02x "
            "component vt %llx gate %u enabled %u battle vt %llx level %u hp %d/%d object data %u level %u",
            world(c),object_owned(),actor_owned(0),(unsigned long long)(field(enemy.actor,0)-MOD_MAIN_BASE),type,data,flags,cleanup,
            (unsigned long long)(field(enemy.component,0)-MOD_MAIN_BASE),gate,enabled,(unsigned long long)(field(enemy.battle,0)-MOD_MAIN_BASE),
            battle_level,hp[0],hp[1],object_data,object_level);
        fail("native enemy initialization outcome");return;
    }
    /* Scripted9a30c sets the battle return center after385310. The common
       initializer leaves it zero; native4c3a8 uses this center when3d55 is0. */
    memcpy(enemy.scratch+0x10,xyz,sizeof xyz);
    uint64_t center[8]={enemy.battle,(uint64_t)(uintptr_t)(enemy.scratch+0x10)};
    (void)call(c,MAIN(0x1d3d0c),2,center,0);
    float actual_center[3];
    if(!world(c) || !object_owned() || !actor_owned(0) ||
       !rd(enemy.battle+0x3d30,actual_center,sizeof actual_center) ||
       memcmp(actual_center,xyz,sizeof xyz)){fail("native enemy return center outcome");return;}
    WireStatus initial_status;
    if(!wire_values(enemy.initial_values,&initial_status) && !pass("native enemy initial wire snapshot")){fail("native enemy initial wire snapshot");return;}
    xcx_native_enemy_slot_bind_id(enemy.id);
    rt_log("native enemy: CREATED host type4 id %llx actor %llx handle %x component %llx; waiting for ordinary activation; no shared combat",
        (unsigned long long)enemy.id,(unsigned long long)enemy.actor,enemy.handle,(unsigned long long)enemy.component);
}
/* Milestone 1 step 3: natural placement enemies (native_natural_enemies =
   share). The placement spawn f_384aa0 -> f_384c60 is turned away (null
   actor) on the guest, and on the host until the session is up and a natural
   slot is free; then its network argument is set, so the original type-4
   path runs, and the created actor is queued here. A natural slot adopts it
   on the controller tick: identity from the object, strong retain, then the
   ordinary per-slot publication and lifecycle. */
typedef struct NaturalSpawn {uint64_t actor;uint32_t bank,ordinal;} NaturalSpawn;
static NaturalSpawn natural_queue[32];
static unsigned natural_head,natural_count,natural_shared,natural_turned,natural_reports;
static unsigned natural_reserved; /* V181: a slot freed by a swap is kept for the nearer local enemy */
static uint64_t natural_logged,natural_ready_ms;
/* Natural enemies whose adoption was refused (retired natively). */
static uint64_t rejected[XCX_NATIVE_RETIRED_IDS];static unsigned rejected_count,rejected_next;
static void reject_id(uint64_t id){
    if(!id || (id>>48)!=1)return;
    for(unsigned i=0;i<rejected_count;i++)if(rejected[i]==id)return;
    rejected[rejected_next]=id;rejected_next=(rejected_next+1)%XCX_NATIVE_RETIRED_IDS;
    if(rejected_count<XCX_NATIVE_RETIRED_IDS)rejected_count++;
}
unsigned xcx_native_enemies_rejected_ids(uint64_t *ids,unsigned capacity){
    unsigned n=rejected_count<capacity?rejected_count:capacity;
    for(unsigned i=0;i<n;i++)ids[i]=rejected[i];
    return n;
}
static atomic_flag natural_busy=ATOMIC_FLAG_INIT;
static int natural_removal_done(uint64_t id);
/* V167: a slot still waiting for the guest's ACK of its previous occupant's
   removal is not free: a spawn or promotion counted against it would be
   published natively (registered type4) before any slot adopts it (V166
   manual: the host's outbound held 'TX queue node of an unpinned object'). */
static unsigned natural_free(void){
    unsigned n=0;
    for(unsigned s=0;s<xcx_native_enemy_slots();s++){
        unsigned previous=xcx_native_enemy_slot_select(s);
        if(xcx_native_enemy_slot_natural() && enemies[s].enabled && !enemies[s].attempted && !enemies[s].fault &&
           (!enemies[s].awaiting_removal || natural_removal_done(enemies[s].awaiting_removal)))n++;
        xcx_native_enemy_slot_select(previous);
    }
    return n;
}
/* V142 experiment (inactive since the late-join promotion): the pop-in
   guard 37f104 answers 'allowed' only while the host itself retries a
   placement through f_383e40; nothing sets it now, so every native call is
   unchanged. */
static uint64_t natural_retrying;
int xcx_native_enemies_natural_pop_check(Cpu *c){
    if(!c || !natural_retrying || c->x[1]!=natural_retrying)return 0;
    c->x[0]=0;return 1;
}
/* The guest turns its own placements away only while it is in a session (two-peer start complete, not yet
   ended; set every tick by coop_native_session.c rt_coop_native_session_tick). Before, it turned them away
   whenever native_enemies = receive, so a guest waiting for the host, or playing on after a session, had a
   world without enemies. Without a session its placements are the game's own. Entering a session is as it
   was: right after the two-peer start the guest makes the original coordinate travel to the host
   (coop_native_fast_travel.c xcx_native_fast_travel_join), which loads the world again; that load's
   placements are turned away, so the guest's local enemies are gone before the host's copies stand there.
   Leaving one: the world rebuild after the session (coop_native_session.c after_session) places them again.
   Zero in the modules' state before the first session, so the state restore also clears it. */
static _Atomic int guest_joined;
void xcx_native_enemies_guest_joined(int joined){atomic_store_explicit(&guest_joined,joined!=0,memory_order_relaxed);}
int xcx_native_enemies_guest_in_session(void){return atomic_load_explicit(&guest_joined,memory_order_relaxed);}
int xcx_native_enemies_natural_spawn(Cpu *c){
    if(!c || !xcx_native_enemy_natural_enabled() || c->x[30]!=MAIN(0x384bac) || (uint32_t)c->x[6])return 0;
    const char *mode=cfg_get("XCX_NATIVE_ENEMIES");
    if(mode && !strcmp(mode,"receive")){
        if(!atomic_load_explicit(&guest_joined,memory_order_relaxed))return 0;
        int own=xcx_native_guest_enemies_spawn(c);   /* far from the host: the guest's own (coop_native_guest_enemies.c) */
        if(own)return own==2?1:0;
        natural_turned++;return 2;
    }
    if(!mode || strcmp(mode,"spawn"))return 0;
    /* native_guest_enemies = share: while a copy of the guest's own enemy of this kind stands where this placement
       would put one (60 m, the ground plane), the host turns its own away, so the enemy is there once. The guest
       retires its own when the host comes near and it is idle (coop_native_guest_enemies.c); the spawner asks
       again and the host's own takes over. Before, both games placed the same enemy there: a pair run showed the
       host its own and the guest's copy of one placement (ordinal 262) side by side. */
    {float at[3];
     if(xcx_native_guest_enemies_shared() && rd(c->x[4],at,sizeof at) &&
        xcx_native_enemy_receive_guest_copy_near((unsigned)c->x[3],at,60.0f)){
        static unsigned notes;
        if(notes<16){notes++;rt_log("native enemy: placement %u ordinal %u data %u at %.0f %.0f turned away: a copy of the guest's own enemy stands there",
            (unsigned)c->x[1],(unsigned)c->x[2],(unsigned)c->x[3],at[0],at[2]);}
        natural_turned++;return 2;
     }}
    /* The session's controller (slot 0's) must be up, with its creation gate. */
    int up=enemies[0].initialized && !enemies[0].closing && byte_is(enemies[0].controller,0x10e8,1) &&
        xcx_native_player_flow_ready();
    if(atomic_flag_test_and_set_explicit(&natural_busy,memory_order_acquire)){natural_turned++;return 2;}
    int share=up && natural_count<sizeof natural_queue/sizeof *natural_queue && natural_free()>natural_count+natural_reserved;
    atomic_flag_clear_explicit(&natural_busy,memory_order_release);
    /* Late join: a placement the host cannot share yet spawns locally as
       usual and is promoted to a type-4 object once a slot is free. */
    if(!share)return 0;
    natural_shared++;return 1;
}
/* Late join (step 3b): natural enemies the host spawned locally, to be
   given their original multiplayer identity after creation. f_443de8 (the
   network interface's +0x228, as f_384c60's network path calls it) creates
   and registers the type-4 object; the actor keeps it at +0x1c8/+0x1d0 and
   gets the network component f_fd4b4 adds (1fe93c, 1ed56c, activated by
   1feadc). The property manager's add-peer (bb2530) queues a full record of
   every registered host-owned object to a peer that joins later. */
/* V456: the place of this game's player for the nearest-first sharing and its readouts: its Skell's
   while it rides (the character's actor stays at the place of the boarding), else the character's. */
static int player_place(uint64_t master,float xyz[3]) {
    if(xcx_native_skell_own_place(xyz))return 1;
    return master && rd(master+0x50,xyz,12);
}
typedef struct NaturalLocal {uint64_t actor;uint32_t handle,bank,ordinal,data,scale;unsigned state;uint64_t retry_ms;unsigned hidden_tries;} NaturalLocal;
static NaturalLocal locals[96];
/* V455, read-only: handles of living enemies without a network object seen within 150 m of the host player since the last report. */
static uint32_t unshared_near[96];static unsigned unshared_near_count;
static unsigned local_count,promotions;
static uint32_t pending_data,pending_scale;
int xcx_native_enemies_natural_create(Cpu *c){
    /* f_fcc90 entry from f_384c60's local path: (data, scale, ...). */
    if(c && c->x[30]==MAIN(0x384ea8)){pending_data=(uint32_t)c->x[0];pending_scale=(uint32_t)c->x[1];}
    return 0;
}
/* The table of local placements across the end of a session.

   Putting the modules' state back after a session (session_state.c, called by coop_native_session.c
   after_session) also put this table back to what it held before the first session: actors of a world that
   no longer exists. The enemies the world rebuild had just placed, and every placement up to the moment of
   the restore, were forgotten, and the next session could share only what the game placed after it (logs
   20261204-235800-host.log: second session, "natural placements shared 0", every living enemy "NOT in the
   table of placements waiting to be shared"; the earlier 46 and 32 of 58 were the placements that happened
   to come after the restore). The table describes this game's world, not a session, so it is carried over:
   take() copies it before the restore, put() writes back the entries that still wait and whose actor still
   exists, and frees the copy. The copy's pointer lives on the caller's stack, outside the restored state. */
typedef struct LocalsCopy {unsigned count;NaturalLocal rows[sizeof locals/sizeof *locals];} LocalsCopy;
void *xcx_native_enemies_placements_take(void) {
    LocalsCopy *copy=malloc(sizeof *copy);
    if(!copy)return NULL;
    copy->count=local_count;memcpy(copy->rows,locals,sizeof locals);
    return copy;
}
void xcx_native_enemies_placements_put(void *taken) {
    LocalsCopy *copy=taken;
    if(!copy)return;
    unsigned kept=0;
    memset(locals,0,sizeof locals);
    for(unsigned i=0;i<copy->count && i<sizeof locals/sizeof *locals;i++) {
        NaturalLocal n=copy->rows[i];
        if(n.state || !n.handle || resolve(n.handle)!=n.actor || !byte_is(n.actor,0xb4,5) || field(n.actor,0x1c8))continue;
        n.retry_ms=0;n.hidden_tries=0;locals[kept++]=n;
    }
    local_count=kept;
    rt_log("native enemy: %u of %u local placements carried into the next session's table",kept,copy->count);
    free(copy);
}
int xcx_native_enemies_natural_created(Cpu *c){
    if(!c || !xcx_native_enemy_natural_enabled())return 0;
    const char *mode=cfg_get("XCX_NATIVE_ENEMIES");
    uint64_t actor=c->x[24];
    if(mode && !strcmp(mode,"receive") && atomic_load_explicit(&guest_joined,memory_order_relaxed))
        xcx_native_guest_enemies_created(actor);   /* in a session only the guest's own far placements are made */
    /* V181: entries already promoted or gone (state 1/2) are reused, so a
       long session keeps recording local spawns (the list held 96 for ever). */
    unsigned free_local=local_count;
    if(free_local>=sizeof locals/sizeof *locals) {
        /* V455: the table is also written before the connection now, when nothing reads it: an entry
           whose actor is gone (another world was loaded since) is marked gone here so it can be reused. */
        for(unsigned i=0;i<local_count;i++)if(!locals[i].state && resolve(locals[i].handle)!=locals[i].actor)locals[i].state=2;
        for(unsigned i=0;i<local_count;i++)if(locals[i].state){free_local=i;break;}
    }
    if(mode && !strcmp(mode,"spawn") && pointer(actor) && !field(actor,0x1c8) && free_local<sizeof locals/sizeof *locals &&
       byte_is(actor,0xb4,5) && half_is(actor,0x28c,pending_data)){
        locals[free_local]=(NaturalLocal){actor,word(actor,0x130),(uint32_t)c->x[21],(uint32_t)c->x[20],pending_data,pending_scale,0};
        if(free_local==local_count)local_count++;
        /* Milestone 2: after the session is up this is a placement's own
           respawn that found no free shared slot; it is shared (promoted)
           once one frees. */
        static unsigned local_reports;
        if(enemies[0].initialized && natural_ready_ms && local_reports<32){local_reports++;
            rt_log("native enemy: natural placement spawned locally: bank %u ordinal %u data %u handle %x actor %llx (no free shared slot; shared when one frees)",
                (uint32_t)c->x[21],(uint32_t)c->x[20],pending_data,word(actor,0x130),(unsigned long long)actor);}
        return 0;
    }
    if(mode && !strcmp(mode,"spawn") && pointer(actor) && !pointer(field(actor,0x1c8))) {
        /* V351, read-only: a placement's actor without an object that the branch above did not record. */
        static unsigned unrecorded;uint8_t type=0;uint16_t data=0;(void)rd(actor+0xb4,&type,1);(void)rd(actor+0x28c,&data,2);
        if(unrecorded<200){unrecorded++;rt_log("native enemy: natural placement's actor not recorded for later sharing: actor %llx handle %x type %u data %u (expected %u) bank %u ordinal %u, table %u of %u, caller %llx",
            (unsigned long long)actor,word(actor,0x130),(unsigned)type,(unsigned)data,pending_data,(uint32_t)c->x[21],(uint32_t)c->x[20],local_count,(unsigned)(sizeof locals/sizeof *locals),(unsigned long long)(c->x[30]-MOD_MAIN_BASE));}
    }
    if(!mode || strcmp(mode,"spawn") || !pointer(actor) || !pointer(field(actor,0x1c8)))return 0;
    if(atomic_flag_test_and_set_explicit(&natural_busy,memory_order_acquire))return 0;
    if(natural_count<sizeof natural_queue/sizeof *natural_queue){
        natural_queue[(natural_head+natural_count)%32]=(NaturalSpawn){actor,(uint32_t)c->x[21],(uint32_t)c->x[20]};
        natural_count++;
    }
    atomic_flag_clear_explicit(&natural_busy,memory_order_release);
    return 0;
}
static int promote_retry;
static int promote(Cpu *c,NaturalLocal *n){
    promote_retry=0;
    uint64_t actor=n->actor;uint32_t flags;uint8_t cleanup;int32_t hp=0;
    uint64_t battle=field(actor,0x200);
    /* V351, read-only (user's V350 session: the host fought a level 74 named
       enemy the guest never saw; 35 of 64 slots were in use and nothing was
       turned away, and this function gives up without a line on most of its
       conditions): the first condition that stops a promotion is logged. */
    uint16_t level=0;uint32_t map=0;uint8_t type=0;uint16_t data=0;
    (void)rd(actor+0xb4,&type,1);(void)rd(actor+0x28c,&data,2);
    const char *stop=resolve(n->handle)!=actor?"the actor is gone":type!=5?"actor type is not 5":
        (field(actor,0x1c8)||field(actor,0x1d0)||field(actor,0x1d8))?"the actor already holds an object or component":
        !rd(actor+0xd0,&flags,4)?"flags unreadable":(flags&(1u<<6))?"actor flags bit 6":((flags&(1u<<16)) && n->hidden_tries<5)?"actor flags bit 16 (tried again later)":
        !rd(actor+0xd6,&cleanup,1)?"cleanup unreadable":(cleanup&6)?"cleanup bits":
        !pointer(battle)?"no battle part":!rd(battle+0x250,&hp,4)?"HP unreadable":hp<=0?"HP is 0":
        data!=n->data?"data id changed":
        (!rd(battle+0x3e3e,&level,2)||!level||level>99)?"level outside 1..99":
        (!rd(MAIN(0x1f97dbc),&map,4)||map>UINT16_MAX)?"map id":(!n->scale||n->scale>1000)?"scale outside 1..1000":NULL;
    /* V352 (user's V351 session: "Atreides, the Distinguished", a level 74
       worm that dives in and out of the ground, was on the host only; its
       readout: placement bank 7 ordinal 89 data 2848 in the waiting table,
       "natural promotion not made: actor flags bit 6 or 16", flags
       0205200f, and the entry was then marked as tried for good). The
       enemy has bit 16 set while it is under ground. That stop is not
       final: the entry stays waiting and is tried again a second later,
       five times; after that it is promoted with the bit set. The original
       gives an enemy its network object when the placement creates it
       (f_384c60's network path), whatever its flags become later, so the
       bit was never the original's condition. */
    promote_retry=stop && (flags&(1u<<16)) && !(flags&(1u<<6)) && resolve(n->handle)==actor && type==5;
    if(stop) {
        static unsigned stops;
        if(stops<200){stops++;rt_log("native enemy: natural promotion not made: %s; bank %u ordinal %u data %u (actor now %u) scale %u level %u actor %llx handle %x type %u flags %08x cleanup %x hp %d",
            stop,n->bank,n->ordinal,n->data,(unsigned)data,n->scale,(unsigned)level,(unsigned long long)actor,n->handle,(unsigned)type,flags,(unsigned)cleanup,hp);}
        return 0;
    }
    if(!enemy.scratch)enemy.scratch=mem_kernel_alloc(0x100,16);
    if(!enemy.scratch)return 0;
    unsigned char *b=enemy.scratch;memset(b,0,0x100);
    if(!rd(actor+0x50,b+0x10,12))return 0;          /* position; rotation +0x20 stays zero */
    /* f_45d68c(controller) returns the network interface (controller+0x10f0),
       as f_384c60 obtains it from f_46014c's controller. */
    uint64_t interface=call(c,MAIN(0x45d68c),1,(uint64_t[8]){enemy.controller},0);
    if(!pointer(interface) || interface!=enemy.interface)return 0;
    Cpu saved=*c;
    uint64_t sp=(c->sp-0x200)&~UINT64_C(15);
    *(uint64_t *)(uintptr_t)sp=level;*(uint64_t *)(uintptr_t)(sp+8)=n->handle&0x7ffffu;
    c->sp=sp;c->x[8]=(uint64_t)(uintptr_t)(b+0x40);
    (void)rt_call(c,MAIN(0x443de8),8,interface,(uint64_t)map,(uint64_t)n->bank,(uint64_t)n->ordinal,(uint64_t)n->data,
        (uint64_t)(uintptr_t)(b+0x10),(uint64_t)(uintptr_t)(b+0x20),(uint64_t)n->scale);
    *c=saved;rt_fpcr_sync(c);
    uint64_t object,control;memcpy(&object,b+0x40,8);memcpy(&control,b+0x48,8);
    if(!pointer(object) || !pointer(control) || object!=control+0x20 || field(object,0)!=MAIN(0x1c557f8) ||
       word(object,0x60)!=(n->handle&0x7ffffu) || !half_is(object,0x21a,n->data) || !byte_is(object,0x30,1)){
        rt_log("native enemy: natural promotion refused: object %llx control %llx (token %08x data %u owned %u)",
            (unsigned long long)object,(unsigned long long)control,word(object,0x60),(unsigned)(word(object,0x218)>>16),
            (unsigned)(word(object,0x30)&0xff));
        return 0;
    }
    /* The actor keeps a weak reference, as f_384c60 stores it. */
    uint64_t weak;if(!rd(control+0x10,&weak,8))return 0;
    weak++;memcpy((void *)(uintptr_t)(control+0x10),&weak,8);
    memcpy((void *)(uintptr_t)(actor+0x1c8),&object,8);memcpy((void *)(uintptr_t)(actor+0x1d0),&control,8);
    /* The network component f_fd4b4 adds: allocator, 0x70 bytes, 1fe93c. */
    Cpu saved2=*c;c->x[8]=(uint64_t)(uintptr_t)(b+0x60);
    (void)rt_call(c,MAIN(0x352374),1,UINT64_C(0));
    *c=saved2;
    uint64_t component=call(c,MAIN(0x13e17f0),4,(uint64_t[8]){0x70,(uint64_t)(uintptr_t)(b+0x60),0,0},0);
    if(!pointer(component))return 0;
    uint32_t handle=n->handle;memcpy(b+0x70,&handle,4);
    (void)call(c,MAIN(0x1fe93c),2,(uint64_t[8]){component,(uint64_t)(uintptr_t)(b+0x70)},0);
    (void)call(c,MAIN(0x1ed56c),3,(uint64_t[8]){actor,0,component},0);
    (void)call1(c,MAIN(0x1feadc),component);
    promotions++;
    rt_log("native enemy: PROMOTED natural enemy to type4: bank %u ordinal %u data %u level %u scale %u actor %llx handle %x object %llx id %llx component %llx (promotions %u)",
        n->bank,n->ordinal,n->data,level,n->scale,(unsigned long long)actor,n->handle,(unsigned long long)object,
        (unsigned long long)field(object,0x20),(unsigned long long)component,promotions);
    return 1;
}
static uint64_t promoted_actors[64];static unsigned promoted_count;
static int promoted_actor(uint64_t actor){
    for(unsigned i=0;i<promoted_count;i++)if(promoted_actors[i]==actor)return 1;
    return 0;
}
static void promote_next(Cpu *c){
    if(!local_count || natural_count || natural_free()<=natural_count || !world(c) ||
       !byte_is(enemy.controller,0x10e8,1) || !xcx_native_player_flow_ready())return;
    float master[3];if(!player_place(enemy.master,master))return;
    int best=-1;float best_d=0;uint64_t now_ms=plat_now_ms();
    for(unsigned i=0;i<local_count;i++){
        if(locals[i].state || now_ms<locals[i].retry_ms)continue;
        float xyz[3];if(resolve(locals[i].handle)!=locals[i].actor || !rd(locals[i].actor+0x50,xyz,sizeof xyz)){locals[i].state=2;continue;}
        float dx=xyz[0]-master[0],dz=xyz[2]-master[2],d=dx*dx+dz*dz;
        if(best<0 || d<best_d){best=(int)i;best_d=d;}
    }
    if(best<0)return;
    NaturalLocal *n=&locals[best];n->state=1;
    natural_reserved=0;
    if(!promote(c,n)){if(promote_retry){n->state=0;n->retry_ms=now_ms+1000;n->hidden_tries++;}return;}
    if(promoted_count<sizeof promoted_actors/sizeof *promoted_actors)promoted_actors[promoted_count++]=n->actor;
    if(atomic_flag_test_and_set_explicit(&natural_busy,memory_order_acquire))return;
    if(natural_count<sizeof natural_queue/sizeof *natural_queue){
        natural_queue[(natural_head+natural_count)%32]=(NaturalSpawn){n->actor,n->bank,n->ordinal};
        natural_count++;natural_shared++;
    }
    atomic_flag_clear_explicit(&natural_busy,memory_order_release);
}
/* V181 (V180 manual): all 48 slots took the nearest enemies in the first
   seconds (up to 281 units away) and nothing else was shared; a level-50
   roaming enemy (data 2047) that spawned later stayed host-only. A local
   (unshared) enemy clearly nearer than the farthest idle shared one now takes
   its slot: the far one is retired with the game's own request (1ef7e0, as
   the placement manager retires far enemies), leaves through the ordinary
   LEFT path (guest removal ACK, slot free) and promote_next shares the nearer
   one into that slot. The placement respawns the far enemy natively later.
   Idle = full HP and no battle relationship (actor +0x2c0 counter 0). */
static uint64_t natural_swap_ms;static unsigned natural_swaps;
static int natural_idle(const struct EnemySlot *e,const float from[3],float *d){
    float at[3];int32_t hp[2];uint32_t count;
    if(!e->pinned || !e->ready || e->dying || e->fault || e->closing || e->releasing || !e->attempted ||
       resolve(e->handle)!=e->actor || !rd(e->actor+0x50,at,12) || field(e->actor,0x200)!=e->battle ||
       !rd(e->battle+0x250,hp,8) || hp[0]<=0 || hp[0]!=hp[1] || !rd(e->actor+0x2c0,&count,4) || count)return 0;
    float dx=at[0]-from[0],dz=at[2]-from[2];*d=sqrtf(dx*dx+dz*dz);return 1;
}
static void natural_swap(void){
    uint64_t now=plat_now_ms();
    if(natural_reserved && now-natural_swap_ms>30000)natural_reserved=0;
    if(!local_count || natural_count || natural_free() || now-natural_swap_ms<1000)return;
    for(unsigned s=1;s<xcx_native_enemy_slots();s++)
        if(enemies[s].releasing || (enemies[s].awaiting_removal && !natural_removal_done(enemies[s].awaiting_removal)))return;
    float from[3];if(!player_place(enemies[0].master,from))return;
    int best=-1;float dc=0;
    for(unsigned i=0;i<local_count;i++){
        NaturalLocal *n=&locals[i];float xyz[3];int32_t hp=0;uint64_t battle;
        if(n->state)continue;
        if(resolve(n->handle)!=n->actor || !byte_is(n->actor,0xb4,5) || field(n->actor,0x1c8) ||
           !pointer(battle=field(n->actor,0x200)) || !rd(battle+0x250,&hp,4) || hp<=0 || !rd(n->actor+0x50,xyz,12)){n->state=2;continue;}
        float dx=xyz[0]-from[0],dz=xyz[2]-from[2],d=sqrtf(dx*dx+dz*dz);
        if(best<0 || d<dc){best=(int)i;dc=d;}
    }
    if(best<0)return;
    int farthest=-1;float df=0;
    for(unsigned s=1;s<xcx_native_enemy_slots();s++){
        unsigned previous=xcx_native_enemy_slot_select(s);int natural=xcx_native_enemy_slot_natural();xcx_native_enemy_slot_select(previous);
        float d;
        if(natural && natural_idle(&enemies[s],from,&d) && d>df){farthest=(int)s;df=d;}
    }
    /* V189 (V188 manual: all slots filled with the nearest enemies at session
       start, up to ~300 m; the big level 40-53 enemies spawned farther and
       stayed host-only, no swap ever met 'df >= 120 and df >= 1.3 dc + 30').
       Keep the nearest enemies shared: a local enemy at least 40 m nearer than
       the farthest idle shared one takes its slot. */
    {static uint64_t logged;
     if(now-logged>=10000){logged=now;
        rt_log("native enemy: swap check: nearest local enemy data %u at %.0f, farthest idle shared slot %d at %.0f (swaps %u)",
            locals[best].data,dc,farthest,df,natural_swaps);}}
    if(farthest<0 || df<dc+40.0f)return;
    enemies[farthest].releasing=now?now:1;natural_swap_ms=now;natural_swaps++;natural_reserved=1;
    rt_log("native enemy: SWAP %u: slot %d id %llx (idle, distance %.0f) gives way to local enemy data %u handle %x (distance %.0f); retiring the farthest one natively",
        natural_swaps,farthest,(unsigned long long)enemies[farthest].id,df,locals[best].data,locals[best].handle,dc);
}
static void adopt_next(Cpu *c){
    if(!world(c))return;
    /* The engagement path (original 52050 relationship append) needs the
       slot's scratch; a natural slot never spawns, so allocate it here before
       taking a queued enemy (V163 manual: a guest-first attack found none,
       the enemy kept no target and faded out). */
    if(!enemy.scratch)enemy.scratch=mem_kernel_alloc(0x100,16);
    if(!enemy.scratch)return;
    if(enemy.awaiting_removal){
        if(!natural_removal_done(enemy.awaiting_removal)){
            if(!enemy.held){enemy.held=1;
                rt_log("native enemy: slot %u waits for the guest to acknowledge the removal of %llx before sharing its next enemy",
                    xcx_native_enemy_slot(),(unsigned long long)enemy.awaiting_removal);}
            return;
        }
        enemy.awaiting_removal=0;enemy.held=0;
    }
    if(atomic_flag_test_and_set_explicit(&natural_busy,memory_order_acquire))return;
    NaturalSpawn n={0};
    if(natural_count){n=natural_queue[natural_head];natural_head=(natural_head+1)%32;natural_count--;}
    atomic_flag_clear_explicit(&natural_busy,memory_order_release);
    if(!n.actor)return;
    enemy.actor=n.actor;enemy.handle=word(n.actor,0x130);enemy.object=field(n.actor,0x1c8);
    enemy.control=field(n.actor,0x1d0);enemy.component=field(n.actor,0x1d8);
    enemy.battle=field(n.actor,0x200);enemy.id=field(enemy.object,0x20);
    uint16_t data=0;uint8_t level=0;uint32_t scale=0;
    (void)rd(enemy.object+0x21a,&data,2);(void)rd(enemy.object+0x21e,&level,1);(void)rd(enemy.object+0x180,&scale,4);
    xcx_native_enemy_slot_bind_identity(data,level,scale>0&&scale<=1000?scale:0);
    enemy.attempted=1;
    if(!data || !level || !object_owned() || resolve(enemy.handle)!=enemy.actor || !byte_is(enemy.actor,0xb4,5) ||
       field(enemy.component,0)!=MAIN(0x1c33958) || word(enemy.component,8)!=enemy.handle ||
       field(enemy.component,0x10)!=enemy.actor || field(enemy.battle,0)!=MAIN(0x1c31748)) {
        if(natural_reports<16){natural_reports++;
            rt_log("native enemy: natural adoption refused: bank %u ordinal %u actor %llx data %u level %u scale %u object %s (token %08x handle %08x key1 %08x map %u key0 %llx/%08x/%08x)",
                n.bank,n.ordinal,(unsigned long long)n.actor,data,level,scale,object_owned_why(),word(enemy.object,0x60),enemy.handle,
                word(enemy.object,0xa8),enemy.map,(unsigned long long)field(enemy.object,0x58),word(enemy.object,0x60),word(enemy.object,0x64));}
        /* Release the slot (nothing pinned). The refused enemy is already a
           registered type-4 object that the native publisher sends: retire
           it with the original request and let the pending scans pass over
           its queue nodes, as for a retired shared enemy. */
        if(promoted_actor(n.actor)){
            /* A promoted natural enemy stays the host's local enemy: unregister
               its type-4 object (43b0f0, bae8b0, as close_enemy does), detach
               the pair and the network component. Never retire the actor. */
            uint64_t zero=0;
            if(pointer(enemy.object)){(void)call1(c,MAIN(0x43b0f0),enemy.object);(void)call1(c,MAIN(0xbae8b0),enemy.object);}
            if(resolve(enemy.handle)==enemy.actor){
                memcpy((void *)(uintptr_t)(enemy.actor+0x1c8),&zero,8);memcpy((void *)(uintptr_t)(enemy.actor+0x1d0),&zero,8);
                (void)call(c,MAIN(0x1ed56c),3,(uint64_t[8]){enemy.actor,0,0},0);
            }
            rt_log("native enemy: promoted natural enemy demoted after refused adoption: actor %llx id %llx",
                (unsigned long long)enemy.actor,(unsigned long long)enemy.id);
        } else {
            reject_id(enemy.id);
            if(resolve(enemy.handle)==enemy.actor && byte_is(enemy.actor,0xb4,5))(void)call1(c,MAIN(0x1ef7e0),enemy.actor);
        }
        enemy.actor=enemy.object=enemy.control=enemy.component=enemy.battle=enemy.id=0;enemy.handle=0;enemy.attempted=0;
        xcx_native_enemy_slot_bind_identity(0,0,0);return;
    }
    if(call1(c,MAIN(0x1732d30),enemy.control)!=enemy.control){fail("natural strong retain");return;}
    enemy.pinned=1;
    WireStatus initial_status;
    if(!actor_owned(0) || !wire_values(enemy.initial_values,&initial_status)){
        uint32_t flags=0;uint8_t cleanup=0,gate=0;uint16_t battle_level=0;int32_t hp[2]={0};
        (void)rd(enemy.actor+0xd0,&flags,4);(void)rd(enemy.actor+0xd6,&cleanup,1);(void)rd(enemy.component+0x20,&gate,1);
        (void)rd(enemy.battle+0x3e3e,&battle_level,2);(void)rd(enemy.battle+0x250,hp,8);
        rt_log("native enemy: natural adoption state: actor %d flags %08x cleanup %02x gate %u battle level %u hp %d/%d",
            actor_owned(0),flags,cleanup,gate,battle_level,hp[0],hp[1]);
        /* Passthrough: identity (the handle still resolves to this actor)
           is enough; its values are the game's own. */
        if(!(resolve(enemy.handle)==enemy.actor && pass("natural adoption actor/wire values"))){
            fail("natural adoption actor/wire state");return;
        }
    }
    xcx_native_enemy_slot_bind_id(enemy.id);
    float at[3]={0},from[3]={0};(void)rd(enemy.actor+0x50,at,12);(void)rd(enemy.master+0x50,from,12);
    float dx=at[0]-from[0],dz=at[2]-from[2];
    rt_log("native enemy: ADOPTED natural type4 slot %u id %llx bank %u ordinal %u data %u level %u actor %llx handle %x distance %.0f (shared %u turned away %u)",
        xcx_native_enemy_slot(),(unsigned long long)enemy.id,n.bank,n.ordinal,data,level,(unsigned long long)enemy.actor,enemy.handle,
        sqrtf(dx*dx+dz*dz),natural_shared,natural_turned);
}
/* Milestone 2: the shared natural enemy died (HP 0, or its actor is gone).
   Its death, fade, retirement request (1ef7e0) and type-4 unregistration
   (bae8b0, from its network component; the property manager then queues the
   original removal to the peer) are the game's own. This slot only waits for
   them, releases its retained owner and frees itself for the next natural
   enemy (the placement's own respawn). Its queue nodes are passed over by the
   pending scans as a retired identity. */
static unsigned natural_deaths;
static uint64_t natural_dead_ids[XCX_NATIVE_RETIRED_IDS];static unsigned natural_dead_count,natural_dead_next;
int xcx_native_enemies_natural_dead_id(uint64_t id){
    for(unsigned i=0;i<natural_dead_count;i++)if(id && natural_dead_ids[i]==id)return 1;
    return 0;
}
unsigned xcx_native_enemies_natural_dead_ids(uint64_t *ids,unsigned capacity){
    unsigned n=natural_dead_count<capacity?natural_dead_count:capacity;
    for(unsigned i=0;i<n;i++)ids[i]=natural_dead_ids[i];
    return n;
}
/* V166 (V165 manual): four natural enemies left at once and their slots took
   four new enemies on the same tick. The guest still held those slots (it had
   not processed the removals), so it held every carrier naming the new ids -
   including the original removals that would have freed them - and the
   stream wedged. A slot now takes its next enemy only after the guest has
   acknowledged the original removal of its previous occupant (the removal
   record's own sequence, ACKed by the guest's original receiver). */
static uint16_t natural_removal_sequence[XCX_NATIVE_RETIRED_IDS];
static uint8_t natural_removal_state[XCX_NATIVE_RETIRED_IDS]; /* 1 sent, 2 acknowledged */
static uint64_t natural_removal_sent_ms[XCX_NATIVE_RETIRED_IDS];
/* V187 (V186 manual: only 6 of 47 shared slots held an enemy late in the
   session; the rest waited for removal ACKs that never matched, because the
   removal record had left through a path that does not record it as sent and
   the 64-id ring no longer evicted those ids within seconds as the 16-id ring
   did). A slot waits at most this long after its occupant retired; ACKs came
   after 37-72 ms, the slowest seen 1.6 s. */
enum { NATURAL_REMOVAL_WAIT_MS=3000 };
static uint64_t natural_retired_ms[XCX_NATIVE_RETIRED_IDS];static uint8_t natural_removal_released[XCX_NATIVE_RETIRED_IDS];
static int natural_dead_index(uint64_t id){
    for(unsigned i=0;i<natural_dead_count;i++)if(id && natural_dead_ids[i]==id)return (int)i;
    return -1;
}
void xcx_native_enemies_natural_removal_sent(uint64_t id,uint16_t sequence){
    int i=natural_dead_index(id);
    if(i<0 || natural_removal_state[i]==2)return;
    if(natural_removal_state[i]!=1){natural_removal_sent_ms[i]=plat_now_ms();}
    natural_removal_state[i]=1;natural_removal_sequence[i]=sequence;
}
void xcx_native_enemies_natural_removal_acknowledged(uint64_t id,uint16_t sequence){
    int i=natural_dead_index(id);
    if(i<0)return;
    static unsigned seen;
    if(seen<24){seen++;rt_log("native enemy: guest ACK of dead natural enemy %llx sequence %u (removal %u state %u)",
        (unsigned long long)id,sequence,natural_removal_sequence[i],natural_removal_state[i]);}
    if(natural_removal_state[i]!=1)return;
    if((uint16_t)(sequence-natural_removal_sequence[i])>=0x8000u){
        static unsigned early;
        if(early<16){early++;rt_log("native enemy: guest ACK of dead natural enemy %llx sequence %u precedes its removal %u",
            (unsigned long long)id,sequence,natural_removal_sequence[i]);}
        return;
    }
    natural_removal_state[i]=2;
    static unsigned reports;
    if(reports<32){reports++;
        rt_log("native enemy: guest acknowledged the original removal of natural enemy %llx (sequence %u) after %llu ms; its slot may share the next enemy",
            (unsigned long long)id,sequence,(unsigned long long)(plat_now_ms()-natural_removal_sent_ms[i]));}
}
/* 1 when the removal is acknowledged, or no longer tracked (the ring moved
   on; nothing left to wait for). */
static int natural_removal_done(uint64_t id){
    int i=natural_dead_index(id);
    if(i<0 || natural_removal_state[i]==2)return 1;
    uint64_t now=plat_now_ms();
    if(!natural_retired_ms[i] || now-natural_retired_ms[i]<NATURAL_REMOVAL_WAIT_MS)return 0;
    if(!natural_removal_released[i]){
        natural_removal_released[i]=1;
        static unsigned reports;
        if(reports<64 || !(reports&63))
            rt_log("native enemy: removal of natural enemy %llx not acknowledged %llu ms after retirement (state %u sequence %u); its slot shares the next enemy (release %u)",
                (unsigned long long)id,(unsigned long long)(now-natural_retired_ms[i]),natural_removal_state[i],natural_removal_sequence[i],reports);
        reports++;
    }
    return 1;
}
/* The slot's own publish() drives the original type4 publication (43af2c)
   each tick; the death is seen first on the same tick, so publish the dead
   state once more while the object is still registered (the killing blow's
   HP 0 must reach the guest before the original removal). */
static void publish_final(Cpu *c){
    uint64_t clock=field(MAIN(0x2782e08),0);
    if(field(enemy.object,0)!=MAIN(0x1c557f8) || !field(enemy.object,0x38) || !byte_is(enemy.interface,0x20,1) ||
       !clock || (word(clock,0x4c)&~1u)!=2 || field(MAIN(0x1c557f8),0x40)!=MAIN(0x43af2c) || !rt_dispatch_lookup(MAIN(0x43af2c))){
        rt_log("native enemy: dead natural enemy %llx not published again (registered %d)",(unsigned long long)enemy.id,field(enemy.object,0x38)!=0);
        return;
    }
    int32_t before=(int32_t)word(enemy.object,0x264);
    /* V176: at death the actor's HP is 0 but nothing copies it into the
       network object (V156: actor 0, object 29; V175: object 4714), so the
       guest's copy never died natively (no kill, rewards or battle end). The
       game's own type-4 HP setter 0x43b46c stores it and marks the HP group
       dirty for the original publisher 0x43af2c below. */
    int32_t actor_hp=1;
    if(field(enemy.actor,0x200)==enemy.battle && rd(enemy.battle+0x250,&actor_hp,4) && actor_hp<=0 && before>0 &&
       byte_is(enemy.object,0x48,1) && rt_dispatch_lookup(MAIN(0x43b46c)))
        (void)call(c,MAIN(0x43b46c),2,(uint64_t[8]){enemy.object,0},0);
    (void)call1(c,MAIN(0x43af2c),enemy.object);
    rt_log("native enemy: dead natural enemy %llx published again: actor HP %d object HP %d -> %d present %u",
        (unsigned long long)enemy.id,(int32_t)word(enemy.battle,0x250),before,(int32_t)word(enemy.object,0x264),word(enemy.object,0x260)&0xff);
}
static int natural_dead(void){
    if(!xcx_native_enemy_death_allowed() || !enemy.pinned || !enemy.ready)return 0;
    if(resolve(enemy.handle)!=enemy.actor)return 1;
    /* The game also retires a living natural enemy (it disengages and fades
       out; V163 manual): its original cleanup marks the actor (+0xd6 bits
       1/2) and unregisters the type-4 record, as for a death. That exit is
       the game's own and follows the same path. */
    uint8_t cleanup=0,removed=0;uint64_t record=field(enemy.object,0x38);
    if((rd(enemy.actor+0xd6,&cleanup,1) && (cleanup&6)) || !record || (rd(record+0xc,&removed,1) && (removed&2)))return 1;
    int32_t hp=1;
    return field(enemy.actor,0x200)==enemy.battle && rd(enemy.battle+0x250,&hp,4) && hp<=0;
}
static void natural_death(Cpu *c){
    uint64_t now=plat_now_ms();
    int present=resolve(enemy.handle)==enemy.actor;
    uint64_t manager=field(enemy.object,0x18),record=field(enemy.object,0x38),record_control=field(enemy.object,0x40);
    if(!enemy.dying){
        enemy.dying=now?now:1;natural_deaths++;
        natural_removal_state[natural_dead_next]=0;natural_removal_sequence[natural_dead_next]=0;
        natural_retired_ms[natural_dead_next]=0;natural_removal_released[natural_dead_next]=0;
        natural_dead_ids[natural_dead_next]=enemy.id;natural_dead_next=(natural_dead_next+1)%XCX_NATIVE_RETIRED_IDS;
        if(natural_dead_count<XCX_NATIVE_RETIRED_IDS)natural_dead_count++;
        if(present && record && !enemy.closing)publish_final(c);
        int32_t hp=0;uint8_t cleanup=0;
        if(present){(void)rd(enemy.actor+0xd6,&cleanup,1);if(field(enemy.actor,0x200)==enemy.battle)(void)rd(enemy.battle+0x250,&hp,4);}
        rt_log("native enemy: NATURAL ENEMY %s slot %u id %llx handle %x actor %llx present %d registered %d HP %d cleanup %02x; original %s and cleanup continue (deaths %u)",
            present && hp>0?"LEFT":"DIED",xcx_native_enemy_slot(),(unsigned long long)enemy.id,enemy.handle,(unsigned long long)enemy.actor,
            present,record!=0,hp,cleanup,present && hp>0?"retirement":"death",natural_deaths);
    }
    if(present || record || record_control){
        if(now-enemy.dying>=30000 && !enemy.held){
            enemy.held=1;
            rt_log("native enemy: natural enemy %llx still in native cleanup after 30 s: actor present %d manager %llx record %llx control %llx d4 %08x d6 %02x",
                (unsigned long long)enemy.id,present,(unsigned long long)manager,(unsigned long long)record,(unsigned long long)record_control,
                present?word(enemy.actor,0xd4):0,present?word(enemy.actor,0xd6)&0xff:0);
        }
        return;
    }
    uint64_t id=enemy.id,died=enemy.dying;unsigned slot=xcx_native_enemy_slot();
    (void)call1(c,SDK(0x5b7970),enemy.control);
    reject_id(id);retired_id=id;
    /* The slot keeps its session binding (controller, owner, master, area),
       so the next natural enemy is adopted on the next tick. */
    struct EnemySlot kept=enemy;
    memset(&enemy,0,sizeof enemy);
    enemy.enabled=kept.enabled;enemy.scratch=kept.scratch;enemy.initialized=kept.initialized;
    enemy.controller=kept.controller;enemy.session=kept.session;enemy.manager=kept.manager;
    enemy.interface=kept.interface;enemy.interface_control=kept.interface_control;
    enemy.owner=kept.owner;enemy.tls=kept.tls;enemy.thread=kept.thread;
    enemy.master=kept.master;enemy.master_ms=kept.master_ms;enemy.master_handle=kept.master_handle;
    enemy.area_class=kept.area_class;enemy.map=kept.map;enemy.area=kept.area;enemy.gate=kept.gate;
    enemy.awaiting_removal=id;
    {int i=natural_dead_index(id);if(i>=0)natural_retired_ms[i]=now?now:1;}
    xcx_native_enemy_slot_bind_id(0);xcx_native_enemy_wire_reset();
    rt_log("native enemy: NATURAL ENEMY RETIRED slot %u id %llx after %llu ms: actor gone, type4 unregistered natively (manager %llx), owner released; slot free",
        slot,(unsigned long long)id,(unsigned long long)(now-died),(unsigned long long)manager);
}
static void publish(Cpu *c) {
    if(!enemy.ready || enemy.closing || !fresh(plat_now_ms(),enemy.actor_ms))return;
    /* Native44637c returns before45f4d8 when this existing flag is1. The
       original43af2c may then update its own appearance cache without queuing
       a duplicate actor. Never force that flag or normalize the cache. */
    if(!byte_is(enemy.interface,0x20,1)){(void)wait_gate("native appearance suppression flag20 must already be1");return;}
    uint64_t clock=field(MAIN(0x2782e08),0),registration[2],again[2];uint32_t cached;
    if(!world(c) || !object_owned() || !actor_owned(0)) {if(world(c) && pass("enemy publication ownership"))return;fail("enemy publication ownership");return;}
    if(!half_is(enemy.object,0x64,1) || !rd(enemy.object+0x1788,&cached,4) || cached>1)
        {(void)wait_gate("supported enemy appearance state/cache");return;}
    if(!clock || (word(clock,0x4c)&~1u)!=2 ||
       field(MAIN(0x1c557f8),0x40)!=MAIN(0x43af2c) ||
       !rt_dispatch_lookup(MAIN(0x43af2c)) || !rd(enemy.object+0x38,registration,sizeof registration))
        {(void)wait_gate("native enemy publication clock/callback");return;}
    (void)call1(c,MAIN(0x43af2c),enemy.object);
    if(!world(c) || !object_owned() || !actor_owned(0) || !byte_is(enemy.interface,0x20,1) ||
       !half_is(enemy.object,0x64,1) || !rd(enemy.object+0x1788,&cached,4) || cached!=1 ||
       !rd(enemy.object+0x38,again,sizeof again) || memcmp(registration,again,sizeof again))
        {if(world(c) && pass("enemy publication outcome"))return;fail("enemy publication outcome");return;}
    if(!enemy.publishing) {
        enemy.publishing=1;
        rt_log("native enemy: original type4 publication active; shared damage remains disabled");
    }
}
/* Native45f660 walks every type5 and retires all matching control holders.
   Permit exactly our generation, with no recursive descendants. */
static int hold_retirement(const char *reason,uint64_t address,uint32_t handle) {
    if(!enemy.held) {
        enemy.held=1;
        rt_log("native enemy: close held: %s at %llx handle %x",reason,(unsigned long long)address,handle);
    }
    return 0;
}
static int retirement_shape(void) {
    uint64_t sentinel,links[2];uint32_t children[17];
    if(!rd(enemy.actor+0x148,&sentinel,8) || !pointer(sentinel) || !rd(sentinel,links,16))
        return hold_retirement("child sentinel unreadable",enemy.actor+0x148,0);
    if(links[0]!=sentinel || links[1]!=sentinel)
        return hold_retirement("linked children",sentinel,0);
    if(!rd(enemy.actor+0x180,children,sizeof children))
        return hold_retirement("child handles unreadable",enemy.actor+0x180,0);
    for(unsigned i=0;i<17;i++)if(children[i]&0x8007ffffu)
        return hold_retirement("indexed child handle",enemy.actor+0x180+i*4,children[i]);
    uint64_t manager=field(MAIN(0x1d557a8),0),list=field(manager,0x98),end=field(list,0x20),node;
    uint8_t ready;if(!rd(field(MAIN(0x1d557a0),0),&ready,1) || !(ready&1) ||
       !pointer(list) || !pointer(end) || !rd(end,links,16))
        return hold_retirement("type5 list readiness",manager,0);
    node=links[0];uint64_t previous=end;unsigned matches=0,count=0;
    while(node!=end) {
        uint64_t next,prev;uint32_t handle;
        if(++count>4096)return hold_retirement("type5 traversal limit",node,0);
        if(!pointer(node) || !rd(node,&next,8) || !rd(node+8,&prev,8))
            return hold_retirement("type5 node unreadable",node,0);
        if(prev!=previous)return hold_retirement("type5 previous link",node+8,0);
        if(!rd(node+0x10,&handle,4))return hold_retirement("type5 handle unreadable",node+0x10,0);
        uint64_t actor=resolve(handle),control;
        if(!actor)return hold_retirement("type5 actor generation",node,handle);
        if(!byte_is(actor,0xb4,5) || word(actor,0x130)!=handle || !rd(actor+0x1d0,&control,8))
            return hold_retirement("type5 actor binding",actor,handle);
        if(control==enemy.control) {
            if(actor!=enemy.actor || handle!=enemy.handle || ++matches!=1)
                return hold_retirement("type5 duplicate control holder",actor,handle);
        }
        previous=node;node=next;
    }
    if(matches!=1)return hold_retirement("type5 owned holder absent",list,enemy.handle);
    if(previous!=links[1])return hold_retirement("type5 tail link",end+8,0);
    if(field(manager,0x98)!=list || field(list,0x20)!=end)
        return hold_retirement("type5 list changed",list,0);
    return 1;
}
static int generation_gone(void) {
    uint8_t ready;uint64_t a,b;uint32_t generation,again;
    uint64_t slot=MAIN(0x1dc1868)+(uint64_t)((enemy.handle>>19)&0xfff)*0x18;
    if(enemy.handle&0x80000000u)slot+=0x1a028; /* second actor bank, as resolve() */
    if(!rd(MAIN(0x1df58c0),&ready,1) || !(ready&1) ||
       !rd(slot+0x10,&a,8) || !rd(slot+0x20,&generation,4) ||
       !rd(slot+0x10,&b,8) || !rd(slot+0x20,&again,4) || a!=b || generation!=again ||
       generation>0x7ffffu || generation==(enemy.handle&0x7ffffu) || a==enemy.actor)return 0;
    if(!generation)return !a;
    return pointer(a) && word(a,0x130)==((enemy.handle&0xfff80000u)|generation);
}
static int close_enemy(Cpu *c) {
    if(!enemy.attempted)return 1;
    if(enemy.fault || !enemy.pinned || !world(c) || !object_owned())return 0;
    if(!enemy.retiring) {
        if(!fresh(plat_now_ms(),enemy.actor_ms))return hold_retirement("stale actor callback",enemy.actor,enemy.handle);
        if(!actor_owned(0))return hold_retirement("actor ownership",enemy.actor,enemy.handle);
        if(!retirement_shape())return 0;
        uint32_t type=5;memcpy(enemy.scratch+0x48,&type,4);
        memcpy(enemy.scratch+0x50,&enemy.object,8);memcpy(enemy.scratch+0x58,&enemy.control,8);
        enemy.retiring=1;
        (void)call1(c,MAIN(0x461210),(uint64_t)(uintptr_t)(enemy.scratch+0x40));
        if(!world(c) || !object_owned() || resolve(enemy.handle)!=enemy.actor || !(word(enemy.actor,0xd4)&(1u<<17))) {
            if(!pass("native retirement outcome"))fail("native retirement outcome");return 0;
        }
        rt_log("native enemy: original control-identity retirement requested; awaiting ordinary cleanup");
    }
    if(!generation_gone())return 0;
    (void)call1(c,MAIN(0x43b0f0),enemy.object);
    (void)call1(c,MAIN(0xbae8b0),enemy.object);
    uint64_t manager,record,control;
    if(!owner(c) || !rd(enemy.object+0x18,&manager,8) || manager ||
       !rd(enemy.object+0x38,&record,8) || record || !rd(enemy.object+0x40,&control,8) || control) {
        if(!pass("native unregister outcome"))fail("native unregister outcome");return 0;
    }
    (void)call1(c,SDK(0x5b7970),enemy.control);
    enemy.object=enemy.control=0;enemy.pinned=0;enemy.retired=1;
    rt_log("native enemy: actor generation retired; type4 unregistered and retained owner released");return 1;
}
/* The end of a session for a slot that shares a natural enemy.

   close_enemy() above was written for the scripted test enemy, which has no
   child actors: retirement_shape() holds the close for any enemy that has
   one, and every natural enemy has (16 indexed child handles at actor+0x180
   and one more at actor+0x1c0; the retiring line below names what a slot's
   children are). With natural sharing the host's close therefore never
   finished.

   The children need no special care. The control-identity retirement that
   close_enemy() requests (main+0x461210 -> main+0x45f660) does nothing but
   call the game's actor retirement main+0x1ef7e0 for each holder, and
   main+0x1ef7e0 is the retirement of an actor together with its children: it
   marks the actor and its linked children (main+0x1ef750, actor+0xd4 bit 17),
   then calls itself for each indexed child and clears the child's parent
   handle (+0x134) and the table entry. It is what the game runs when an
   enemy despawns, and what this file already requests for a shared natural
   enemy that gives its slot to a nearer one (controller_one, "releasing").

   So a natural slot closes like that swap: one main+0x1ef7e0 for the enemy,
   then natural_death() waits for the game's own cleanup (the actor's
   generation ends and its network component unregisters the type-4 object,
   main+0xbae8b0) and releases the retained owner. The enemy leaves this
   game's world; the world rebuild after the session (coop_native_session.c
   after_session) places it again as an ordinary local enemy.

   If the actor is gone and the object is still registered ten seconds later,
   the object is unregistered the way close_enemy() does it. Returns 1 when
   the slot holds nothing. */
enum { NATURAL_CLOSE_UNREGISTER_MS=10000 };
static unsigned natural_close_reports;
static int close_natural(Cpu *c) {
    if(!enemy.attempted)return 1;
    if(!enemy.pinned)return enemy.fault!=0;   /* a refused adoption that retained nothing */
    int present=resolve(enemy.handle)==enemy.actor;
    if(!enemy.dying && !enemy.release_requested && present && byte_is(enemy.actor,0xb4,5) &&
       field(enemy.actor,0x1c8)==enemy.object && field(enemy.actor,0x1d0)==enemy.control) {
        if(natural_close_reports<4) {
            natural_close_reports++;
            char text[400];int n=0;text[0]=0;uint32_t children[17]={0};unsigned count=0;
            (void)rd(enemy.actor+0x180,children,sizeof children);
            for(unsigned i=0;i<17;i++) {
                if(!(children[i]&0x8007ffffu))continue;
                count++;
                uint64_t child=resolve(children[i]);uint8_t type=0;uint64_t vtable=field(child,0);
                if(child)(void)rd(child+0xb4,&type,1);
                if(n>=0 && (size_t)n<sizeof text-60)
                    n+=snprintf(text+n,sizeof text-(size_t)n," [%u] %08x type %u class main+0x%llx parent %08x",i,children[i],type,
                        (unsigned long long)(vtable>=MOD_MAIN_BASE?vtable-MOD_MAIN_BASE:0),child?word(child,0x134):0u);
            }
            rt_log("native enemy: close: slot %u id %llx handle %x retires with %u child actors:%s",
                xcx_native_enemy_slot(),(unsigned long long)enemy.id,enemy.handle,count,text);
        }
        (void)call1(c,MAIN(0x1ef7e0),enemy.actor);
        enemy.release_requested=1;
    }
    natural_death(c);
    if(!enemy.attempted)return 1;
    uint64_t now=plat_now_ms();
    if(enemy.dying && now-enemy.dying>=NATURAL_CLOSE_UNREGISTER_MS && resolve(enemy.handle)!=enemy.actor && generation_gone() && owner(c) &&
       pointer(enemy.object) && field(enemy.object,0)==MAIN(0x1c557f8) && field(enemy.object,0x10)==enemy.control &&
       (field(enemy.object,0x38) || field(enemy.object,0x40)) && !enemy.retiring) {
        enemy.retiring=1;   /* once */
        (void)call1(c,MAIN(0x43b0f0),enemy.object);
        (void)call1(c,MAIN(0xbae8b0),enemy.object);
        rt_log("native enemy: close: slot %u id %llx: actor gone, type4 object still registered after %llu ms; unregistered here (record %llx control %llx)",
            xcx_native_enemy_slot(),(unsigned long long)enemy.id,(unsigned long long)(now-enemy.dying),
            (unsigned long long)field(enemy.object,0x38),(unsigned long long)field(enemy.object,0x40));
        natural_death(c);
    }
    return !enemy.attempted;
}
void xcx_native_enemies_register(void) {
    const char *mode=cfg_get("XCX_NATIVE_ENEMIES");enemy.enabled=mode && !strcmp(mode,"spawn");
    /* the guest's slots (coop_native_enemy_spec.h xcx_native_enemy_slot_guests) hold copies, made by coop_native_enemy_receive.c */
    for(unsigned s=0;s<XCX_NATIVE_ENEMY_SLOTS;s++)enemies[s].enabled=s<xcx_native_enemy_slots() && !xcx_native_enemy_slot_guests(s)?enemy.enabled:0;
    if(enemy.enabled)rt_log("native enemy: isolated host spawn experiment enabled; shared damage remains disabled");
    const char *admission=cfg_get("XCX_NATIVE_ADMISSION");
    if(enemy.enabled)xcx_native_enemy_packet_relaxed_parts(admission && (!strcmp(admission,"relaxed")||!strcmp(admission,"passthrough")));
}
static int controller_one(Cpu *c,uint64_t controller,unsigned role,int ready,int closing) {
    if(!enemy.enabled || role!=1 || enemy.retired)return 1;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    int quiet=0;if(closing)enemy.closing=1;
    /* A quarantined natural slot still gives its enemy back at the close. */
    /* Any other quarantined slot does not hold the close: what it retained stays, as after the watchdog. */
    if(enemy.fault && !(enemy.closing && enemy.initialized && xcx_native_enemy_slot_natural())){quiet=enemy.closing;goto done;}
    if(!enemy.initialized) {
        if(enemy.closing){quiet=1;goto done;}
        uint64_t actor;uint32_t handle,map;XcxCoopAreaSnapshot area={0};
        if(!ready){(void)wait_gate("native session readiness");goto done;}
        if(!xcx_native_player_flow_ready()){(void)wait_gate("native remote player readiness");goto done;}
        if(!c || c!=kern_cpu() || !c->thread || !c->tpidr){(void)wait_gate("native controller execution context");goto done;}
        if(!byte_is(controller,0x10e8,1)){(void)wait_gate("native host creation gate10e8");goto done;}
        if(!master(&actor,&handle,&area) || !rd(MAIN(0x1f97dbc),&map,4) || map>UINT16_MAX)
            {(void)wait_gate("stable master/map identity");goto done;}
        enemy.controller=controller;enemy.session=field(controller,0x18);enemy.manager=field(enemy.session,0x78);
        enemy.interface=field(controller,0x10f0);enemy.interface_control=field(controller,0x10f8);
        enemy.owner=plat_thread_id();enemy.tls=c->tpidr;enemy.thread=(uint64_t)(uintptr_t)c->thread;
        enemy.master=actor;enemy.master_handle=handle;enemy.area=area;enemy.map=map;
        if(!pointer(enemy.interface_control) || !world(c)){(void)wait_gate("initial world/session owner");goto done;}
        enemy.initialized=1;
    }
    /* A closing slot that shares nothing holds nothing: it is quiet whatever
       the world does while the rest of the session closes (the players'
       detach changes the master, which used to quarantine every empty slot). */
    if(enemy.closing && !enemy.attempted){quiet=1;goto done;}
    /* A closing slot gives its natural enemy back whatever this game's world does meanwhile. The world test
       below (master, map, area) is for sharing; a fast travel begun just before the close, or the players'
       detach, changes the master, and the slot then quarantined, never reported quiet, and the close waited
       for it for the rest of the process. close_natural() needs the session's owner only (thread, controller,
       session, manager): it identifies the actor by its handle and its network object, and when the world
       change has already taken the actor it waits for the object's unregistration like after any retirement. */
    if(enemy.closing && xcx_native_enemy_slot_natural() && controller==enemy.controller && owner(c)){quiet=close_natural(c);goto done;}
    if(controller!=enemy.controller || !world(c)){
        if(world_reset(c,controller))goto done;
        /* Relaxed: a reset first tears the old world down while slot0 still
           names the old master (V140). Wait for the new master generation
           instead of quarantining; give up after 60 s of a changed world. */
        if(relaxed_enemy_rebind() && controller==enemy.controller && !enemy.closing) {
            uint64_t now=plat_now_ms();
            if(!world_wait_ms) {
                world_wait_ms=now?now:1;
                rt_log("native enemy: world changed with master %08x still in slot0; waiting for the world reset",enemy.master_handle);
            }
            if(now-world_wait_ms<60000)goto done;
        }
        fail("world or native session owner changed");goto done;
    }
    world_wait_ms=0;
    if(!enemy.closing && (enemy.dying || natural_dead())){natural_death(c);goto done;}
    if(enemy.closing){quiet=xcx_native_enemy_slot_natural()?close_natural(c):close_enemy(c);goto done;}
    uint64_t now=plat_now_ms();
    /* Natural placements turned away before the session was up: the native
       spawner does not retry them, so retry each through its own f_383e40. */
    int anchor_ready=enemy.ready || (xcx_native_enemy_slot()==0 && slot0_anchor);
    if(xcx_native_enemy_slot()==0 && xcx_native_enemy_natural_enabled() && anchor_ready &&
       natural_ready_ms && now-natural_ready_ms>=2000){promote_next(c);natural_swap();}
    if(enemy.releasing && !enemy.dying){
        /* V181 swap: the game's own retirement request; natural_dead() then
           sees its cleanup and the LEFT path frees the slot. */
        if(now-enemy.releasing>30000){
            rt_log("native enemy: swap retirement of %llx not observed after 30 s; slot kept",(unsigned long long)enemy.id);
            enemy.releasing=0;enemy.release_requested=0;
        } else if(!enemy.release_requested && resolve(enemy.handle)==enemy.actor && byte_is(enemy.actor,0xb4,5)){
            (void)call1(c,MAIN(0x1ef7e0),enemy.actor);
            enemy.release_requested=1;
        }
    }
    if(xcx_native_enemy_slot()==0 && anchor_ready && !natural_ready_ms)natural_ready_ms=now?now:1;
    if(xcx_native_enemy_slot()==0 && xcx_native_enemy_natural_enabled() && now-natural_logged>=10000){
        natural_logged=now;
        /* The nearest living shared natural enemy now (players and tests). */
        uint64_t near_id=0;float near_d=0,from[3]={0};
        if(player_place(enemy.master,from))for(unsigned s=1;s<xcx_native_enemy_slots();s++){
            const struct EnemySlot *e=&enemies[s];float at[3];
            if(!e->pinned || !e->ready || e->dying || e->fault || resolve(e->handle)!=e->actor || !rd(e->actor+0x50,at,12))continue;
            float dx=at[0]-from[0],dz=at[2]-from[2],d=sqrtf(dx*dx+dz*dz);
            if(!near_id || d<near_d){near_id=e->id;near_d=d;}
        }
        /* The table of local placements: rows, of them waiting with a living actor, waiting with the
           actor gone, and promoted or marked gone. */
        unsigned waiting=0,lost=0,used=0;
        for(unsigned i=0;i<local_count;i++){
            if(locals[i].state)used++;else if(resolve(locals[i].handle)==locals[i].actor)waiting++;else lost++;}
        rt_log("native enemy: natural placements shared %u turned away %u queued %u free slots %u deaths %u nearest %llx distance %.0f; local table %u rows: %u waiting, %u waiting without actor, %u used",
            natural_shared,natural_turned,natural_count,natural_free(),natural_deaths,(unsigned long long)near_id,near_d,local_count,waiting,lost,used);
        /* V192 diagnostic: shared enemies within 150 m of the host player, by id
           (low 24 bits), position and distance; the guest logs its copies the
           same way ('copies near'). 60 reports at most. */
        static unsigned near_reports;
        if(near_reports<720){near_reports++;   /* V455: 720 reports (two hours), was 60 */
            char text[900];int n=0;text[0]=0;unsigned listed=0;
            for(unsigned s=1;s<xcx_native_enemy_slots();s++){
                const struct EnemySlot *e=&enemies[s];float at[3];
                if(!e->pinned || !e->ready || e->dying || resolve(e->handle)!=e->actor || !rd(e->actor+0x50,at,12))continue;
                float dx=at[0]-from[0],dz=at[2]-from[2],d=sqrtf(dx*dx+dz*dz);
                if(d>150.0f || n<0 || (size_t)n>=sizeof text-60)continue;
                n+=snprintf(text+n,sizeof text-(size_t)n," %llx@%.0f,%.0f,%.0f/%.0f",(unsigned long long)(e->id&0xffffffu),at[0],at[1],at[2],d);listed++;
            }
            rt_log("native enemy: shared near: player %.0f,%.0f,%.0f within 150 m %u:%s",from[0],from[1],from[2],listed,text);
            /* V455, read-only: beside it, how many living enemies within 150 m have no network object
               (seen since the last line; collected in unshared_census). */
            rt_log("native enemy: unshared near: ms %llu player %.0f,%.0f,%.0f within 150 m %u unshared, %u shared",
                (unsigned long long)plat_now_ms(),from[0],from[1],from[2],unshared_near_count,listed);
            unshared_near_count=0;
        }
    }
    if(!enemy.attempted) {
        if(!ready || !xcx_native_player_flow_ready()){(void)wait_gate("native player/session readiness");goto done;}
        if(!fresh(now,enemy.master_ms)){(void)wait_gate("positive own master callback");goto done;}
        if(enemy.area_class!=XCX_COOP_AREA_OBSERVED_OVERWORLD){(void)wait_gate("settled overworld area");goto done;}
        if(xcx_native_enemy_slot_natural())adopt_next(c);
        else if(session_test_enemy())spawn(c);
        else if(!slot0_anchor){slot0_anchor=1;rt_log("native enemy: slot 0 session anchor ready without the test enemy (natural sharing, passthrough)");}
    } else if(ready)publish(c);
done:
    atomic_flag_clear_explicit(&busy,memory_order_release);return quiet;
}
static void actor_one(Cpu *c,uint64_t actor,float dt) {
    if(!enemy.enabled || !enemy.initialized || enemy.retired || enemy.fault ||
       (actor!=enemy.master && actor!=enemy.actor) || !isfinite(dt) || dt<=0 ||
       atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return;
    if(!world(c)){
        /* Relaxed: leave a world reset to the controller tick. */
        if(!relaxed_enemy_rebind())fail("actor update owner or world changed");
        goto done;
    }
    uint64_t now=plat_now_ms();
    if(actor==enemy.master) {
        enemy.master_ms=now;
        enemy.area_class=xcx_coop_area_gate_step(&enemy.gate,now,enemy.master,enemy.master_handle,dt,1,&enemy.area);
    } else if(!enemy.retiring) {
        if(enemy.dying || natural_dead())goto done;   /* milestone 2: the controller tick follows the death */
        if(!enemy.pinned || !object_owned() || !actor_owned(0)){if(!(enemy.pinned && pass("own enemy update binding")))fail("own enemy update binding");goto done;}
        enemy.actor_ms=now;
        /* V353 (user's V352 session: the level 74 worm was promoted and adopted on
           the host, slot 4, and the guest took its object but never built a
           copy; the host log has no "OWN NATURAL ACTOR READY" line for it, so
           this game never ran the slot's publication and the object never got
           the HP the guest waits for). Ready used to need the component's
           active byte and the model's "started" bit 17, which an enemy that is
           hidden under ground does not show. An adopted enemy whose component
           is active is now ready after three seconds of its own updates also
           without that model bit; what was missing is logged either way. */
        if(!enemy.ready) {
            static uint64_t first_ms[XCX_NATIVE_ENEMY_SLOTS];static uint64_t first_id[XCX_NATIVE_ENEMY_SLOTS];static unsigned waits;
            unsigned slot=xcx_native_enemy_slot();
            if(slot<XCX_NATIVE_ENEMY_SLOTS) {
                if(first_id[slot]!=enemy.id){first_id[slot]=enemy.id;first_ms[slot]=now;}
                uint8_t component_active=0;(void)rd(enemy.component+0x60,&component_active,1);
                uint32_t model_flags=word(field(actor,0x1f0),0x18);
                if(now-first_ms[slot]>=3000 && !(component_active==1 && (model_flags&(1u<<17)))) {
                    if(waits<60){waits++;
                        rt_log("native enemy: own actor of slot %u id %llx handle %x not ready after %llu ms: component active byte %u, model flags %08x (bit 17 %s), actor flags %08x; %s",
                            slot,(unsigned long long)enemy.id,enemy.handle,(unsigned long long)(now-first_ms[slot]),component_active,model_flags,
                            (model_flags&(1u<<17))?"set":"clear",word(actor,0xd0),component_active==1?"taken as ready without the model bit":"left waiting");}
                    if(component_active==1) {
                        enemy.ready=1;rt_log("native enemy: OWN %sACTOR READY id %llx handle %x; original component active, model not started",
                            xcx_native_enemy_slot_natural()?"NATURAL ":"",(unsigned long long)enemy.id,enemy.handle);
                    } else first_ms[slot]=now;   /* next line in three seconds */
                }
            }
        }
        if(!enemy.ready && byte_is(enemy.component,0x60,1) && (word(field(actor,0x1f0),0x18)&(1u<<17))) {
            enemy.ready=1;rt_log("native enemy: OWN %sACTOR READY id %llx handle %x; original component active",
                xcx_native_enemy_slot_natural()?"NATURAL ":"",(unsigned long long)enemy.id,enemy.handle);
        }
        if(enemy.ready && now-enemy.last_log>=2000) {
            enemy.last_log=now;
            rt_log("native enemy: observed actor HP %d object HP %d handle %x publication %u; no remote damage application",
                (int32_t)word(enemy.battle,0x250),(int32_t)word(enemy.object,0x264),enemy.handle,enemy.publishing);
        }
    }
done:atomic_flag_clear_explicit(&busy,memory_order_release);
}
/* V181 read-only battle-state probe (V180 manual: after a kill the guest
   keeps its weapon out and red battle corners and gets no rewards screen,
   while the host's battle ends). For each of the two humans in the native
   party record (MAIN 0x1df58d0: +0xc, +0x20) it logs, on change: the actor's
   relationship counter (+0x2c0, +0x2c4) and flags (+0xd0, bit 23), its
   native AI owner (AI manager owner pool, vtable 0x1c25288) with its state
   (+0x2c), behaviour (+0x21c) and relationship list (rows +0x168 handle/kind,
   count +0x208, capacity 20; each row's actor data and HP), and the combat
   manager's participation/last-source words (+0x2e8/+0x2fc). Reads only. */
static uint64_t probe_ai(uint32_t handle){
    uint8_t ready;uint64_t q=field(MAIN(0x1d55620),0);
    if(!pointer(q) || !rd(MAIN(0x1dfc430),&ready,1) || !(ready&1) || (handle&0x80000000u))return 0;
    uint8_t index=0;if(!rd(q+0x21,&index,1))return 0;
    for(unsigned n=0;index && n<82;n++){
        uint64_t node=q+0x18+16*(uint64_t)index,owner=field(node,0);
        if(pointer(owner) && field(owner,0)==MAIN(0x1c25288)){
            uint32_t h=word(owner,8);
            if(!(h&0x80000000u) && !((h^handle)&0x7ffffu))return owner;
        }
        if(!rd(node+9,&index,1))return 0;
    }
    return 0;
}
static int probe_human(char *out,size_t size,uint32_t handle,uint64_t *key){
    uint64_t actor=resolve(handle),ai=probe_ai(handle);
    uint32_t flags=word(actor,0xd0),count=word(actor,0x2c0);uint8_t changed=0;
    if(actor)(void)rd(actor+0x2c4,&changed,1);
    uint64_t rows=ai?field(ai,0x208):0;
    int n=snprintf(out,size,"%08x actor %llx d0 %08x(f23 %u) rel %u/%u ai %llx state %u mode %u rows %llu [",
        handle,(unsigned long long)actor,flags,(flags>>23)&1,count,changed,(unsigned long long)ai,
        ai?word(ai,0x2c):0,ai?word(ai,0x21c):0,(unsigned long long)rows);
    *key=*key*1000003u^handle^((uint64_t)flags<<32)^count^((uint64_t)changed<<40)^ai^(rows<<48);
    if(ai)*key^=(uint64_t)word(ai,0x2c)<<8^(uint64_t)word(ai,0x21c)<<16;
    for(uint64_t i=0;i<rows && i<20 && n>0 && (size_t)n<size;i++){
        uint32_t h=word(ai,0x168+8*(unsigned)i),kind=word(ai,0x16c+8*(unsigned)i);
        uint64_t a=resolve(h);uint16_t data=0;int32_t hp=0;
        if(a){(void)rd(a+0x28c,&data,2);(void)rd(field(a,0x200)+0x250,&hp,4);}
        *key=*key*1000003u^h^((uint64_t)kind<<32)^((uint64_t)(a!=0)<<40)^((uint64_t)(hp>0)<<41);
        n+=snprintf(out+n,size-(size_t)n,"%s%08x/%u %s data %u hp %d",i?", ":"",h,kind,a?"live":"gone",data,hp);
    }
    if(n>0 && (size_t)n<size)n+=snprintf(out+n,size-(size_t)n,"]");
    return n;
}
void xcx_native_battle_probe(unsigned role){
    static uint64_t last_ms,last_key;static unsigned reports;
    uint64_t now=plat_now_ms();
    if(reports>=800 || now-last_ms<250)return;
    last_ms=now;
    unsigned char party[0x54];uint32_t local=0,remote=0;
    if(!rd(MAIN(0x1df58d0),party,sizeof party))return;
    memcpy(&local,party+0xc,4);memcpy(&remote,party+0xc+0x14*RS,4);
    char a[1024],b[1024];uint64_t key=role;
    (void)probe_human(a,sizeof a,local,&key);(void)probe_human(b,sizeof b,remote,&key);
    uint64_t combat=field(MAIN(0x1e0cc38),0);uint32_t part=word(combat,0x2e8),last=word(combat,0x2fc);
    key=key*1000003u^part^((uint64_t)last<<32);
    if(key==last_key)return;
    last_key=key;reports++;
    rt_log("native battle probe: role %u first %s | second %s | combat %llx participation %u last-source %08x",
        role,a,b,(unsigned long long)combat,part,last);
}
/* V202 diagnostic (V201 manual: the guest receives the boss's original action
   reservations, com_atk 42 included, through pre-dispatch, yet its copy plays
   no attack): the native AI owner of the shared enemy nearest the local player
   (host: its shared enemy; guest: its copy), sampled every session tick and
   logged on change - TypeAi +0xc, script +0x10, reserve +0x14..+0x20, state
   +0x2c, context +0x50, behaviour +0x21c. Read-only, 600 lines per game. */
uint32_t xcx_native_enemies_nearest_handle(void){
    float from[3];uint32_t best=0;float best_d=0;
    if(!enemy.master || !rd(enemy.master+0x50,from,12))return 0;
    for(unsigned s=1;s<xcx_native_enemy_slots();s++){
        const struct EnemySlot *e=&enemies[s];float at[3];
        if(!e->pinned || !e->ready || e->dying || e->fault || resolve(e->handle)!=e->actor || !rd(e->actor+0x50,at,12))continue;
        float dx=at[0]-from[0],dz=at[2]-from[2],d=dx*dx+dz*dz;
        if(!best || d<best_d){best=e->handle;best_d=d;}
    }
    return best;
}
void xcx_native_ai_watch(unsigned role,uint32_t handle){
    static unsigned reports;static uint32_t last[12];static uint32_t last_handle;
    if(reports>=600 || (role!=1 && role!=2))return;
    uint64_t ai=handle?probe_ai(handle):0;
    if(!ai)return;
    uint32_t now[12]={word(ai,0xc),word(ai,0x10),word(ai,0x14),word(ai,0x18),word(ai,0x1c),word(ai,0x20),
        word(ai,0x24),word(ai,0x2c),word(ai,0x50),word(ai,0x21c),word(ai,0x208),0};
    uint64_t actor=resolve(handle);uint16_t data=0;if(actor)(void)rd(actor+0x28c,&data,2);now[11]=data;
    if(handle==last_handle && !memcmp(now,last,sizeof now))return;
    last_handle=handle;memcpy(last,now,sizeof now);reports++;
    rt_log("native ai watch: role %u ms %llu handle %08x data %u ai %llx type-ai %u script %u reserve %u,%u,%u,%u +24 %u state %u context %u behaviour %u rows %u",
        role,(unsigned long long)plat_now_ms(),handle,now[11],(unsigned long long)ai,now[0],now[1],now[2],now[3],now[4],now[5],
        now[6],now[7],now[8],now[9],now[10]);
}
/* Milestone 1 step 2: selecting entry points. One slot behaves as before. */
static int handle_slot(uint32_t handle) {
    for(unsigned s=0;s<xcx_native_enemy_slots();s++)
        if(enemies[s].initialized && enemies[s].pinned && handle && enemies[s].handle==handle)return (int)s;
    return -1;
}
int xcx_native_enemies_combat_target(Cpu *c,uint32_t handle,
    XcxNativeEnemyCombatBinding *out,const char **why) {
    int s=handle_slot(handle);
    unsigned previous=xcx_native_enemy_slot_select(s<0?0u:(unsigned)s);
    int r=combat_target_one(c,handle,out,why);
    xcx_native_enemy_slot_select(previous);return r;
}
int xcx_native_enemies_publication_target(Cpu *c,uint64_t id,
    XcxNativeEnemyCombatBinding *out,const char **why) {
    unsigned slot=0;
    for(unsigned s=0;s<xcx_native_enemy_slots();s++)if(id && enemies[s].id==id)slot=s;
    unsigned previous=xcx_native_enemy_slot_select(slot);
    int r=publication_target_one(c,id,out,why);
    xcx_native_enemy_slot_select(previous);return r;
}
/* Release and engagement callers hold the enemy's AI owner in x19 (+8 is its
   generation-bearing handle). */
static int owner_slot(Cpu *c) {
    if(!c || !pointer(c->x[19]))return xcx_native_enemy_slots()<=1?0:-1;
    int s=handle_slot(word(c->x[19],8));
    return s<0 && xcx_native_enemy_slots()<=1?0:s;
}
int xcx_native_enemies_release_observe(Cpu *c) {
    int s=owner_slot(c);if(s<0)return 0;
    unsigned previous=xcx_native_enemy_slot_select((unsigned)s);
    int r=release_observe_one(c);
    xcx_native_enemy_slot_select(previous);return r;
}
int xcx_native_enemies_engagement(Cpu *c) {
    int s=owner_slot(c);if(s<0)return 0;
    unsigned previous=xcx_native_enemy_slot_select((unsigned)s);
    int r=engagement_one(c);
    xcx_native_enemy_slot_select(previous);return r;
}
int xcx_native_enemies_controller(Cpu *c,uint64_t controller,unsigned role,int ready,int closing) {
    int quiet=1;
    for(unsigned s=0;s<xcx_native_enemy_slots();s++) {
        unsigned previous=xcx_native_enemy_slot_select(s);
        if(!controller_one(c,controller,role,ready,closing))quiet=0;
        xcx_native_enemy_slot_select(previous);
    }
    return quiet;
}
/* V351, read-only (user's V350 session: a level 74 named enemy fought by the
   host was not on the guest's screen and is in none of the host's sharing
   lines): on the host, every enemy actor (type 5) that updates without a
   network object and with HP is named once, with whether the table of
   placements waiting to be shared holds it. */
static void unshared_census(uint64_t actor) {
    static uint32_t seen[256];static unsigned seen_count,reports;
    static int host=-1;   /* read once: this runs for every actor's update */
    if(host<0){const char *mode=cfg_get("XCX_NATIVE_ENEMIES");host=mode && !strcmp(mode,"spawn");}
    if(!host || !pointer(actor) || !byte_is(actor,0xb4,5) || field(actor,0x1c8))return;
    uint32_t handle=word(actor,0x130);uint64_t battle=field(actor,0x200);int32_t hp[2]={0,0};uint16_t data=0,level=0;float at[3]={0};
    if(!handle || !pointer(battle) || !rd(battle+0x250,hp,8) || hp[0]<=0)return;
    {   /* V455, read-only: living enemy actors without a network object within 150 m of the host
           player, collected between two "shared near" lines (printed there as "unshared near"). */
        float from[3],here[3];
        if(player_place(enemies[0].master,from) && rd(actor+0x50,here,12)) {
            float dx=here[0]-from[0],dz=here[2]-from[2];
            if(dx*dx+dz*dz<=150.0f*150.0f) {
                unsigned k=0;while(k<unshared_near_count && unshared_near[k]!=handle)k++;
                if(k==unshared_near_count && unshared_near_count<sizeof unshared_near/sizeof *unshared_near)unshared_near[unshared_near_count++]=handle;
            }
        }
    }
    if(reports>=200)return;
    for(unsigned i=0;i<seen_count;i++)if(seen[i]==handle)return;
    if(seen_count<256)seen[seen_count++]=handle;else return;
    (void)rd(actor+0x28c,&data,2);(void)rd(battle+0x3e3e,&level,2);(void)rd(actor+0x50,at,12);
    int listed=-1;for(unsigned i=0;i<local_count;i++)if(locals[i].actor==actor && locals[i].handle==handle)listed=(int)locals[i].state;
    reports++;
    rt_log("native enemy: unshared enemy actor %llx handle %x data %u level %u HP %d/%d at %.0f %.0f %.0f flags %08x: %s (table state %d; 0 waiting, 1 tried, 2 gone)",
        (unsigned long long)actor,handle,(unsigned)data,(unsigned)level,hp[0],hp[1],at[0],at[1],at[2],word(actor,0xd0),
        listed<0?"NOT in the table of placements waiting to be shared":"in the table",listed);
}
void xcx_native_enemies_actor(Cpu *c,uint64_t actor,float dt) {
    unshared_census(actor);
    for(unsigned s=0;s<xcx_native_enemy_slots();s++) {
        unsigned previous=xcx_native_enemy_slot_select(s);
        actor_one(c,actor,dt);
        xcx_native_enemy_slot_select(previous);
    }
}
