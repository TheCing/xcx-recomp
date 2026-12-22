#include "coop_native_skell.h"
#include "coop_native_presence.h"
#include "coop_native_player_packet.h"
#include "coop_native_player_flow.h"
#include "coop_native_player_binding.h"
#include "coop_native_players.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <math.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include "coop_native_player_flow.h"
#include "coop_native_companions.h"
#include "coop_native_party_slot.h"
/* V288: the party slot index the other game's player (and so its Skell)
   holds on this game; index 1 in every build up to V287. */
#define RS xcx_native_player_flow_slot()

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define SDK(x) (MOD_SDK_BASE+UINT64_C(x))
#define SKELL_VTABLE MAIN(0x1c553c8)
#define SKELL_TYPE_GLOBAL MAIN(0x1d869ca)
#define PARTY MAIN(0x1df58d0)

static int rd(uint64_t p,void *out,size_t n) {
    return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,out,n);
}
static uint64_t field(uint64_t p,unsigned off) {
    uint64_t v=0;if(p>=0x10000 && !(p&7) && p<RT_ADDRESS_LIMIT-0x10000)(void)rd(p+off,&v,8);return v;
}
static uint64_t resolve(uint32_t h) {
    uint8_t ready=0;uint32_t g=0;uint64_t actor=0;
    if(!(h&0x7ffffu) || !rd(MAIN(0x1df58c0),&ready,1) || !(ready&1))return 0;
    uint64_t p=MAIN(0x1dc1868)+(uint64_t)((h>>19)&0xfff)*0x18;
    if(h&0x80000000u)p+=0x1a028;
    if(!rd(p+0x20,&g,4) || g!=(h&0x7ffffu) || !rd(p+0x10,&actor,8))return 0;
    return actor;
}
static uint64_t call(Cpu *c,uint64_t fn,unsigned n,uint64_t a,uint64_t b,uint64_t x8) {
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

static struct {
    unsigned attempted,fault,updates,logged_wait,role;
    uint64_t object,control,id,actor,owner_thread;
    uint32_t handle;
    unsigned char *scratch;
} local;

static void fault(const char *why) {
    if(!local.fault)rt_log("native skell: local Skell object quarantined: %s; no retry",why);
    local.fault=1;
}
/* Party slot 0's Skell actor (party entry +4; 0x1f2728 reads it through
   0x174828): the generic actor class, actor type 4. */
static uint64_t own_skell(uint32_t *handle) {
    uint32_t h=0;uint8_t type=0;uint64_t a;
    if(!rd(PARTY+0x10,&h,4) || !(h&0x7ffffu) || !(a=resolve(h)) || field(a,0)!=MAIN(0x1c33200) ||
       !rd(a+0xb4,&type,1) || type!=4)return 0;
    *handle=h;return a;
}
static int registration(Cpu *c,uint64_t interface,unsigned role) {
    uint32_t h=0;uint64_t actor=own_skell(&h);
    if(!actor) {
        if(!local.logged_wait){local.logged_wait=1;
            rt_log("native skell: party slot 0 has no Skell actor yet; the local Skell object waits (party entry +4 = %08x)",h);}
        return 0;
    }
    float xyz[3],sine,cosine;
    if(!rd(actor+0x50,xyz,sizeof xyz) || !rd(actor+0x30,&sine,4) || !rd(actor+0x38,&cosine,4) ||
       !isfinite(xyz[0]) || !isfinite(xyz[1]) || !isfinite(xyz[2]) || !isfinite(sine) || !isfinite(cosine))return 0;
    uint16_t type=0;
    if(!rd(SKELL_TYPE_GLOBAL,&type,2) || !type || !rt_dispatch_lookup(MAIN(0x446770)) ||
       !rt_dispatch_lookup(MAIN(0x437af0))){fault("native Skell class not ready");return 0;}
    local.attempted=1;
    local.scratch=mem_kernel_alloc(0x80,16);
    if(!local.scratch){fault("descriptor allocation");return 0;}
    memset(local.scratch,0,0x80);
    /* Descriptor as 0x443ae0 reads it: +0/+4 scalars (zero, as in our
       type-3 registration), +8 party slot (0, the local master's), +0x10
       position, +0x20 angles, +0x30 u32 (zero), +0x34 = 1, +0x35 the
       "this Skell may fly" bit.
       V220 (V218 manual: the teammate's Skell showed no flight or driving
       animation and no boosters). Mission setup fills +0x35 with the
       original check 0x173ac4(local slot)&1 (0x16c23c..0x16c250: the frame's
       FlgSky column, else story flag 0x8a10). 0x4380b8 stores it in the
       object (+0x619), which travels with the Skell record; the other game's
       builder reads it back (0x123fe0, interface +0x130) and hands it to the
       creation (0xf4a64: slot accessor +0x13), and 0xfb888 gives a remote
       Skell actor's movement part exactly this value (+0x3d14 by 0x1cfd34)
       where a local Skell computes it itself. Left at zero, as before V220,
       every teammate's Skell was created unable to fly. The same original
       check fills it here, for the local master's slot 0. */
    memcpy(local.scratch+0x10,xyz,12);
    float angles[2]={atan2f(sine,cosine),0};memcpy(local.scratch+0x20,angles,8);
    local.scratch[0x34]=1;
    unsigned may_fly_known=rt_dispatch_lookup(MAIN(0x173ac4))!=NULL;
    unsigned may_fly=may_fly_known?(unsigned)(call(c,MAIN(0x173ac4),1,0,0,0)&1):0;
    local.scratch[0x35]=(uint8_t)may_fly;
    uint64_t output=(uint64_t)(uintptr_t)(local.scratch+0x60);
    (void)call(c,MAIN(0x446770),2,interface,(uint64_t)(uintptr_t)local.scratch,output);
    uint64_t object=field(output,0),control=field(output,8),record=0;uint16_t record_type=0;int8_t slot=-1;uint8_t mine=0;
    if(!object || object!=control+0x20 || field(object,0)!=SKELL_VTABLE || field(object,8)!=object ||
       field(object,0x10)!=control || field(object,0x28)!=role || !rd(object+0x30,&mine,1) || mine!=1 ||
       !rd(object+0x1d8,&slot,1) || slot || !(record=field(object,0x38)) || !rd(record+8,&record_type,2) ||
       record_type!=type) {
        rt_log("native skell: registration result object %llx control %llx vt %llx peer %llx local %u slot %d record %llx type %u (class %u)",
            (unsigned long long)object,(unsigned long long)control,(unsigned long long)field(object,0),
            (unsigned long long)field(object,0x28),mine,(int)slot,(unsigned long long)record,record_type,type);
        fault("native Skell registration result");return 0;
    }
    if(call(c,MAIN(0x1732d30),1,control,0,0)!=control){fault("native Skell strong pin");return 0;}
    (void)call(c,SDK(0x5b79f0),1,control,0,0);
    local.object=object;local.control=control;local.id=field(object,0x20);local.actor=actor;local.handle=h;
    local.owner_thread=plat_thread_id();local.role=role;
    xcx_native_opaque_add(local.id);
    uint8_t stored_flag=255;(void)rd(object+0x619,&stored_flag,1);
    rt_log("native skell: registered local Skell object %llx (type %u) object %llx control %llx for Skell actor %llx handle %08x at %.1f,%.1f,%.1f; may fly %u (original check 0x173ac4 %s; object +0x619 = %u)",
        (unsigned long long)local.id,type,(unsigned long long)object,(unsigned long long)control,
        (unsigned long long)actor,h,xyz[0],xyz[1],xyz[2],may_fly,may_fly_known?"called":"not available",stored_flag);
    return 1;
}
/* V210 (V209 manual: the remote Skell object arrived and was mapped to slot 1
   on both games, but nothing changed in the world: its post-read revision
   stayed 0, so 0x438580 never posts). The receiver's consumer is the Skell
   object's own update (+0x40, 0x437af0): for a received object (+0x30 = 0,
   3b007c) it publishes nothing (vtable +0x60 is 0x3b00f4, an empty return)
   and posts creation event 0x4a for type 5 with the replicated state +0x64
   (selector 1 when flag bit 3 of +0x66 is set) whenever it differs from the
   last posted +0x1bb0, plus a second channel +0x1bb4/+0x1bb8 (0x437c1c..
   0x437d30). The mission's per-frame typed-object pass runs that update for
   every object; it posts only while the online interface's events byte +0x21
   is set (interface +0x30 = 0x45546c), which the mission sets and this
   adapter keeps clear (coop_native_players.c publication_owner). So the
   receiver runs each pinned remote Skell object's own update once per tick
   with +0x21 set for that call only, as the mission pass would. */
static struct { uint64_t object,control,id; uint16_t state,flags; uint32_t posted,second,second_posted; unsigned reports,recreate;
    uint32_t leftover;uint64_t leftover_ms;unsigned held;
    unsigned reads;         /* V313 diagnostic: post-reads of this object */
    unsigned mapped_slot;   /* V311: this game's party slot the object was mapped to (0 = not yet) */
    int sender_slot,sender_known;                    /* V332: the party slot the object has on its owner's game */
    uint64_t mismatch_ms,reconcile_next;unsigned reconciles;uint8_t reconcile_wanted;   /* V332: riding_reconcile */
    unsigned parked_updates,parked_calls;uint32_t parked_handle;   /* V433: a ridden Skell that stays in the parked animation */
    uint8_t wreck,wreck_known;   /* diagnostic: the wreck state last read in the record the object carries */
    } remote[4];            /* V311: the other player's Skell and one per companion of its party */
static unsigned remote_count;
/* V458 (user's V457 session native-manual-v457-recording-20261127-223645515-43836:
   "guest is seeing host's Skell walking in the air instead of seeing flight
   animations"). The host fast travelled and jumped about a second after it
   arrived. The guest's log: `event 10` of the host's Skell 1327407d35822 arrived
   at ms 188903853, `Skell 00000000` for its slot at that moment, the copy
   a3800471 was created after it, and its handler then got the flight events
   0x29 without ever having had the jump: the copy played 0, 6, 10, 8, 9 (ground)
   while the owner played 46, 63, 65, 38, 39, 31 (flight). The original receiver
   of an event record looks the record's id up and drops the record when no
   actor answers (0x441408); in a mission every Skell stands before anybody can
   fly. Here a copy is built again after each world reset (V212, V221).
   As for an enemy's battle start (V266, coop_native_enemy_receive.c): the event
   records that arrive for a received Skell while this game has no actor for it
   are kept in their order, and when the copy stands (its actor holds the object
   and its motion part is ready, the handlers' own test 0x1f8068) they are
   posted to it with the original's own call 0x1f07dc(actor, {event, movement,
   parameter}), as 0x441414..0x441434 does. Nothing else is posted; a copy that
   exists gets its records from the original as before. Written on the receive
   thread, read on the game thread. native_skell_missed_events = original keeps
   nothing. */
enum { MISSED_EVENTS=48 };
static struct { uint64_t id,parameter;uint16_t event,movement; } missed[MISSED_EVENTS];
static unsigned missed_count,missed_dropped;
static _Atomic unsigned copy_stands[4];       /* per remote[]: 1 while this game has the actor of that Skell object */
static atomic_flag missed_busy=ATOMIC_FLAG_INIT;
static void missed_lock(void){while(atomic_flag_test_and_set_explicit(&missed_busy,memory_order_acquire)){}}
static void missed_unlock(void){atomic_flag_clear_explicit(&missed_busy,memory_order_release);}
static int missed_enabled(void) {
    static int on=-1;
    if(on<0){const char *v=cfg_get("XCX_NATIVE_SKELL_MISSED_EVENTS");on=!(v && !strcmp(v,"original"));
        rt_log("native skell: event records that arrive for a received Skell while its copy is being built: %s (native_skell_missed_events)",
            on?"kept and posted to the copy with the original 0x1f07dc when it stands":"dropped as the original does");}
    return on;
}
void xcx_native_skell_event_record(uint64_t id,uint16_t event,uint16_t movement,uint64_t parameter) {
    if(!id || !missed_enabled())return;
    unsigned i=0;
    while(i<remote_count && i<4 && remote[i].id!=id)i++;
    if(i>=remote_count || i>=4 || atomic_load_explicit(&copy_stands[i],memory_order_relaxed))return;
    missed_lock();
    if(missed_count<MISSED_EVENTS){missed[missed_count].id=id;missed[missed_count].event=event;missed[missed_count].movement=movement;missed[missed_count].parameter=parameter;missed_count++;}
    else missed_dropped++;
    missed_unlock();
}
static void missed_post(Cpu *c,unsigned i,uint64_t object) {
    if(i>=4)return;
    unsigned slot=remote[i].mapped_slot;uint32_t handle=0;
    uint64_t actor=slot && rd(PARTY+0x10+0x14*slot,&handle,4) && handle?resolve(handle):0;
    int here=actor && field(actor,0x1c8)==object;
    atomic_store_explicit(&copy_stands[i],here?1u:0u,memory_order_relaxed);
    if(!here || !missed_count || !rt_dispatch_lookup(MAIN(0x1f07dc)))return;
    uint64_t part=field(actor,0x1f8),child=part?field(part,0x20):0;uint8_t active=0;
    if(!child || !rd(child+0x20,&active,1) || !active)return;        /* 0x1f8068: the motion part is not ready yet */
    static _Alignas(16) unsigned char record[0x20];
    unsigned posted=0;uint16_t first=0,last_event=0;
    for(;;) {
        uint64_t parameter=0;uint16_t event=0,movement=0;int found=0;
        missed_lock();
        for(unsigned k=0;k<missed_count;k++)if(missed[k].id==remote[i].id) {
            event=missed[k].event;movement=missed[k].movement;parameter=missed[k].parameter;found=1;
            memmove(&missed[k],&missed[k+1],(missed_count-k-1)*sizeof missed[0]);missed_count--;
            break;
        }
        missed_unlock();
        if(!found)break;
        memset(record,0,sizeof record);
        uint32_t e=event;memcpy(record,&e,4);memcpy(record+4,&movement,2);memcpy(record+8,&parameter,8);
        (void)call(c,MAIN(0x1f07dc),2,actor,(uint64_t)(uintptr_t)record,0);
        if(!posted)first=event;
        last_event=event;posted++;
    }
    if(posted) {
        static unsigned reports;
        if(reports<64){reports++;
            rt_log("native skell: party slot %u (Skell object %llx): %u event record(s) that arrived while its copy was being built are posted to the copy %08x with the original call 0x1f07dc, in their order (first event %x, last %x); %u could not be kept so far",
                slot,(unsigned long long)remote[i].id,posted,handle,(unsigned)first,(unsigned)last_event,missed_dropped);}
    }
}
/* V212 (V211 manual + census: the original creation event made the remote
   player's Skell actor for party slot 1, holder = the remote Skell object,
   and set party entry 1 +4 to it; the borrowed companion's Skell stayed in
   the world with no party entry naming it - the left Skell the user still
   saw). The companion's Skell is displaced by our slot borrowing, not by
   the original game, so once the original Skell for slot 1 exists the
   displaced one gets the same ordinary retirement request (0x1ef7e0) the
   slot module uses for the companion. Only a Skell actor (actor type 4,
   party slot 1, no holder, no remote flag) that no party entry names. */
static unsigned displaced_done;
static void retire_displaced(Cpu *c,uint64_t remote_object) {
    if(displaced_done>=2)return;
    uint32_t current=0;if(!rd(PARTY+0x10+0x14,&current,4))return;
    uint64_t now=resolve(current);
    if(!now || field(now,0x1c8)!=remote_object)return;   /* the original remote Skell holds slot 1 */
    uint32_t named[8];for(unsigned i=0;i<4;i++){named[2*i]=0;named[2*i+1]=0;
        (void)rd(PARTY+0xc+0x14*i,&named[2*i],4);(void)rd(PARTY+0x10+0x14*i,&named[2*i+1],4);}
    for(unsigned table=0;table<2;table++)for(unsigned i=0;i<4096;i++) {
        uint64_t p=MAIN(0x1dc1868)+(uint64_t)i*0x18+(table?0x1a028:0),actor=0;uint32_t self=0,flags=0;uint8_t type=0;uint16_t slot=0;
        if(!rd(p+0x10,&actor,8) || !actor || field(actor,0)!=MAIN(0x1c33200) || !rd(actor+0xb4,&type,1) || type!=4 ||
           !rd(actor+0x130,&self,4) || resolve(self)!=actor || !rd(actor+0x28e,&slot,2) || slot!=RS ||
           field(actor,0x1c8) || field(actor,0x1d0) || !rd(actor+0xd0,&flags,4) || (flags&((1u<<6)|(1u<<16))))continue;
        int is_named=0;for(unsigned k=0;k<8;k++)if(named[k]==self)is_named=1;
        if(is_named)continue;
        displaced_done++;
        rt_log("native skell: displaced companion Skell %08x (slot 1, no party entry; party slot 1 now holds the original remote Skell %08x): ordinary retirement requested (0x1ef7e0)",
            self,current);
        (void)call(c,MAIN(0x1ef7e0),1,actor,0,0);
        return;
    }
}
/* V225 (V221 and V222 manual: after a fast travel while both ride, each game
   shows the teammate's character standing on the ground and the teammate's
   Skell parked, until both get out and board again).

   The original keeps "on foot or riding" per party slot in the selector byte
   of the slot's party entry (+0xa; 0 = the Skell is the active body), and
   one function applies it to the slot's two actors: 0x111d68(slot, .., 0). It
   shows or hides the character, switches it with 0xf94f8 (mode 2 = riding),
   switches the Skell with 0xfc040 and hands the world object the controlled
   actor (0x1e1fc4). The original world setup calls it for every slot right
   after it has created the slot's actor (0x1239f0, 0x123ab8, and 0x124828 /
   0x1248a0 / 0x1249ac / 0x124ab4 for slots 0 to 3), and every original change
   of a slot's selector is the pair 0x1753ec(slot, value); 0x111d68(slot, ..).

   Between games the selector travels only with the boarding and dismount
   action records. A world reset rebuilds the party entry of our borrowed
   slot from this game's own save (the companion, on foot), and the teammate
   sends no boarding record after a warp, because it never got out. A mission
   has no world reset, so the original has nothing to carry the value across
   one. The adapter therefore keeps the one value the reset loses: the
   selector the slot had while it held the teammate's Skell. When that was
   "riding", it is written back with the original setter and applied with the
   original function, once, after both of the teammate's actors exist again
   and have started. Nothing else about the pose is ours. */
static unsigned world_resets;   /* counted by world_reset_check() below */
static uint64_t call3(Cpu *c,uint64_t fn,uint64_t a,uint64_t b,uint64_t d) {
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    uint64_t result=rt_call(c,fn,3,a,b,d);*c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return result;
}
/* V271 (user's V270 session native-manual-v270-boss-20261123-184336206-9252:
   both saves start with the player in its Skell, nobody travelled, and each
   game showed the other's Skell kneeling while it slid about; census: the
   teammate's Skell flags 10000047, party slot 1 selector 1, where the
   sessions with a world reset end at 1000004f and selector 0). The riding
   state of the other player reaches a game through the boarding record, and
   a player who already rides when the session starts never sends one. The
   restore below ran only after a world reset. It is now also owed once at
   session start (pending from the beginning): the same original calls, and
   only when the other game reports its player riding. */
static struct { uint8_t riding,pending;uint64_t since,next;unsigned waits,attempts; } slot_riding={.pending=1};
/* V261 (user's V260 session: the guest rode once, both went through the
   Barracks, and after every later world reset the host hid the guest's
   character as a pilot although the guest was on foot). The restore used to
   follow this game's own party selector from before the reset, which after
   the first restore is the value the restore itself wrote, and which nothing
   clears when the other game's reset ends on foot. It now follows what the
   other game reports about its own player. */
static _Atomic unsigned teammate_riding;   /* 0 unknown, 1 on foot, 2 riding */
void xcx_native_skell_teammate_riding(int riding) {atomic_store_explicit(&teammate_riding,riding?2u:1u,memory_order_relaxed);}
static _Atomic unsigned teammate_riding_slots;   /* V332: bit 0 set once reported; bits 1 to 3 = the other game's slots that ride */
/* V456 (user's V455 session native-manual-v455-recording-20261127-215842857-34372:
   the host's save loads riding, its Skell in the air at 3150.7 119.7 -3268.7, and the
   guest's join travel went to 2952.47 137.62 -3502.58, 306 m away, where the host's
   character had boarded). While a player rides, the original leaves its character's
   actor and the position in its player object at the place of the boarding; the
   body that moves is the Skell, whose object carries the position (+0xe8). Where
   the other player is: 1 = it reports on foot (its character's actor is the place),
   2 = it reports riding and the position of its Skell object is in xyz, 0 = its
   report or its Skell object has not arrived yet. */
int xcx_native_skell_teammate_place(float xyz[3]) {
    unsigned r=atomic_load_explicit(&teammate_riding,memory_order_relaxed);
    if(r==1)return 1;
    if(r!=2)return 0;
    for(unsigned i=0;i<remote_count;i++) {
        float at[3];
        if(!remote[i].object || !remote[i].sender_known || remote[i].sender_slot!=0 || !rd(remote[i].object+0xe8,at,12))continue;
        if(!isfinite(at[0]) || !isfinite(at[1]) || !isfinite(at[2]) || (at[0]==0.0f && at[1]==0.0f && at[2]==0.0f))return 0;
        memcpy(xyz,at,12);return 2;
    }
    return 0;
}
/* V456: where this game's own player is: its Skell's actor while party slot 0 rides
   (selector 0 and a Skell actor), else 0 and the caller uses the character. */
int xcx_native_skell_own_place(float xyz[3]) {
    uint32_t handle=0;uint8_t selector=1;
    if(!rd(PARTY+0x10,&handle,4) || !rd(PARTY+0x16,&selector,1) || selector || !handle)return 0;
    uint64_t actor=resolve(handle);
    return actor && rd(actor+0x50,xyz,12) && isfinite(xyz[0]) && isfinite(xyz[1]) && isfinite(xyz[2]);
}
void xcx_native_skell_teammate_riding_slots(unsigned mask) {atomic_store_explicit(&teammate_riding_slots,(mask&0xeu)|1u,memory_order_relaxed);}
/* V392: what the other game reports for one of its party slots 1 to 3: 1 rides, 0 on foot, -1 not reported yet. */
int xcx_native_skell_owner_slot_rides(int sender_slot) {
    unsigned m=atomic_load_explicit(&teammate_riding_slots,memory_order_relaxed);
    if(!(m&1u) || sender_slot<1 || sender_slot>3)return -1;
    return !!(m&(1u<<sender_slot));
}
static int actor_started(uint64_t actor) {
    uint64_t model=field(actor,0x1f0);uint32_t model_flags=0;
    return model && rd(model+0x18,&model_flags,4) && (model_flags&(1u<<17));
}
/* V228: the readiness test the original slot function itself applies before
   it switches an actor (0x1f8168 / 0x1f8068 on the actor's part +0x1f8: no
   loader at +0x20, or the loader's byte +0x20 set). 0x111d68 skips an actor
   that fails it and reports nothing. */
static int actor_loaded(uint64_t actor,uint64_t *part_out,uint64_t *loader_out,uint8_t *done_out) {
    uint64_t part=field(actor,0x1f8),loader=part?field(part,0x20):0;uint8_t done=0;
    if(loader)(void)rd(loader+0x20,&done,1);
    if(part_out)*part_out=part;
    if(loader_out)*loader_out=loader;
    if(done_out)*done_out=done;
    return part && (!loader || done);
}
/* V332 (user's V330 session native-manual-v330-companions-20261125-100311782-62932:
   after a fast travel the host's party boarded, the boarding records, event
   0x3d for the player, both followers and their three Skells, reached the
   guest and were applied, phases 2 and 3 in its record tally, while the
   guest was still building the three received Skells one after another;
   all three stayed at selector 1, flags 10000047, to the end: kneeling
   Skells that slid about, and characters hidden or running beside them).
   The original carries "rides or not" between games only in the boarding
   and dismount records, and in a mission every Skell exists before anyone
   can board. Here a copy can be built after its record has passed (a world
   reset, the order of received Skells), and the one-time restore below
   decides once and only for the other player. Each game therefore reports,
   as state in the transport heartbeat, which of its party slots ride
   (coop_native_world_follow.c), and when a received Skell's slot here has
   disagreed with its owner's report for two seconds while both of the
   slot's actors exist and are loaded, the slot's selector is written with
   the original setter and applied with the original slot function, the
   pair every original selector change makes (0x1753ec; 0x111d68(slot,1,0)).
   Two seconds leave the original record its turn; a slot that agrees is
   never touched. */
static int remote_built(Cpu *c,unsigned i);
static uint64_t call4(Cpu *c,uint64_t fn,uint64_t a,uint64_t b,uint64_t d,uint64_t e);
static void riding_reconcile(Cpu *c,unsigned i,uint64_t object) {
    unsigned slot=remote[i].mapped_slot;uint32_t character=0,skell=0;uint8_t selector=1,ptype=0;
    {   /* V333, read-only: where the comparison stands, every 3 s per received Skell. */
        static uint64_t diag_ms[4];static unsigned diag_count;uint64_t t=plat_now_ms();
        if(i<4 && t-diag_ms[i]>=3000 && diag_count<6000){diag_ms[i]=t;diag_count++;   /* V455: 6000 lines, was 160 */
            uint32_t ch=0,sk=0,f1=0,f2=0;uint8_t sel=255,ty=0;
            if(slot){(void)rd(PARTY+0xc+0x14*slot,&ch,4);(void)rd(PARTY+0x10+0x14*slot,&sk,4);(void)rd(PARTY+0xc+0x14*slot+0xa,&sel,1);}
            uint64_t a1=resolve(ch),a2=resolve(sk);if(a1){(void)rd(a1+0xd0,&f1,4);(void)rd(a1+0xb4,&ty,1);}if(a2)(void)rd(a2+0xd0,&f2,4);
            rt_log("native skell: riding compare remote %u: slot here %u owner slot %d known %d recreate %u; reports player %u slots %x; character %08x type %u flags %08x loaded %d; Skell %08x flags %08x loaded %d holds object %d; selector %u; mismatch since %llu attempts %u",
                i,slot,remote[i].sender_slot,remote[i].sender_known,remote[i].recreate,atomic_load(&teammate_riding),atomic_load(&teammate_riding_slots),
                ch,ty,f1,a1?actor_loaded(a1,NULL,NULL,NULL):-1,sk,f2,a2?actor_loaded(a2,NULL,NULL,NULL):-1,a2?field(a2,0x1c8)==object:-1,sel,
                (unsigned long long)remote[i].mismatch_ms,remote[i].reconciles);}
    }
    if(!slot || !remote[i].sender_known)return;
    int wanted;
    if(remote[i].sender_slot==0) {
        unsigned r=atomic_load_explicit(&teammate_riding,memory_order_relaxed);
        if(!r)return;
        wanted=r==2;
    } else {
        unsigned m=atomic_load_explicit(&teammate_riding_slots,memory_order_relaxed);
        if(!(m&1u) || remote[i].sender_slot<1 || remote[i].sender_slot>3)return;
        wanted=!!(m&(1u<<remote[i].sender_slot));
    }
    if(!rd(PARTY+0xc+0x14*slot,&character,4) || !rd(PARTY+0x10+0x14*slot,&skell,4) || !rd(PARTY+0xc+0x14*slot+0xa,&selector,1))return;
    uint64_t s=resolve(skell),p=resolve(character),now=plat_now_ms();
    uint32_t sf=0,pf=0;
    /* V432 (user's V431 session native-manual-v431-skell-f12-20261126-170913881-
       38904, guest log after its world reset 4, the host's game over: "party
       slot 1 was riding before it", the host came back on foot, its Skell's
       creation event was "requested again" and no Skell actor came, "Skell
       00000000 ... reads 0", and the two followers' Skells were "not in the
       shared world"; the user saw the host and both followers move with stiff
       bodies). The on-foot state of a character does not need its Skell: with
       the owner on foot and no Skell actor in the slot, or one still to be
       created, only the character is compared and set, by the same pair. A
       Skell that is created later is set up by its own restore. */
    int no_skell=!wanted && p && (!s || remote[i].recreate || field(s,0x1c8)!=object);
    if(remote[i].recreate && !no_skell)return;
    if(no_skell) {
        if(!rd(p+0xd0,&pf,4) || !rd(p+0xb4,&ptype,1) || ptype!=2 || (pf&(1u<<16))){remote[i].mismatch_ms=0;return;}
        s=0;
    } else
    if(!s || !p || field(s,0x1c8)!=object || !rd(s+0xd0,&sf,4) || !rd(p+0xd0,&pf,4) || !rd(p+0xb4,&ptype,1) || ptype!=2 ||
       (sf&(1u<<16)) || (pf&(1u<<16)) ||
       /* V343: a Skell that is not built yet still gets the early pair below (the restore's own condition, V229) */
       (!remote_built(c,i) && !(wanted && actor_loaded(s,NULL,NULL,NULL) && actor_loaded(p,NULL,NULL,NULL)))){remote[i].mismatch_ms=0;return;}   /* V334: the Skell is built (V333: a parked Skell never counts as "loaded"); 0x111d68 skips an actor that is not ready and the pair is repeated */
    /* V455 (user's V454 session native-manual-v454-recording-20261127-200333992-17592,
       guest log after its world reset 3, the second fast travel with the host
       riding: selector 0, the host's Skell copy came up with flags 1000004f,
       "loaded 1", and the host's character kept flags 10000047 and the standing
       animation 173; "mismatch since 0"; the user saw the host's body stand on
       the ground beside its Skell). "Selector 0 and the Skell active" is not the
       whole ridden state: a boarding also puts the pilot aboard (0x1ab580 on a
       copy, the slot function 0x111d68 at a world setup), after which the
       pilot's actor flags have bit 0 clear (every riding copy in the sessions
       of V433, V447 and this one: 10000046; after reset 2 of this session the
       pair took it from 10000047 to 10000046). The comparison asks for that
       too, so a Skell that comes up active by itself with its pilot still
       standing gets the boarding routines below like any missed boarding. */
    int rides=!no_skell && !selector && (sf&8u) && !(pf&1u);
    /* V429 (user's V428 session native-manual-v428-skell-f12-20261126-152536214-
       4144, guest log after its world reset 2: "reports player 1", the host on
       foot, and here selector 0 with the Skell parked, flags 10000047, and the
       character without the active-body bit, flags 10000047, part object not
       enabled, "mismatch since 0"; the user saw the host's body slide stiffly
       until the host boarded and got out). "Not ridden" alone is not the
       on-foot state: on foot the selector names the character and the
       character carries the active-body bit (every working copy: selector 1,
       flags 1000004f). The comparison asks for that, so the on-foot pair
       below runs for this state too. */
    int on_foot=selector && (pf&8u);
    if(wanted?rides:on_foot) {
        remote[i].mismatch_ms=0;remote[i].reconciles=0;
        /* V433 (user's V432 session native-manual-v432-skell-f12-20261126-180430029-
           37600, guest log: the host boarded, its followers with it; party slot 3:
           selector 0, Skell 88d8011c flags 1000004f, part object enabled, and
           animation 44, the parked pose, in all 18 two-second samples, while the
           other two Skells read 0; the user saw that Skell kneel and slide). The
           selector and the ridden bit are right and the Skell never got its
           part of a boarding, which event 0x3d gives it on a copy: its common
           handler 0x196400 wakes it at 0x196d2c and hands its part the boarding
           request (V408, shown on the host's Skell in this session, log line
           3732). A ridden Skell that has read the parked animation 0x2c for 120
           updates in a row is given that event once, and again after 120 more,
           three times at most per Skell actor. */
        if(wanted && s) {
            uint64_t skell_part=field(s,0x1f8),skell_component=field(s,0x1e0);
            unsigned animation=skell_part && rt_dispatch_lookup(MAIN(0x1f81a0))?(unsigned)(call(c,MAIN(0x1f81a0),1,skell_part,0,0)&0xffff):0xffff;
            if(remote[i].parked_handle!=skell){remote[i].parked_handle=skell;remote[i].parked_updates=0;remote[i].parked_calls=0;}
            if(animation!=0x2c)remote[i].parked_updates=0;
            else if(++remote[i].parked_updates>=120 && remote[i].parked_calls<3 && skell_component &&
                    field(field(skell_component,0),0xe0)==MAIN(0x196400) && rt_dispatch_lookup(MAIN(0x196400))) {
                static _Alignas(16) unsigned char parked_event[0x20];
                memset(parked_event,0,sizeof parked_event);
                uint32_t id=0x3d;uint16_t movement=(uint16_t)animation;
                memcpy(parked_event,&id,4);memcpy(parked_event+4,&movement,2);
                (void)call(c,MAIN(0x196400),2,skell_component,(uint64_t)(uintptr_t)parked_event,0);
                remote[i].parked_updates=0;remote[i].parked_calls++;
                unsigned after=(unsigned)(call(c,MAIN(0x1f81a0),1,skell_part,0,0)&0xffff);
                rt_log("native skell: party slot %u (the other game's slot %d): its ridden Skell %08x stayed in the parked animation 44 for 120 updates; the Skell's handler 0x196400 with event 0x3d, call %u: animation %u -> %u",
                    slot,remote[i].sender_slot,skell,remote[i].parked_calls,animation,after);
            }
        }
        return;
    }
    if(remote[i].reconcile_wanted!=(uint8_t)wanted){remote[i].reconcile_wanted=(uint8_t)wanted;remote[i].mismatch_ms=0;remote[i].reconciles=0;}
    /* V342 (user's V335 session and run native-auto-v341-20261125-113356: after
       a fast travel the followers' Skells were switched by the direct call
       below, ridden bit set, and still knelt on the guest's screen, while
       the other player's Skell, switched by the one-time restore, stood).
       The restore calls the pair as the original world setup does, right
       after the Skell is created and before its part has a request that
       is not done (V229); the direct switch sets the mode and not the
       pose. While both actors are in that state and the owner reports
       riding, the pair is therefore made at once, without the two seconds
       that wait for a boarding record. */
    int early=wanted && s && actor_loaded(s,NULL,NULL,NULL) && actor_loaded(p,NULL,NULL,NULL);
    if(!remote[i].mismatch_ms){remote[i].mismatch_ms=now;remote[i].reconcile_next=early?now:now+2000;if(!early)return;}
    if(now<remote[i].reconcile_next || remote[i].reconciles>=40)return;
    if(!rt_dispatch_lookup(MAIN(0x1753ec)) || !rt_dispatch_lookup(MAIN(0x111d68)))return;
    remote[i].reconciles++;remote[i].reconcile_next=now+500;
    /* V406 (user's V396 session native-manual-v396-skell-f12-20261126-
       082548044-24632: a Skell slid about at the start until its rider got
       out and in; host log line 2344: this late path, "pair and the direct
       Skell switch", for the guest's Skell). The pair and the direct switch
       set the selector and the ridden bit and leave the pose, as V342 noted.
       What a boarding record does on a copy is one original routine: event
       0x3d reaches the pilot character's action component, whose common
       handler 0x1a8ab0 (vtable +0xe0) calls 0x1ab580(component) for it
       (0x1a9c48): it hides the pilot, sets its riding mode (0x1f0604),
       writes the selector (0x1753ec(slot, 0)), seats the pilot in the Skell
       (0x1af100) and hands over the controlled actor (0x1e1fc4), with its
       own branch for a network copy (actor flag bit 6). When the owner
       reports riding and the record has passed (two seconds of mismatch, or
       a copy built after it), that routine is called for the slot's pilot,
       instead of the pair and the direct switch. The early pair (both
       actors without an unfinished request, the world setup's own moment)
       and the on-foot direction are unchanged. */
    if(wanted && !early) {
        /* V408 (run native-auto-v407-20261126-105530: 0x1ab580 made the pilot
           a hidden pilot and set the selector, and the Skell stayed parked,
           flags 10000047, its action part's object not enabled, through 30
           calls; user's V396 session: after the pair and the direct switch
           the Skell had the ridden bit and its part object was still not
           enabled, host log line 2347, and after a real dismount and
           boarding it was, line 3692). The Skell has its own part of a
           boarding: event 0x3d reaches the Skell's action component too
           (registry section 5: 3d under a driven Skell's id), whose common
           handler 0x196400 (vtable +0xe0) wakes the parked Skell at
           0x196d2c (state 6 by 0x1939dc, the model's 0x18e9f0(model, 0),
           0x1ee270(actor, 1)) and hands its part the boarding request. The
           pair and the direct switch never ran that, so the Skell kept the
           parked pose and slid. For a missed boarding the Skell's handler
           is given the event the record would have brought: id 0x3d, the
           Skell's current animation number as the record's movement field
           (a parked Skell reports 0x2c there), parameter 0 as on a network
           copy. Then the pair below applies the selector to both actors as
           after every original selector change. */
        uint64_t component=field(p,0x1e0),skell_component=field(s,0x1e0),skell_part=field(s,0x1f8);
        if(component && field(field(component,0),0xe0)==MAIN(0x1a8ab0) && rt_dispatch_lookup(MAIN(0x1ab580))) {
            uint8_t enabled_before=0,enabled_after=0;uint64_t po=skell_part?field(skell_part,0x20):0;
            if(po)(void)rd(po+0x20,&enabled_before,1);
            (void)call(c,MAIN(0x1ab580),1,component,0,0);
            int woke=0;
            if(!enabled_before && skell_component && field(field(skell_component,0),0xe0)==MAIN(0x196400) && rt_dispatch_lookup(MAIN(0x196400)) && rt_dispatch_lookup(MAIN(0x1f81a0))) {
                static _Alignas(16) unsigned char event[0x20];
                memset(event,0,sizeof event);
                uint32_t id=0x3d;uint16_t movement=(uint16_t)call(c,MAIN(0x1f81a0),1,skell_part,0,0);
                memcpy(event,&id,4);memcpy(event+4,&movement,2);
                (void)call(c,MAIN(0x196400),2,skell_component,(uint64_t)(uintptr_t)event,0);
                woke=1;
            }
            if(po)(void)rd(po+0x20,&enabled_after,1);
            uint32_t sf3=0,pf3=0;uint8_t selector3=255;(void)rd(s+0xd0,&sf3,4);(void)rd(p+0xd0,&pf3,4);(void)rd(PARTY+0xc+0x14*slot+0xa,&selector3,1);
            if(remote[i].reconciles<=3 || remote[i].reconciles==40)
                rt_log("native skell: riding state of party slot %u (the other game's slot %d, Skell object %llx): its owner reports riding, here selector %u Skell flags %08x for %llu ms; the boarding event's own routines, 0x1ab580 for the pilot %08x%s, attempt %u: selector %u, character flags %08x -> %08x, Skell flags %08x -> %08x, Skell part object enabled %u -> %u; the pair follows",
                    slot,remote[i].sender_slot,(unsigned long long)remote[i].id,selector,sf,(unsigned long long)(now-remote[i].mismatch_ms),character,
                    woke?" and the Skell's handler 0x196400 with event 0x3d":"",remote[i].reconciles,selector3,pf,pf3,sf,sf3,enabled_before,enabled_after);
        }
    }
    (void)call(c,MAIN(0x1753ec),2,slot,wanted?0:1,0);
    (void)call3(c,MAIN(0x111d68),slot,1,0);
    uint32_t sf2=0,pf2=0;uint8_t selector2=255;(void)rd(s+0xd0,&sf2,4);(void)rd(p+0xd0,&pf2,4);(void)rd(PARTY+0xc+0x14*slot+0xa,&selector2,1);
    /* V429: the slot function skips a character whose part has an object that is
       not enabled (0x111f3c..0x111f4c; coop_native_companions.c activate_on_foot,
       V396). On foot and still without the active-body bit, the character gets
       the slot function's own call for it, 0xf94f8(actor, 0, part has no object). */
    if(!wanted && !(pf2&8u) && rt_dispatch_lookup(MAIN(0xf94f8)) && rt_dispatch_lookup(MAIN(0x1f8168))) {
        uint64_t ppart=field(p,0x1f8);
        if(ppart) {
            uint64_t has_object=call(c,MAIN(0x1f8168),1,ppart,0,0);
            (void)call3(c,MAIN(0xf94f8),p,0,(has_object&1)?0:1);
            uint32_t pf3=0;(void)rd(p+0xd0,&pf3,4);
            if(remote[i].reconciles<=3)rt_log("native skell: riding state of party slot %u: on foot, the slot function left the character %08x without the active-body bit (flags %08x); its own call 0xf94f8(actor,0,..) made: flags %08x",slot,character,pf2,pf3);
            pf2=pf3;
        }
    }
    /* V335 (run native-auto-v334-20261125-102139: the pair set the selector
       and made the character a pilot, flags 1000004f -> 10000046, and left
       the Skell at 10000047 in all 40 attempts). The slot function skips
       its Skell switch 0xfc040 while the Skell's part +0x1f8 has a request
       that is not done (0x111ff8..0x112010: 0x1f8168 set and 0x1f8068
       clear), which a parked received Skell has for good (V226 to V229).
       The switch itself checks the parts it needs (0xfc064..0xfc0ac). When
       the pair has left the Skell's ridden bit unchanged, that one call is
       made as the slot function makes it: mode 2 riding or 0 on foot,
       second argument from 0x1f8168 of the part, third 0 (0x112078..0x112094). */
    int direct=0;
    if(s && (!early || remote[i].reconciles>6) && !!(sf2&8u)!=wanted && rt_dispatch_lookup(MAIN(0xfc040)) && rt_dispatch_lookup(MAIN(0x1f8168))) {
        direct=1;
        uint64_t part=field(s,0x1f8);
        uint64_t pending=part?call(c,MAIN(0x1f8168),1,part,0,0):1;
        (void)call4(c,MAIN(0xfc040),s,wanted?2:0,(pending&1)?0:1,0);
        (void)rd(s+0xd0,&sf2,4);
    }
    if(no_skell) {
        if(remote[i].reconciles<=2 || remote[i].reconciles==40)
            rt_log("native skell: riding state of party slot %u (the other game's slot %d): its owner reports on foot and the slot has no Skell actor here (handle %08x, creation pending %u); the character alone: original pair 0x1753ec(%u,1) and 0x111d68(%u,1,0), attempt %u: selector %u -> %u, character flags %08x -> %08x",
                slot,remote[i].sender_slot,skell,remote[i].recreate,slot,slot,remote[i].reconciles,selector,selector2,pf,pf2);
        return;
    }
    if(remote[i].reconciles==1 || remote[i].reconciles==40 || (!selector2 && (sf2&8u))==(unsigned)wanted)
        rt_log("native skell: riding state of party slot %u (the other game's slot %d, Skell object %llx): its owner reports %s, here selector %u Skell flags %08x for %llu ms; original pair 0x1753ec(%u,%u) and 0x111d68(%u,1,0), attempt %u: selector %u, character flags %08x -> %08x, Skell flags %08x -> %08x (%s)%s",
            slot,remote[i].sender_slot,(unsigned long long)remote[i].id,wanted?"riding":"on foot",selector,sf,(unsigned long long)(now-remote[i].mismatch_ms),
            slot,wanted?0u:1u,slot,remote[i].reconciles,selector2,pf,pf2,sf,sf2,early?"at once, both actors without an unfinished request":direct?"pair and the direct Skell switch":"pair",remote[i].reconciles>=40?"; given up until the report changes":"");
}
static void riding_restore(Cpu *c,unsigned i,uint64_t object) {
    uint32_t character=0,skell=0,pf=0,sf=0;uint8_t selector=1,type=0;
    if(remote[i].recreate || !rd(PARTY+0xc+0x14*RS,&character,4) || !rd(PARTY+0x10+0x14*RS,&skell,4) ||
       !rd(PARTY+0xc+0x14*RS+0xa,&selector,1))return;
    uint64_t s=resolve(skell),p=resolve(character);
    /* Only while party slot 1 holds this object's actor: between a reset and
       the new creation the entry is the save's, and the remembered value
       stays as it was. */
    if(!s || field(s,0x1c8)!=object)return;
    if(!slot_riding.pending){slot_riding.riding=!selector;return;}
    unsigned reported=atomic_load_explicit(&teammate_riding,memory_order_relaxed);
    /* V271: no report yet (the first one arrives with the transport's next
       heartbeat): wait for it instead of deciding without it. */
    if(xcx_native_skell_restore_verdict(reported)==XCX_SKELL_RESTORE_WAIT)return;
    if(!xcx_native_skell_restore_riding(reported!=0,reported==2)) {
        rt_log("native skell: riding state after world reset %u: the other game reports its player %s (this game remembered %s); nothing restored",
            world_resets,reported?"on foot":"in no known state",slot_riding.riding?"riding":"on foot");
        slot_riding.pending=0;return;
    }
    uint64_t now=plat_now_ms();
    (void)rd(s+0xd0,&sf,4);
    if(!selector && !slot_riding.attempts) {   /* a boarding record arrived in the meantime */
        rt_log("native skell: riding state after world reset %u: party slot 1 already rides (selector 0); nothing restored",world_resets);
        slot_riding.pending=0;return;
    }
    uint64_t ppart=0,ploader=0,spart=0,sloader=0;uint8_t pdone=0,sdone=0;
    int pl=p?actor_loaded(p,&ppart,&ploader,&pdone):0,sl=actor_loaded(s,&spart,&sloader,&sdone);
    /* V229 (V228 manual: no attempt was made at all; the one waiting line
       shows the new Skell without a request on its part +0x1f8 while it was
       not started yet, and the restore then waited for good). What
       0x1f8168 / 0x1f8068 test is a pending request on that part, and
       0x111d68 leaves an actor alone while one is not done. The Skell had
       none right after its creation and, by V226 and V227 where the call
       came after it had started and changed nothing, one that stays
       unfinished later. The original world setup calls 0x111d68 right after
       it has created a slot's actor (0xf44a0, 0xfb888, 0x17a1e4, then
       0x111d68 at 0x123ab8 and 0x124828..0x124ab4), before the actor has
       started. The restore now does the same: as soon as both actors exist
       and neither has an unfinished request; it no longer waits for them to
       have started. */
    if(!p || !rd(p+0xb4,&type,1) || type!=2 || !rd(p+0xd0,&pf,4) || !(pf&(1u<<6)) || (pf&(1u<<16)) ||
       (sf&(1u<<16)) || !pl || !sl) {
        if(now-slot_riding.since>=1000) {
            slot_riding.since=now;
            if(slot_riding.waits++<64)
                rt_log("native skell: riding state after world reset %u: waiting for the teammate's actors (character %08x flags %08x started %d loaded %d [part %llx loader %llx done %u], Skell %08x flags %08x started %d loaded %d [part %llx loader %llx done %u])",
                    world_resets,character,pf,p?actor_started(p):0,pl,(unsigned long long)ppart,(unsigned long long)ploader,pdone,
                    skell,sf,actor_started(s),sl,(unsigned long long)spart,(unsigned long long)sloader,sdone);
        }
        return;
    }
    if(now<slot_riding.next)return;
    if(!rt_dispatch_lookup(MAIN(0x1753ec)) || !rt_dispatch_lookup(MAIN(0x111d68))) {
        rt_log("native skell: riding state after world reset %u: original slot functions 0x1753ec / 0x111d68 are not callable here; nothing restored",world_resets);
        slot_riding.pending=0;return;
    }
    /* V227 (V226 manual: the selector went back to 0 and the character
       became a pilot on both games, but the Skell kept flags 10000047 and
       its kneeling pose). 0x111d68(slot, 0, 0) is the world setup's form: it
       takes the Skell's mode from the slot's saved record (0x34c9b0(slot),
       byte +7; 0x112064..0x112074), which for our borrowed slot is this
       game's companion, parked. Every original selector change calls it as
       (slot, 1, 0) (0x1270e0..0x1270ec and the seven pairs after it): with
       the second argument set the mode comes from the selector alone, 2 for
       riding (0x112038), and 0xfc040 mode 2 sets the Skell's ridden bit
       (0xfc1e4). This is a selector change, so it uses that form.
       V228 (V227 manual: still 10000047 -> 10000047 with that form). The
       function skips an actor whose loader is not done, and 0xfc040 returns
       early unless the Skell has its parts +0x1e0, +0x1f0, +0x1f8 and +0x200
       (types 0x12, 0x1b, -, 0x29); neither says so. The restore now waits
       for both loaders (actor_loaded), checks the Skell's ridden bit after
       the call and repeats the original pair every 250 ms, 20 times at
       most, logging what it found the first time the bit is missing. */
    slot_riding.attempts++;slot_riding.next=now+250;
    (void)call(c,MAIN(0x1753ec),2,RS,0,0);
    (void)call3(c,MAIN(0x111d68),RS,1,0);
    uint32_t pf2=0,sf2=0;uint8_t selector2=255;
    (void)rd(p+0xd0,&pf2,4);(void)rd(s+0xd0,&sf2,4);(void)rd(PARTY+0xc+0x14*RS+0xa,&selector2,1);
    int ridden=!!(sf2&8u);
    if(ridden || slot_riding.attempts==1 || slot_riding.attempts>=20)
        rt_log("native skell: riding state after world reset %u: attempt %u: selector written back (0x1753ec(1,0)) and applied by the original slot function (0x111d68(1,1,0)): selector %u -> %u, character %08x flags %08x -> %08x, Skell %08x flags %08x -> %08x; Skell ridden bit %s; Skell parts +0x1e0 %llx +0x1f0 %llx +0x1f8 %llx +0x200 %llx, loader %llx done %u%s",
            world_resets,slot_riding.attempts,selector,selector2,character,pf,pf2,skell,sf,sf2,ridden?"set":"NOT set",
            (unsigned long long)field(s,0x1e0),(unsigned long long)field(s,0x1f0),(unsigned long long)spart,
            (unsigned long long)field(s,0x200),(unsigned long long)sloader,sdone,
            ridden?"":slot_riding.attempts>=20?"; given up":"; repeated every 250 ms");
    if(ridden || slot_riding.attempts>=20)slot_riding.pending=0;
}
static uint64_t call4(Cpu *c,uint64_t fn,uint64_t a,uint64_t b,uint64_t d,uint64_t e) {
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    uint64_t result=rt_call(c,fn,4,a,b,d,e);*c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return result;
}
/* V316: whether the Skell actor a received object asked for exists in the
   object's slot here and its model has finished loading. */
static int remote_built(Cpu *c,unsigned i) {
    unsigned slot=remote[i].mapped_slot;uint32_t h=0;
    if(!slot || !rd(PARTY+0x10+0x14*slot,&h,4))return 0;
    uint64_t actor=resolve(h);
    /* V317 (run native-auto-v316-20261124-234648: the first Skell's loader
       never reported done while it stood parked, and the second Skell was
       never asked for). What matters is that the first has been given its
       heap group: its model exists and the first entry of the model's set
       table (model +0x21c, the heap id of its main file) is set. */
    /* V318 (run native-auto-v317-20261124-235102: the second Skell was asked
       for as soon as the first had heap ids in its table, and both were given
       heap id 199 again). The first must have loaded its files, so that its
       heap group holds its resources: the original's own test for a model,
       0x1fb248 (the model's set manager reports loaded). */
    uint64_t model=actor?field(actor,0x1f0):0;uint32_t heap=0;
    if(!actor || field(actor,0x1c8)!=remote[i].object || !model || !rd(model+0x21c,&heap,4) || !heap ||
       !field(model,0x1ab8) || !rt_dispatch_lookup(MAIN(0x1fb248)))return 0;
    return (int)(call(c,MAIN(0x1fb248),1,model,0,0)&1);
}
/* V321 (run native-auto-v320-20261125-000711, the user's party arrangement:
   the guest stopped on a Skell weapon rig without a skeleton; the readout
   shows the companion's Skell built in slot 3 with the heap group Doll01,
   which this game's own companion's Skell in slot 1 was still using).
   The original gives a Skell its heap group in 0xb7370: it looks its model
   name up among the groups in use and otherwise takes the first group whose
   owner's name is no longer the name of any party slot (0xb740c..0xb7570).
   A slot that a received character has taken has a new name, so the group
   of this game's own Skell of that slot counts as free while that Skell
   still stands in the world. That Skell is displaced by our slot borrowing,
   not by the original, and gets the ordinary retirement request (0x1ef7e0),
   as before (V212) but now before any received Skell is built instead of
   after the one for its own slot. Returns 1 when no such Skell is left. */
static int displaced_cleared(Cpu *c) {
    static uint32_t asked[XCX_PARTY_SLOTS];static uint64_t asked_ms[XCX_PARTY_SLOTS];
    unsigned held=(1u<<RS)|xcx_native_companions_reserved_slots();int clear=1;uint64_t now=plat_now_ms();
    for(unsigned slot=1;slot<XCX_PARTY_SLOTS;slot++) {
        uint32_t named=0,flags=0;uint8_t type=0;uint16_t actor_slot=0;
        if(!(held&(1u<<slot)) || !rd(PARTY+0x10+0x14*slot,&named,4))continue;
        uint64_t actor=resolve(named);
        if(!actor || field(actor,0)!=MAIN(0x1c33200) || !rd(actor+0xb4,&type,1) || type!=4 || !rd(actor+0x28e,&actor_slot,2) || actor_slot!=slot ||
           field(actor,0x1c8) || field(actor,0x1d0) || !rd(actor+0xd0,&flags,4) || (flags&((1u<<6)|(1u<<16))))continue;
        if(asked[slot]!=named) {
            asked[slot]=named;asked_ms[slot]=now;
            rt_log("native skell: this game's own Skell %08x of party slot %u (flags %08x) stands in a slot a received character holds: ordinary retirement requested (0x1ef7e0) before any received Skell is built",named,slot,flags);
            (void)call(c,MAIN(0x1ef7e0),1,actor,0,0);
            clear=0;
        } else if(now-asked_ms[slot]<5000)clear=0;   /* still going; as for a world reset's leftover, 5 s at most */
    }
    return clear;
}
/* V447 (user's sessions of 2026-11-27 on V446, manual-online-v446 logs 20261127-130839-online-join.log and the
   two before it; the same in runs native-auto-v438-20261127-121640 and native-auto-v446-20261127-122030 with
   those saves: on the guest, party slot 1, the host's character 00190001, selector 0, flags 10000047, and
   animation 173, the standing one, in every two-second sample while it moved 1 to 4 m; the user saw the host
   slide in the standing pose. The guest's own save had a companion with a Skell in that slot ("party
   1:00100003/8058000c/0"), the host's save has no Skell at all, destroyed earlier, which is an ordinary state).
   riding_reconcile above compares and sets a slot only for a received Skell object; a teammate without a Skell
   sends none, so nothing ever took the slot out of the state its previous holder left. When the other player
   reports itself on foot (the transport heartbeat, as above), no received Skell object is mapped to its slot
   here, the slot holds no Skell actor, and its character, a network copy, has not had the on-foot state
   (selector naming the character, active-body bit; V429) for two seconds, the same pair is made as there: the
   original selector setter 0x1753ec(slot, 1), the original slot function 0x111d68(slot, 1, 0), and the slot
   function's own call for a character it skipped, 0xf94f8 (V429). Shown for the other player's slot only;
   companions' copies without Skells took empty slots in those sessions and were right. */
static void player_on_foot_without_skell(Cpu *c) {
    static uint64_t since,next;static unsigned attempts;static uint32_t seen;
    unsigned slot=RS;
    if(!slot || slot>3 || atomic_load_explicit(&teammate_riding,memory_order_relaxed)!=1){since=0;return;}
    for(unsigned i=0;i<remote_count;i++)if(remote[i].object && remote[i].mapped_slot==slot){since=0;return;}
    uint32_t character=0,skell=0,pf=0;uint8_t selector=1,ptype=0;
    if(!rd(PARTY+0xc+0x14*slot,&character,4) || !rd(PARTY+0x10+0x14*slot,&skell,4) || !rd(PARTY+0xc+0x14*slot+0xa,&selector,1)){since=0;return;}
    uint64_t p=resolve(character);
    if(!p || resolve(skell) || !rd(p+0xd0,&pf,4) || !rd(p+0xb4,&ptype,1) || ptype!=2 || (pf&(1u<<16)) || !(pf&(1u<<6))){since=0;return;}
    if(character!=seen){seen=character;since=0;attempts=0;}
    if(selector && (pf&8u)){since=0;return;}
    uint64_t now=plat_now_ms();
    if(!since){since=now;next=now+2000;return;}
    if(now<next || attempts>=40)return;
    if(!rt_dispatch_lookup(MAIN(0x1753ec)) || !rt_dispatch_lookup(MAIN(0x111d68)))return;
    attempts++;next=now+500;
    (void)call(c,MAIN(0x1753ec),2,slot,1,0);
    (void)call3(c,MAIN(0x111d68),slot,1,0);
    uint32_t pf2=0;uint8_t selector2=255;(void)rd(p+0xd0,&pf2,4);(void)rd(PARTY+0xc+0x14*slot+0xa,&selector2,1);
    int own_call=0;
    if(!(pf2&8u) && rt_dispatch_lookup(MAIN(0xf94f8)) && rt_dispatch_lookup(MAIN(0x1f8168))) {
        uint64_t ppart=field(p,0x1f8);
        if(ppart) {
            uint64_t has_object=call(c,MAIN(0x1f8168),1,ppart,0,0);
            (void)call3(c,MAIN(0xf94f8),p,0,(has_object&1)?0:1);
            (void)rd(p+0xd0,&pf2,4);own_call=1;
        }
    }
    if(attempts<=3 || attempts==40)
        rt_log("native skell: riding state of party slot %u: the other player reports on foot and sends no Skell; here selector %u, character %08x flags %08x for %llu ms; pair 0x1753ec(slot,1) and 0x111d68(slot,1,0)%s, attempt %u: selector %u, flags %08x",
            slot,selector,character,pf,(unsigned long long)(now-since),own_call?" and the character's own call 0xf94f8":"",attempts,selector2,pf2);
}
static void remote_update(Cpu *c,uint64_t interface) {
    /* V316 (runs native-auto-v313-20261124-233830, -v314-..., -v315-...: the
       guest stopped on a Skell weapon rig without a skeleton; V315 readout:
       the other player's Skell and its companion's Skell, created in the
       same tick, were both given heap id 199 for their model sets, and the
       weapon file one of them loaded under heap 200 was then built for the
       other from the shared read buffer). The original gives a new Skell
       its heap group when its creation command runs. In a mission the
       objects of different stations arrive at different times; here this
       adapter runs every received object's update itself, so two creation
       events could be posted in one tick. An object whose Skell does not
       exist yet now gets its update only when no earlier received object is
       still being built, and never before its slot here is known. Objects
       whose Skell exists are updated every tick as before. */
    int building=0,cleared=displaced_cleared(c);
    for(unsigned i=0;i<remote_count;i++) {
        uint64_t o=remote[i].object;uint8_t mine=1;
        if(!o || field(o,0)!=SKELL_VTABLE || field(o,8)!=o || field(o,0x10)!=remote[i].control ||
           field(o,0x20)!=remote[i].id || !rd(o+0x30,&mine,1) || mine)continue;
        /* An object whose owner reports it gone (state 2, coop_native_presence.h)
           asks for no Skell and holds nobody up. */
        uint16_t wanted_state=0;(void)rd(o+0x64,&wanted_state,2);
        if(wanted_state!=2 && !remote_built(c,i)) {
            static unsigned waits;
            /* V322: the original names a Skell's model set from its slot's
               party record (0xc3fb8, asked in 0xf4868 and 0xb73c8), and in a
               mission the character of a slot is entered before its Skell
               appears. A received Skell therefore waits for its slot's record
               to be a network member's (mode bit 0x20, 0x34c380). */
            /* V323 (user's V322 session, guest log: a companion's parked Skell
               stayed "slot here 0" for 50 s and was built only after the
               host's party had boarded, so its boarding record found no
               Skell: the character stood beside a kneeling Skell). The slot
               was looked up only in the post-read hook, and a parked Skell
               sends nothing after its first record; the companion's slot is
               chosen after that. The same lookup is made here, with the
               sender's slot the object still carries, and the original
               setter 0x438378 as in the hook. */
            if(!remote[i].mapped_slot) {
                int8_t sender_slot=-1;
                if(rd(o+0x1d8,&sender_slot,1) && sender_slot>=0 && sender_slot<(int)XCX_PARTY_SLOTS) {
                    unsigned target=sender_slot==0?RS:xcx_native_companions_local_slot(sender_slot);
                    if(target) {
                        remote[i].mapped_slot=target;remote[i].sender_slot=sender_slot;remote[i].sender_known=1;
                        if((unsigned)sender_slot!=target)(void)call(c,MAIN(0x438378),2,o,target,0);
                        int8_t now_slot=-1;(void)rd(o+0x1d8,&now_slot,1);
                        rt_log("native skell: remote Skell object %llx mapped from sender slot %d to party slot %u (now %d) at its update; no record had arrived since its slot was chosen",
                            (unsigned long long)remote[i].id,(int)sender_slot,target,(int)now_slot);
                    }
                }
            }
            uint8_t slot_record_mode=0;
            int entered=remote[i].mapped_slot && rd(field(MAIN(0x1f90530),0)+0x28+0xb0*remote[i].mapped_slot+0x12,&slot_record_mode,1) && (slot_record_mode&0x20);
            /* The Skell's HP is worked out when it is built, from its pilot,
               and is not changed after (Ares 90, Lv. 80: 57,400 with the pilot
               built first, 41,000 without). At session start and after a world
               reset the slot's character is built first; when the host puts a
               member back in a slot (coop_native_companions.c, host_member_back)
               both objects come back in the same update and the original update
               built the Skell at once. It waits for its pilot: the slot's
               character actor holding a received object (+0x1c8). */
            uint32_t pilot_handle=0;
            if(remote[i].mapped_slot)(void)rd(PARTY+0xc+0x14*remote[i].mapped_slot,&pilot_handle,4);
            uint64_t pilot=resolve(pilot_handle);
            int piloted=pilot && field(pilot,0x1c8);
            if(!remote[i].mapped_slot || building || !cleared || !entered || !piloted) {
                if(waits<12){waits++;
                    rt_log("native skell: remote Skell object %llx: its update waits this tick (%s)",(unsigned long long)remote[i].id,
                        !remote[i].mapped_slot?"its party slot here is not known yet":building?"another received Skell is still being built":!entered?"its slot's character is not entered in the party record yet":
                        !cleared?"this game's own Skell of a borrowed slot is still being retired":"its slot's character, the pilot, is not built yet");}
                continue;
            }
            building=1;
        }
        uint8_t events=1;uint16_t state=0,flags=0;uint32_t posted=0,second=0,second_posted=0;
        if(!rd(interface+0x21,&events,1))continue;
        /* V219: after a world reset the Skell actor this object created is
           gone with the old world. The original update posts its creation
           event again while object flag bit 3 (+0x66) is set: it clears the
           bit, selects 1 (create) and forgets the last posted state
           (0x437c38..0x437c4c). The bit is set here once per world reset,
           when the remote player is ready again (this function runs only
           then) and no actor holds the object. */
        /* V284 (coop_native_presence.h): what the owner reports, and what
           this object's update last posted, before this tick's update. */
        uint16_t owner_state=0;uint32_t posted_before=0;
        (void)rd(o+0x64,&owner_state,2);(void)rd(o+0x1bb0,&posted_before,4);
        if(remote[i].recreate) {
            /* V385 (runs native-auto-v384-20261125-220443, -220546, -220625,
               -220820 and the same three times on V382: an advanced host
               with two companions in Skells, an early guest; ten seconds
               after the guest's travel to the host it stopped on a Skell
               weapon rig without a skeleton, both companion Skells in heap
               group 177). This branch looked at party slot 1's Skell entry
               for every received Skell. That was the other player's slot
               when the branch was written (V219); a companion's Skell stands
               in its own slot, so after a world reset its actor, already
               built by the original and holding the object, was not seen,
               its creation event was asked again, and that second creation
               ran in the same tick as the next Skell's. The entry read is
               now the Skell's own slot (mapped_slot; slot 1 when it is not
               mapped yet, as before). */
            unsigned own_slot=remote[i].mapped_slot?remote[i].mapped_slot:1;
            uint32_t named=0;(void)rd(PARTY+0x10+0x14*own_slot,&named,4);
            uint64_t holder=resolve(named);
            /* V221 (V220 manual: after a warp the teammate's Skell was created
               again on both games - holder set, party entry set - but stayed
               hidden and never took the received position; actor flags
               0x10000045 for the rest of the session). The world reset itself
               builds a Skell for party slot 1 from the slot's record, which
               holds the teammate's Skell since the first creation, so this
               leftover is the same frame as the Skell about to be created;
               at session start the leftover was the companion's own, a
               different frame. Until V220 the leftover was retired right
               after the new actor appeared. It is now retired first, the
               order the slot module uses for the remote player (retire, wait
               until gone, create). A leftover that does not go within 5 s no
               longer holds the creation back. */
            uint32_t lf=0;uint8_t lt=0;uint16_t ls=0;
            int leftover=holder && field(holder,0)==MAIN(0x1c33200) && rd(holder+0xb4,&lt,1) && lt==4 &&
                rd(holder+0x28e,&ls,2) && ls==own_slot && !field(holder,0x1c8) && !field(holder,0x1d0) &&
                rd(holder+0xd0,&lf,4) && !(lf&((1u<<6)|(1u<<16)));
            uint64_t now=plat_now_ms();
            if(holder && field(holder,0x1c8)==o)remote[i].recreate=0;   /* its actor already exists */
            else if(leftover && remote[i].leftover!=named) {
                remote[i].leftover=named;remote[i].leftover_ms=now;
                rt_log("native skell: world reset leftover Skell %08x (party slot of the received Skell, flags %08x, built by the reset from the slot's record): ordinary retirement requested (0x1ef7e0) before remote Skell %llx is created again",
                    named,lf,(unsigned long long)remote[i].id);
                (void)call(c,MAIN(0x1ef7e0),1,holder,0,0);
            } else if(remote[i].leftover && resolve(remote[i].leftover) && now-remote[i].leftover_ms<5000) {
                /* still going; the creation waits */
            } else if(!xcx_native_presence_shown(owner_state)) {
                /* V284: the owner reports its actor gone (state 2): the
                   original update would retire a Skell created now with its
                   next event. The leftover above is retired all the same. */
                if(!remote[i].held){remote[i].held=1;
                    rt_log("native skell: remote Skell %llx: its owner reports state 2 (not in the shared world); the creation event is not requested after the world reset until the owner is back",
                        (unsigned long long)remote[i].id);}
            } else if(remote[i].held && posted_before!=owner_state) {
                /* The owner is back and the original update posts its state
                   by itself in this tick: no request of ours. */
                remote[i].held=0;remote[i].recreate=0;remote[i].leftover=0;
                rt_log("native skell: remote Skell %llx: its owner is back (state %u, last posted %u); the original update posts the creation event itself",
                    (unsigned long long)remote[i].id,(unsigned)owner_state,posted_before);
            } else if(rd(o+0x66,&flags,2)) {
                remote[i].held=0;
                if(remote[i].leftover)
                    rt_log("native skell: world reset leftover Skell %08x %s after %llu ms",remote[i].leftover,
                        resolve(remote[i].leftover)?"still present, creation no longer waits":"gone",
                        (unsigned long long)(now-remote[i].leftover_ms));
                remote[i].leftover=0;
                *(volatile uint16_t *)(uintptr_t)(o+0x66)=(uint16_t)(flags|8u);remote[i].recreate=0;
                rt_log("native skell: remote Skell %llx: creation event requested again after the world reset (object flag bit 3; the original update posts selector 1)",
                    (unsigned long long)remote[i].id);
            }
        }
        if(!events)*(volatile uint8_t *)(uintptr_t)(interface+0x21)=1;
        (void)call(c,MAIN(0x437af0),1,o,0,0);
        if(!events)*(volatile uint8_t *)(uintptr_t)(interface+0x21)=0;
        (void)rd(o+0x64,&state,2);(void)rd(o+0x66,&flags,2);(void)rd(o+0x1bb0,&posted,4);
        (void)rd(o+0x1bb4,&second,4);(void)rd(o+0x1bb8,&second_posted,4);
        if((state!=remote[i].state || flags!=remote[i].flags || posted!=remote[i].posted || second!=remote[i].second ||
            second_posted!=remote[i].second_posted || !remote[i].reports) && remote[i].reports<64) {
            remote[i].reports++;
            uint8_t may_fly=255;(void)rd(o+0x619,&may_fly,1);
            rt_log("native skell: remote Skell %llx update (original 0x437af0, events for this call): state %u flags %04x posted %u second %u/%u slot %d may-fly bit %u",
                (unsigned long long)remote[i].id,state,flags,posted,second,second_posted,(int)(int8_t)(field(o,0x1d8)&0xff),may_fly);
        }
        remote[i].state=state;remote[i].flags=flags;remote[i].posted=posted;remote[i].second=second;remote[i].second_posted=second_posted;
        {   /* Diagnostic, logged when the value changes: the wreck state in the
               record this object carries (object +0x218, record +0x3f9; see
               record_refresh). While it is not 0 the original builds no Skell
               actor for the slot, whatever creation event is posted. */
            uint8_t wreck=0;
            if(rd(o+0x218+0x3f9,&wreck,1) && (!remote[i].wreck_known || wreck!=remote[i].wreck)) {
                if(remote[i].wreck_known || wreck)
                    rt_log("native skell: remote Skell %llx: the record it carries has wreck state %u (object +0x611, was %u): %s",
                        (unsigned long long)remote[i].id,(unsigned)wreck,remote[i].wreck_known?(unsigned)remote[i].wreck:0u,
                        wreck?"its owner's Skell is destroyed, the original builds no Skell actor for the slot until the owner sends a repaired record"
                             :"repaired; the record's appearance revision makes the original build the Skell again (creation command 4)");
                remote[i].wreck=wreck;remote[i].wreck_known=1;
            }
        }
        retire_displaced(c,o);
        /* V332: the restore belongs to the object mapped to the other player's
           slot; with companions that is no longer always the first one. */
        if(remote[i].mapped_slot==RS)riding_restore(c,i,o);
        riding_reconcile(c,i,o);
        missed_post(c,i,o);   /* V458 */
    }
}
/* V211 diagnostic (V210 manual: no visible change after the receiver's
   original update posted creation event 0x4a/type 5 selector 1 for slot 1;
   both saves park their Skells at the same spot, so a new copy could sit on
   the local Skell). Read-only: every Skell actor (generic actor class, actor
   type 4) in the handle tables resolve() reads, and the four party entries
   (character, Skell, selector byte +0xa), logged when the set changes. */
static void skell_census(void) {
    static uint64_t last_hash;static unsigned reports;static uint64_t last_ms;
    uint64_t now=plat_now_ms();
    if(reports>=40 || (last_ms && now-last_ms<1000))return;
    last_ms=now;
    uint8_t ready=0;if(!rd(MAIN(0x1df58c0),&ready,1) || !(ready&1))return;
    char text[2400];size_t used=0;uint64_t hash=1469598103934665603ull;unsigned found=0;
    for(unsigned table=0;table<2;table++)for(unsigned i=0;i<4096 && used<sizeof text-260;i++) {
        uint64_t p=MAIN(0x1dc1868)+(uint64_t)i*0x18+(table?0x1a028:0),actor=0;uint32_t g=0,self=0;uint8_t type=0;
        if(!rd(p+0x10,&actor,8) || !actor || !rd(p+0x20,&g,4) || field(actor,0)!=MAIN(0x1c33200) ||
           !rd(actor+0xb4,&type,1) || type!=4 || !rd(actor+0x130,&self,4))continue;
        float xyz[3]={0};uint16_t slot=0,kind=0;uint32_t flags=0;(void)rd(actor+0x50,xyz,12);(void)rd(actor+0x28e,&slot,2);
        (void)rd(actor+0x28c,&kind,2);(void)rd(actor+0xd0,&flags,4);
        /* V220: the movement part's "may fly" value (+0x3d14, read by
           0x1cfd2c); -1 when the part is not readable. */
        uint64_t movement=field(actor,0x200);int32_t fly=-1;
        if(movement && !rd(movement+0x3d14,&fly,4))fly=-1;
        /* V221: has the actor started? The model part (+0x1f0) starts the
           actor's parts once its loader reports ready (0x1fb248: count
           +0x208 below 1, or loader +0x1ab8 ready; then 0x1faa7c and model
           flag bit 17 of +0x18). The network part (+0x1d8) copies the
           object's state only while its +0x60 is 1 and its +0x20 is 0
           (0x1feaf0). */
        uint64_t model=field(actor,0x1f0),net=field(actor,0x1d8);uint32_t model_flags=0;int32_t pending=-1;
        uint8_t net_on=255,net_off=255;
        if(model){(void)rd(model+0x18,&model_flags,4);if(!rd(model+0x208,&pending,4))pending=-1;}
        if(net){(void)rd(net+0x60,&net_on,1);(void)rd(net+0x20,&net_off,1);}
        found++;hash=(hash^self^((uint64_t)slot<<32)^((uint64_t)(int32_t)xyz[0]<<40)^((uint64_t)(uint32_t)fly<<8)^
            ((uint64_t)flags<<16)^((uint64_t)model_flags<<3)^((uint64_t)net_on<<1)^net_off)*1099511628211ull;
        used+=(size_t)snprintf(text+used,sizeof text-used," [%08x slot %u kind %x flags %x at %.1f,%.1f,%.1f holder %llx fly %d model %x/%d/%d net %u/%u]",
            self,slot,kind,flags,xyz[0],xyz[1],xyz[2],(unsigned long long)field(actor,0x1c8),(int)fly,
            model_flags,(int)pending,model?(int)(field(model,0x1ab8)!=0):-1,net_on,net_off);
    }
    char party[200];size_t pu=0;party[0]=0;
    for(unsigned i=0;i<4;i++){uint32_t h=0,sk=0;uint8_t sel=0;(void)rd(PARTY+0xc+0x14*i,&h,4);(void)rd(PARTY+0x10+0x14*i,&sk,4);(void)rd(PARTY+0x16+0x14*i,&sel,1);
        hash=(hash^h^((uint64_t)sk<<32)^((uint64_t)sel<<56))*1099511628211ull;
        pu+=(size_t)snprintf(party+pu,sizeof party-pu," %u:%08x/%08x/%u",i,h,sk,sel);}
    if(hash==last_hash)return;
    last_hash=hash;reports++;
    rt_log("native skell: census %u Skell actor(s):%s; party%s",found,text,party);
}
/* V213 diagnostic (V212 manual: the host drove its Skell; the guest's copy
   stayed kneeling at the start and the census never saw any Skell move).
   Every 2 s, read-only: own Skell actor (party 0 +4) position, our Skell
   object's +0xe8 position and dirty word +0x100, the riding selector; the
   other player's Skell actor (party 1 +4) and received object positions;
   and how often the publish / remote update paths ran. */
static unsigned publish_calls,remote_calls,diag_reports;static uint64_t diag_ms;
/* V218 diagnostic: the local Skell object's eleven property blocks, in the
   order its update 0x437af0 asks them (0x4399c4 and its siblings). A block
   holds its flags at +8 (bit 1 changed, bit 2 send now) and at +0x10 the
   timer its send check restarts, so a timer that changed across our update
   call is one send check that fired; any of them makes the update publish
   (vtable +0x58). Blocks: 0x70 state, 0xf8 position, 0x148 angles, 0x1a0
   movement vector, 0x1e0 party slot; the rest are counted together. */
static const uint16_t property_blocks[11]={0x70,0xb0,0xf8,0x148,0x1a0,0x1e0,0x688,0x6d0,0x718,0x1b18,0x1b80};
static unsigned property_sends[11],updates_published;
static void skell_diag(void) {
    uint64_t now=plat_now_ms();
    if(diag_reports>=400 || (diag_ms && now-diag_ms<2000))return;
    diag_ms=now;diag_reports++;
    uint32_t own=0,other=0;uint8_t sel0=255,sel1=255;
    (void)rd(PARTY+0x10,&own,4);(void)rd(PARTY+0x10+0x14*RS,&other,4);(void)rd(PARTY+0x16,&sel0,1);(void)rd(PARTY+0x16+0x14*RS,&sel1,1);
    uint64_t own_actor=resolve(own),other_actor=resolve(other);
    float a[3]={0},o[3]={0},b[3]={0},r[3]={0};uint32_t dirty=0,rdirty=0;
    if(own_actor)(void)rd(own_actor+0x50,a,12);
    if(local.object){(void)rd(local.object+0xe8,o,12);(void)rd(local.object+0x100,&dirty,4);}
    if(other_actor)(void)rd(other_actor+0x50,b,12);
    if(remote_count && remote[0].object){(void)rd(remote[0].object+0xe8,r,12);(void)rd(remote[0].object+0x100,&rdirty,4);}
    rt_log("native skell: diag own %08x sel %u actor %.1f,%.1f,%.1f object %.1f,%.1f,%.1f dirty %x | other %08x sel %u actor %.1f,%.1f,%.1f received %.1f,%.1f,%.1f dirty %x | publish %u remote %u",
        own,sel0,a[0],a[1],a[2],o[0],o[1],o[2],dirty,other,sel1,b[0],b[1],b[2],r[0],r[1],r[2],rdirty,publish_calls,remote_calls);
    /* V313 diagnostic (user's V312 session: the companions' Skells run in
       place on the guest while the party moves and match when it stands):
       every further received Skell object, its slot's Skell actor here, the
       position the object holds, and how often it was read since the last line. */
    for(unsigned i=0;i<remote_count;i++) if(remote[i].object) {
        unsigned slot=remote[i].mapped_slot;uint32_t h=0;float pa[3]={0},po[3]={0};uint32_t d=0,fl=0;uint8_t sel=255;int8_t os=-1;
        if(slot){(void)rd(PARTY+0x10+0x14*slot,&h,4);(void)rd(PARTY+0x16+0x14*slot,&sel,1);}
        uint64_t actor=resolve(h);if(actor){(void)rd(actor+0x50,pa,12);(void)rd(actor+0xd0,&fl,4);}
        (void)rd(remote[i].object+0xe8,po,12);(void)rd(remote[i].object+0x100,&d,4);(void)rd(remote[i].object+0x1d8,&os,1);
        rt_log("native skell: diag remote %u object %llx slot here %u (object slot %d) Skell %08x sel %u flags %08x holder %llx actor %.1f,%.1f,%.1f received %.1f,%.1f,%.1f dirty %x reads %u",
            i,(unsigned long long)remote[i].id,slot,(int)os,h,sel,fl,(unsigned long long)(actor?field(actor,0x1c8):0),pa[0],pa[1],pa[2],po[0],po[1],po[2],d,remote[i].reads);
        {   /* V320 (user's V319 session: the companions' Skells are in the right
               place on the guest and play the run animation while standing):
               the words the object holds before its angle and movement blocks
               (+0x128..+0x19c), as floats would be compared on the host. */
            uint32_t w[30]={0};(void)rd(remote[i].object+0x128,w,sizeof w);
            rt_log("native skell: diag remote %u values +0x128: %08x %08x %08x %08x %08x %08x %08x %08x | +0x148: %08x %08x %08x %08x %08x %08x | +0x160: %08x %08x %08x %08x %08x %08x %08x %08x | +0x180: %08x %08x %08x %08x %08x %08x %08x %08x",
                i,w[0],w[1],w[2],w[3],w[4],w[5],w[6],w[7],w[8],w[9],w[10],w[11],w[12],w[13],w[14],w[15],w[16],w[17],w[18],w[19],w[20],w[21],w[22],w[23],w[24],w[25],w[26],w[27],w[28],w[29]);
        }
        remote[i].reads=0;
    }
    /* V218: what left and what arrived since the previous line. The sender's
       "carriers sent with a Skell record" should match the other game's
       "received records"; "acks" are the receiver's acknowledgements. */
    if(local.object) {
        uint16_t state=0,flags=0;uint32_t posted=0;unsigned wire[8];
        (void)rd(local.object+0x64,&state,2);(void)rd(local.object+0x66,&flags,2);(void)rd(local.object+0x1bb0,&posted,4);
        xcx_native_player_flow_opaque_wire(wire);
        rt_log("native skell: wire own state %u flags %04x posted %u; updates that published %u (send checks: state %u position %u angles %u movement %u slot %u others %u); sent Skell records %u in %u bytes, acks %u, controls %u | received Skell records %u in %u bytes, acks %u, controls %u",
            state,flags,posted,updates_published,property_sends[0],property_sends[2],property_sends[3],property_sends[4],property_sends[5],
            property_sends[1]+property_sends[6]+property_sends[7]+property_sends[8]+property_sends[9]+property_sends[10],
            wire[4],wire[7],wire[5],wire[6],wire[0],wire[3],wire[1],wire[2]);
        /* V231 (V230 manual: after a warp one of the "others" fires on every
           update on both games, and the guest's Skell records stop leaving):
           the six blocks behind "others", each with its flag word (+8) and
           the value its send check compares (+0x10). */
        {   static const unsigned idx[6]={1,6,7,8,9,10};char text[320];size_t used=0;text[0]=0;
            for(unsigned k=0;k<6 && used<sizeof text-48;k++) {
                uint32_t fl=0;(void)rd(local.object+property_blocks[idx[k]]+8,&fl,4);
                used+=(size_t)snprintf(text+used,sizeof text-used," +0x%x x%u flags %x timer %llx",property_blocks[idx[k]],
                    property_sends[idx[k]],fl,(unsigned long long)field(local.object,property_blocks[idx[k]]+0x10));
            }
            static char last[320];
            if(strcmp(last,text) && (property_sends[1]||property_sends[6]||property_sends[7]||property_sends[8]||property_sends[9]||property_sends[10])) {
                rt_log("native skell: wire others by block:%s",text);
            }
            snprintf(last,sizeof last,"%s",text);
        }
        memset(property_sends,0,sizeof property_sends);updates_published=0;
    }
}
/* V218: the local Skell object's id for the action drain (its own action
   records leave under this id); 0 until it is registered or after a fault. */
uint64_t xcx_native_skell_local_id(void) {
    return local.object && !local.fault?local.id:0;
}
/* V219 (V218 manual: fast travel while riding). A world reset rebuilds the
   local actors; the session and both Skell network objects survive, exactly
   as the player objects do (coop_native_players.c "world rebind"). The
   mission has no world reset, so following one is the adapter's part:
   - forget the old Skell actor and its holder binding; the same local Skell
     object is attached to the new own Skell actor by the ordinary attach;
   - ask for each remote Skell's creation event again (remote_update);
   - let the companion's new leftover Skell be retired again.
   Nothing is done until the players layer has rebound (its count changes). */
static XcxNativePlayerBindingState binding;
static unsigned world_generation,world_resets;
static void world_reset_check(void) {
    unsigned rebinds=0;xcx_native_players_world_state(&rebinds,NULL,NULL);
    if(rebinds==world_generation)return;
    world_generation=rebinds;world_resets++;
    if(local.object){local.actor=0;local.handle=0;memset(&binding,0,sizeof binding);}
    displaced_done=0;
    for(unsigned i=0;i<remote_count;i++){remote[i].recreate=1;remote[i].leftover=0;}
    /* V225: what party slot 1 was doing when the world went away. */
    slot_riding.pending=1;slot_riding.waits=0;slot_riding.since=0;slot_riding.attempts=0;slot_riding.next=0;
    if(remote_count)
        rt_log("native skell: world reset %u: party slot 1 was %s before it; once the teammate's actors exist again the riding selector follows what the other game reports",
            world_resets,slot_riding.riding?"riding":"on foot");
    rt_log("native skell: world reset %u (players rebind %u): local Skell object %llx kept, its actor and holder binding forgotten; %u remote Skell object(s) will ask for their creation event again",
        world_resets,rebinds,(unsigned long long)local.id,remote_count);
}
/* V260 (user's V259 session: the guest chose another Skell at the Barracks
   hangar and the host went on showing the old one; every post-read on the
   host logged appearance revision 0/0). The Skell object carries its owner's
   Skell record (frame, equipment, colours) at +0x218. The original fills it
   in the creation (0x443c34..0x443c50: 0xd75c, 0x34a830, 0x4380b8) and again
   in the owner's refresh 0x462d80 with the same three calls; 0x4380b8 raises
   the appearance revision (+0x618), which the receiver's post-read (0x438580)
   turns into creation command 4 (0x46188c): it stores the record for the slot
   and builds the Skell again unless the compared parts are equal. A mission
   creates the object after the Skell is chosen, and the hangar is not
   reachable in one, so nothing refreshes the record there. 0x462d80 itself
   finds the object by the session member index (controller +0x92b8) as party
   slot, which is not our local slot 0 on the guest. So when the own Skell
   actor exists again after a world reset, the adapter makes the same three
   original calls for its local object, and only when the record differs. */
enum { SKELL_RECORD_SIZE=0x404 };
static void record_refresh(Cpu *c) {
    static unsigned char *record;
    if(!rt_dispatch_lookup(MAIN(0xd75c)) || !rt_dispatch_lookup(MAIN(0x34a830)) || !rt_dispatch_lookup(MAIN(0x4380b8)) ||
       !rt_dispatch_lookup(MAIN(0x173ac4))) {
        rt_log("native skell: own Skell record after world reset %u: original record routines not callable here; nothing refreshed",world_resets);
        return;
    }
    if(!record && !(record=mem_kernel_alloc(0x420,16)))return;
    unsigned char carried[SKELL_RECORD_SIZE];
    memset(record,0,0x420);
    (void)call(c,MAIN(0xd75c),1,(uint64_t)(uintptr_t)record,0,0);
    (void)call(c,MAIN(0x34a830),1,(uint64_t)(uintptr_t)record,0,0);
    if(!rd(local.object+0x218,carried,sizeof carried))return;
    uint16_t frame_before=0,frame_now=0;memcpy(&frame_before,carried+0x3f6,2);memcpy(&frame_now,record+0x3f6,2);
    if(!xcx_native_skell_record_changed(carried,record)) {
        rt_log("native skell: own Skell record after world reset %u: unchanged (record word +0x3f6 %u); the local Skell object keeps it",
            world_resets,(unsigned)frame_now);
        return;
    }
    /* V283 (user's V273 and V282 sessions; every session's logs: the other
       game's riding restore after a warp never ran in exactly the resets
       where this refresh had fired, 2 of 2, and ran in all 9 where it had
       not; in all 10 resets with a refresh the other game's Skell was not
       created by the object's creation event). The byte comparison above is
       ours and also sees the Skell's running values, which differ after a
       fight. The setter raises the appearance revision, and a receiver that
       has no Skell for the slot, as after its own world reset, then builds
       one through creation command 4 (0x4618bc -> 0x46194c) on foot, before
       the object's creation event and the riding state that follows it. The
       refresh exists for another Skell chosen in the hangar (V260), so it is
       now made only when the original receiver's own comparison
       (0x4618c0..0x461910) would call the two records different. */
    if(!rt_dispatch_lookup(MAIN(0x461ad0)) || !rt_dispatch_lookup(MAIN(0x461bc0)) || !rt_dispatch_lookup(MAIN(0x461cac))) {
        rt_log("native skell: own Skell record after world reset %u: the original comparison routines are not callable here; nothing refreshed",world_resets);
        return;
    }
    uint64_t old_record=local.object+0x218,new_record=(uint64_t)(uintptr_t)record;
    int parts=(int)(call(c,MAIN(0x461ad0),2,old_record+0x24,new_record+0x24,0)&1),
        equipment=(int)(call(c,MAIN(0x461bc0),2,old_record+0x22c,new_record+0x22c,0)&1),
        colours=(int)(call(c,MAIN(0x461cac),2,old_record+0x364,new_record+0x364,0)&1);
    /* Online session of 2026-12-13 (guest log 20261213-033002-guest.log, host
       log 20261213-040231-host.log): the host's Skell was destroyed in a
       fight (death event 0x2f of the Skell's id on the guest), the host had
       it repaired in the Barracks and came out with it, and the guest never
       got a Skell actor for the host's slot again, although its object's
       update posted the creation event three times ("creation event
       requested again", then twice "state 1 ... posted 1" after the owner's
       state 2); the host then rode a Skell the guest did not have. The local
       Skell object still carried the record of the destroyed Skell: this
       function logged "1 other byte(s) differ, the first at +0x3f9 (01 ->
       00)" at each of the host's world resets after the repair and kept the
       record, because the receiver's comparison calls the two the same
       Skell. +0x3f9 is the wreck state, and the original builds no Skell
       actor for a slot whose record has it set (0xf44a0 at 0xf44f8, 0x12c150
       at 0x12c59c; the creation event stores the object's record for the
       slot first, 0x4617ec at 0x4619bc). So a change of that byte is stored
       too. The receiver has no Skell actor in the slot then, and its creation
       command 4 stores the record and builds the Skell (0x4618bc finds no
       actor -> 0x46194c). */
    int wreck=xcx_native_skell_wreck_state_changed(carried,record);
    if(!wreck && !xcx_native_skell_appearance_changed(parts,equipment,colours,carried,record)) {
        unsigned first=0x24,count=0;
        for(unsigned i=0x24;i<0x400;i++)if(carried[i]!=record[i]){if(!count)first=i;count++;}
        rt_log("native skell: own Skell record after world reset %u: same Skell by the original receiver's comparison (0x461ad0 %d, 0x461bc0 %d, 0x461cac %d, +0x3f4, frame %u); %u other byte(s) differ, the first at +0x%x (%02x -> %02x); the local Skell object keeps its record, no appearance revision raised",
            world_resets,parts,equipment,colours,(unsigned)frame_now,count,first,carried[first],record[first]);
        return;
    }
    uint8_t before=0,after=0;(void)rd(local.object+0x618,&before,1);
    unsigned may_fly=(unsigned)(call(c,MAIN(0x173ac4),1,0,0,0)&1);
    (void)call3(c,MAIN(0x4380b8),local.object,(uint64_t)(uintptr_t)record,may_fly);
    (void)rd(local.object+0x618,&after,1);
    rt_log("native skell: own Skell record after world reset %u: changed (record word +0x3f6 %u -> %u, wreck state +0x3f9 %u -> %u%s); stored in the local Skell object %llx by the original setter 0x4380b8, appearance revision %u -> %u, may fly %u",
        world_resets,(unsigned)frame_before,(unsigned)frame_now,(unsigned)carried[0x3f9],(unsigned)record[0x3f9],
        wreck?", the reason for storing it":"",(unsigned long long)local.id,before,after,may_fly);
}
void xcx_native_skell_publish(Cpu *c,uint64_t interface,unsigned role) {
    if(!c || c!=kern_cpu() || !xcx_native_opaque_enabled() || (role!=1 && role!=2) ||
       field(interface,0)!=MAIN(0x1c55fe8))return;
    /* The mission creates every player before any Skell; here the other
       game creates our player through its own creation event, so the local
       Skell object waits until the remote player is ready on this side too. */
    publish_calls++;
    /* V284: while this game's player is away (interior) only the local Skell
       object's own update runs, for its state change; the world reset is
       counted and the other game's Skell handled when gameplay is live again. */
    int away=xcx_native_players_away();
    if(!away) {
        world_reset_check();
        if(xcx_native_player_flow_ready()){remote_calls++;remote_update(c,interface);player_on_foot_without_skell(c);}
        skell_census();skell_diag();
    }
    if(local.fault)return;
    if(!local.attempted && (away || !xcx_native_player_flow_ready() || !registration(c,interface,role)))return;
    if(!local.object || local.owner_thread!=plat_thread_id())return;
    /* V219: after a world reset, the new own Skell actor (party slot 0 +4)
       once it exists with an empty holder; the attach follows at its update. */
    if(!local.actor && !away) {
        uint32_t h=0;uint64_t a=own_skell(&h);
        if(a && !field(a,0x1c8) && !field(a,0x1d0)) {
            local.actor=a;local.handle=h;
            rt_log("native skell: own Skell actor after world reset %u: handle %08x actor %llx; the local Skell object %llx is attached at its next update",
                world_resets,h,(unsigned long long)a,(unsigned long long)local.id);
            record_refresh(c);
        }
    }
    uint8_t before=0,after=0;
    if(field(local.object,0)!=SKELL_VTABLE || field(local.object,0x10)!=local.control ||
       field(local.object,0x20)!=local.id || !rd(local.object+0x1bbc,&before,1)){fault("local Skell object identity");return;}
    uint64_t timers[11];int published=0;
    for(unsigned i=0;i<11;i++)timers[i]=field(local.object,property_blocks[i]+0x10);
    (void)call(c,MAIN(0x437af0),1,local.object,0,0);
    if(!rd(local.object+0x1bbc,&after,1) || after!=(uint8_t)(before+1)){fault("native Skell update outcome");return;}
    {   /* V230: as for the local player object (coop_native_players.c). The
           Skell update marks the state block while +0x1bb0 differs from the
           state (0x437b2c..0x437b44); +0x1bb0 is written at 0x437d30, in the
           event part that does not run here. A parked Skell therefore
           published its whole record, about 1.3 KB, on every update. */
        uint8_t events=1;uint16_t state=0;uint32_t posted=0;
        static unsigned seen_resets;
        if(world_resets!=seen_resets && rd(interface+0x21,&events,1) && !events) {
            /* once per world reset: the whole record again (0x437c48) */
            seen_resets=world_resets;
            *(volatile uint32_t *)(uintptr_t)(local.object+0x1bb0)=0;
            rt_log("native skell: world reset %u: last posted state of the local Skell object cleared once; its next update publishes the whole record",world_resets);
        } else if(rd(interface+0x21,&events,1) && !events && rd(local.object+0x64,&state,2) &&
           rd(local.object+0x1bb0,&posted,4) && posted!=state) {
            *(volatile uint32_t *)(uintptr_t)(local.object+0x1bb0)=state;
            static unsigned reports;
            if(reports<16){reports++;
                rt_log("native skell: last posted state of the local Skell object follows its state (%u -> %u, object +0x1bb0); the original writes it after posting the mission events (0x437d30), which do not run here",
                    posted,(unsigned)state);}
        }
    }
    for(unsigned i=0;i<11;i++)if(field(local.object,property_blocks[i]+0x10)!=timers[i]){property_sends[i]++;published=1;}
    updates_published+=(unsigned)published;
    if(!local.updates++)rt_log("native skell: original local Skell update active (0x437af0); no network component attached yet");
}

/* V396: whether every received Skell object has its actor here, built and
   loaded, and none is waiting to be created again (remote_built, V316 to
   V318). The companions' activation (coop_native_companions.c
   activate_on_foot) calls the original slot function, which also switches
   the slot's Skell; it waits for this so that it never runs while a
   received Skell is still being created (run native-auto-v395-20261126-
   024223: one such call 2 s into the join, and the guest's stream from the
   host never left its join phase). */
int xcx_native_skell_creations_settled(Cpu *c) {
    for(unsigned i=0;i<4;i++) {
        if(!remote[i].object)continue;
        uint16_t state=0;(void)rd(remote[i].object+0x64,&state,2);
        if(state==2)continue;   /* the owner's slot has no Skell (V368): nothing is being created for it */
        if(remote[i].recreate || !remote_built(c,i))return 0;
    }
    return 1;
}
/* V432: the same question for one party slot of this game. The slot function
   0x111d68 switches only that slot's actors, so a Skell of another slot that
   is still to be created (in the user's V431 session one never came after a
   game over) does not hold up a character's on-foot state; a slot whose
   Skell handle resolves to no actor has no Skell for the function to switch. */
int xcx_native_skell_slot_creation_settled(Cpu *c,unsigned slot) {
    for(unsigned i=0;i<4;i++) {
        if(!remote[i].object || remote[i].mapped_slot!=slot)continue;
        uint16_t state=0;(void)rd(remote[i].object+0x64,&state,2);
        if(state==2)continue;
        uint32_t handle=0;(void)rd(PARTY+0x10+0x14*slot,&handle,4);
        if(!resolve(handle))continue;
        if(remote[i].recreate || !remote_built(c,i))return 0;
    }
    return 1;
}
int xcx_native_skell_state_pending(void) {
    uint32_t flags=0;
    return local.object && !local.fault && rd(local.object+0x78,&flags,4) && (flags&2u);
}
int xcx_native_skell_presence(Cpu *c,uint64_t interface,uint64_t pair,int leave) {
    static uint16_t present_state=1;uint16_t before=0,after=0;
    if(!c || !local.object || local.fault || local.owner_thread!=plat_thread_id() ||
       field(local.object,0)!=SKELL_VTABLE || field(local.object,0x10)!=local.control ||
       field(local.object,0x20)!=local.id || !rd(local.object+0x64,&before,2))return 0;
    if(leave)present_state=before;
    unsigned target=leave?XCX_NATIVE_PRESENCE_GONE_STATE:present_state;
    *(volatile uint64_t *)(uintptr_t)pair=local.object;*(volatile uint64_t *)(uintptr_t)(pair+8)=local.control;
    (void)call4(c,MAIN(0x447610),interface,5,pair,target);
    (void)rd(local.object+0x64,&after,2);
    rt_log("native skell: presence: own Skell object %llx state %u -> %u by the original setter 0x447610 (%s)",
        (unsigned long long)local.id,(unsigned)before,(unsigned)after,leave?"gone":"back");
    return 1;
}
/* V212: the local Skell actor gets the type-3 holder protocol in Skell mode
   (coop_native_player_binding.c): an empty holder takes our Skell object, a
   network component is created when absent; the original actor network
   update (0x1feaf0) then writes the Skell's state into the object, which our
   per-tick 0x437af0 publishes. Entered at the Skell actor's own update. */
void xcx_native_skell_actor(Cpu *c,uint64_t actor,float dt) {
    if(!local.object || actor!=local.actor || !(dt>0) || !c)return;
    /* V214: while the player rides this Skell, its update keeps publishing alive. */
    xcx_native_players_riding_tick(c,actor);
    if(local.fault || binding.attempted || local.owner_thread!=plat_thread_id())return;
    XcxNativePlayerBinding b={.actor=actor,.component=field(actor,0x1d8),.object=local.object,.control=local.control,
        .native_id=local.id,.local_peer=local.role,.guest_tls=c->tpidr,.handle=local.handle,.character_slot=0,
        .skell=1,.control_vtable=field(local.control,0)};
    uint32_t flags=0;uint8_t type=0,role=0,ready=0;int8_t slot=-1;uint16_t actor_slot=0;uint64_t frame[2]={0,0},next[2]={0,0};
    (void)rd(actor+0xd0,&flags,4);(void)rd(actor+0xb4,&type,1);(void)rd(local.object+0x30,&role,1);(void)rd(local.object+0x48,&ready,1);
    (void)rd(local.object+0x1d8,&slot,1);(void)rd(actor+0x28e,&actor_slot,2);
    if(c->x[29])(void)rd(c->x[29],frame,16);if(frame[0])(void)rd(frame[0],next,16);
    int r=xcx_native_player_binding_attach(1,&binding,c,actor,&b,rd,resolve);
    /* V219: a guard rejection made no write and no native call; it is tried
       again at the next update (logged the first times) instead of leaving
       the Skell unattached for the session. */
    static unsigned attach_refusals;
    if(r==XCX_NATIVE_PLAYER_BINDING_GUARD) {
        if(attach_refusals<8 || !(attach_refusals&255))
            rt_log("native skell: local Skell attach not yet possible (%s; actor type %u slot %u flags %08x holder %llx/%llx component %llx; frames %llx/%llx); retried at the next update, attempt %u",
                xcx_native_player_binding_guard(),type,actor_slot,flags,(unsigned long long)field(actor,0x1c8),
                (unsigned long long)field(actor,0x1d0),(unsigned long long)b.component,
                (unsigned long long)frame[1],(unsigned long long)next[1],attach_refusals+1);
        attach_refusals++;
        memset(&binding,0,sizeof binding);
        return;
    }
    rt_log("native skell: local Skell attach result %d phase %u component %llx (before %llx); actor type %u slot %u flags %08x holder %llx/%llx; object local %u ready %u slot %d; x19 %s; frames %llx/%llx; world reset %u, after %u refusal(s)",
        r,binding.phase,(unsigned long long)binding.binding.component,(unsigned long long)b.component,type,actor_slot,flags,
        (unsigned long long)field(actor,0x1c8),(unsigned long long)field(actor,0x1d0),role,ready,(int)slot,
        c->x[19]==actor?"actor":"other",(unsigned long long)frame[1],(unsigned long long)next[1],world_resets,attach_refusals);
    attach_refusals=0;
}

/* Remote Skell objects: the original allocator's object, owned by the other
   peer, mapped from the sender's slot 0 to party slot 1 before 0x438580
   posts the original creation event. */
static unsigned post_reads,mapped;
int xcx_native_skell_post_read(Cpu *c) {
    if(!c || c!=kern_cpu() || !xcx_native_opaque_enabled())return 0;
    uint64_t object=c->x[0];uint8_t mine=1;int8_t slot=-1;uint64_t peer=field(object,0x28);
    if(field(object,0)!=SKELL_VTABLE || field(object,8)!=object || !rd(object+0x30,&mine,1) ||
       !rd(object+0x1d8,&slot,1))return 0;
    uint8_t revision=0,seen=0;(void)rd(object+0x621,&revision,1);(void)rd(object+0x1b48+0x75,&seen,1);
    if(post_reads<24){post_reads++;
        rt_log("native skell: post-read object %llx id %llx peer %llx local %u slot %d revision %u/%u",
            (unsigned long long)object,(unsigned long long)field(object,0x20),(unsigned long long)peer,mine,(int)slot,revision,seen);}
    if(mine || (peer!=1 && peer!=2))return 0;
    /* V210: pin each received Skell object once (as the type-3 reader pins
       the remote player's), for the receiver's per-tick original update. */
    uint64_t control=field(object,0x10),id=field(object,0x20);int known=0;
    for(unsigned i=0;i<remote_count;i++)if(remote[i].object==object)known=1;
    if(!known && remote_count<4 && object==control+0x20 && id) {
        Cpu before=*c;
        if(call(c,MAIN(0x1732d30),1,control,0,0)==control) {
            remote[remote_count].object=object;remote[remote_count].control=control;remote[remote_count].id=id;remote_count++;
            uint8_t may_fly=255;(void)rd(object+0x619,&may_fly,1);
            rt_log("native skell: remote Skell object %llx of peer %llx pinned for its original update; received may-fly bit %u (object +0x619)",
                (unsigned long long)id,(unsigned long long)peer,may_fly);
        }
        *c=before;
    }
    /* V288: an object this hook already mapped is marked by its id; with a
       slot other than 1 the number alone no longer tells a mapped object
       from a sender's. The original setter 0x438378 writes nothing when
       the slot is already the wanted one. */
    /* V311: the other game's player's Skell (sender slot 0) goes to the slot
       its player holds here; a companion's Skell (sender slot 1 to 3) goes to
       the slot this game gave that companion (coop_native_companions.h). An
       object that was mapped keeps its slot. */
    unsigned target=0;
    for(unsigned i=0;i<remote_count;i++)if(remote[i].object==object) {
        remote[i].reads++;
        if(!remote[i].mapped_slot) {
            remote[i].sender_slot=(int)slot;remote[i].sender_known=1;   /* V332: not mapped yet, so this is its owner's slot */
            remote[i].mapped_slot=slot==0?RS:xcx_native_companions_local_slot((int)slot);
        }
        target=remote[i].mapped_slot;
    }
    if(!target){if(slot==(int)RS || slot!=0)return 0;target=RS;}
    if(slot==(int)target)return 0;
    Cpu saved=*c;
    (void)call(c,MAIN(0x438378),2,object,target,0);
    *c=saved;
    int8_t after=-1;(void)rd(object+0x1d8,&after,1);
    if(mapped<8){mapped++;
        rt_log("native skell: remote Skell object %llx of peer %llx mapped from sender slot %d to party slot %u (now %d) before the original creation event",
            (unsigned long long)field(object,0x20),(unsigned long long)peer,(int)slot,target,(int)after);}
    return 0;
}
