#include "coop_native_admission.h"
#include "coop_native_session.h"
#include "coop_native_fast_travel.h"
#include "coop_native_enemy_action.h"
#include "coop_native_cost.h"
#include <stdio.h>
#include <math.h>
#include "coop_native_player_flow.h"
#include "coop_native_player_creation.h"
#include "coop_native_party_slot.h"
#include "coop_native_companions.h"
/* V288: the party slot index the other game's player holds on this game
   (coop_native_party_slot.h). 1 until a reservation chooses another. */
static unsigned remote_slot=1;
static unsigned host_join_slot;
unsigned xcx_native_player_flow_slot(void){return remote_slot;}
#define REMOTE_ENTRY (0xc+0x14*remote_slot)
#include "coop_native_rebind_gate.h"
#include "coop_native_strip_ids.h"
#include "coop_native_removal_gate.h"
#include "coop_native_players.h"
#include "coop_native_player_slot.h"
#include "coop_native_player_packet.h"
#include "coop_native_player_pending.h"
#include "coop_native_enemy_wire.h"
#include "coop_native_enemies.h"
#include "coop_native_enemy_receive.h"
#include "coop_native_combat_runtime.h"
#include "coop_native_session_roster.h"
#include "coop_native_session_transport.h"
#include "coop_local_backend.h"
#include "coop_area_gate.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include "coop_native_enemy_spec.h"
#include "coop_native_skell.h"
#include <stdatomic.h>
#include <string.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define SDK(x) (MOD_SDK_BASE+UINT64_C(x))
typedef struct BattleSample {
    uint64_t component,battle,owner;
    uint32_t handle;
    int32_t scalar_max,hp,hp_max;
} BattleSample;
typedef struct BattleReportKey {
    const char *term,*player_term;
    unsigned sample,requested;
} BattleReportKey;
typedef struct BattleProbe {
    BattleSample samples[2];
    uint64_t actor,object,control,id,vtable[2];
    uint32_t handle;
    unsigned outbound,requested,valid[2];
    const char *player_term;
} BattleProbe;
static struct {
    unsigned enabled,initialized,closing,fault,attempted,ready,unregistered,dispatching,enemy_dispatch;
    unsigned enemy_untracked;   /* passthrough: enemy records dispatched without our staging */
    unsigned refusal_reports[2];
    unsigned battle_reports[2];
    BattleReportKey battle_reported[2][8];
    const char *reported_refusal[2];
    unsigned role,last_slot_phase,dispatch_notifications,resource_logs;
    uint64_t owner,tls,thread,controller,session,manager,interface,local_object,local_control,local_id;
    uint64_t remote_object,remote_control,remote_id,remote_actor,last_log,dispatch_id;
    uint64_t dispatch_child,dispatch_control,positive_ms;
    uint32_t master_handle,remote_handle,prior_remote_handle,reported_pending;
    XcxCoopAreaSnapshot area;
    XcxNativePlayerSlotState slot;
    XcxNativePlayerBaseline tx,rx,next;
    XcxNativePlayerPendingHistory sent,received;
    XcxNativeEnemyWireNext enemy_next;
    /* Milestone 1 step 2: one history per shared enemy slot. */
    XcxNativePlayerPendingHistory enemy_sent_s[XCX_NATIVE_ENEMY_SLOTS],enemy_received_s[XCX_NATIVE_ENEMY_SLOTS],
        enemy_retired_sent_s[XCX_NATIVE_ENEMY_SLOTS],enemy_retired_received_s[XCX_NATIVE_ENEMY_SLOTS];
    uint64_t dispatch_enemy_id;
    uint64_t *scratch;
    const char *refusal;
    struct {
        const char *term;
        uint32_t handle,source,remaining,duration,angle,definition;
        unsigned sample,slot,state,local;
    } status_refusal;
    unsigned withheld_reports[2],roster_admitted;
    const char *withheld_reason[2];
    uint64_t withheld_count[2];
} flow;
static atomic_flag lock=ATOMIC_FLAG_INIT;
static int rd(uint64_t p,void *v,size_t n) {
    return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);
}
static uint64_t field(uint64_t p,unsigned off) {
    uint64_t v=0;if(p>=0x10000 && !(p&7) && p<RT_ADDRESS_LIMIT-0x10000)(void)rd(p+off,&v,8);return v;
}
static uint32_t word(uint64_t p,unsigned off) {uint32_t v=0;(void)rd(p+off,&v,4);return v;}
static uint64_t resolve(uint32_t h) {
    uint8_t ready=0;uint32_t g=0;uint64_t actor=0;
    if(!(h&0x7ffffu) || !rd(MAIN(0x1df58c0),&ready,1) || !(ready&1))return 0;
    uint64_t p=MAIN(0x1dc1868)+(uint64_t)((h>>19)&0xfff)*0x18;if(h&0x80000000u)p+=0x1a028;
    if(!rd(p+0x20,&g,4) || g!=(h&0x7ffffu) || !rd(p+0x10,&actor,8))return 0;return actor;
}
static uint64_t call(Cpu *c,uint64_t fn,unsigned n,uint64_t a,uint64_t b,uint64_t d,uint64_t e,uint64_t f,uint64_t x8) {
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    if(x8)c->x[8]=x8;
    uint64_t result=rt_call(c,fn,(int)n,a,b,d,e,f);*c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return result;
}
static void fault(const char *why) {
    if(!flow.fault)rt_log("native remote player: quarantined: %s; no retry",why);flow.fault=1;
}
static int owner(Cpu *c) {
    return c && c==kern_cpu() && c->thread && flow.owner==plat_thread_id() && flow.tls==c->tpidr &&
        flow.thread==(uint64_t)(uintptr_t)c->thread && field(flow.controller,0x18)==flow.session &&
        field(flow.session,0x78)==flow.manager && field(flow.controller,0x10f0)==flow.interface &&
        field(flow.interface,0)==MAIN(0x1c55fe8) && field(flow.local_object,0x10)==flow.local_control;
}
static int relaxed_flow(void);
static int world(void) {
    XcxCoopAreaSnapshot a={0};uint64_t master=resolve(flow.master_handle),now=plat_now_ms();
    /* Passthrough: the 250 ms liveness sample is a readiness rule, not
       identity; a frame hitch (V178 startup: 573 ms shader frames) made this
       false, the PRE gate refused a carrier as a world rebind and the backend
       closed the session. The master, party slot and area must still match. */
    int fresh=flow.positive_ms && now>=flow.positive_ms && now-flow.positive_ms<=250;
    return (fresh || (flow.positive_ms && xcx_native_passthrough())) &&
        master && word(MAIN(0x1df58d0),0xc)==flow.master_handle &&
        !(word(master,0xd0)&((1u<<6)|(1u<<16))) &&
        xcx_coop_observe_area(MOD_MAIN_BASE,rd,&a) && !memcmp(&a,&flow.area,sizeof a);
}
int xcx_native_player_flow_ready(void) {
    if(!flow.enabled || atomic_flag_test_and_set_explicit(&lock,memory_order_acquire))return 0;
    int ready=flow.initialized && flow.ready && !flow.closing && !flow.fault &&
        flow.slot.phase==XCX_NATIVE_SLOT_RESERVED && owner(kern_cpu()) && world() &&
        flow.remote_handle && resolve(flow.remote_handle)==flow.remote_actor &&
        field(flow.remote_actor,0x1c8)==flow.remote_object &&
        field(flow.remote_actor,0x1d0)==flow.remote_control;
    atomic_flag_clear_explicit(&lock,memory_order_release);return ready;
}
int xcx_native_player_flow_status_history(Cpu *c,uint64_t object,uint64_t control,
    uint64_t id,unsigned *mask) {
    if(mask)*mask=0;
    if(!mask || !flow.enabled || atomic_flag_test_and_set_explicit(&lock,memory_order_acquire))return 0;
    int ready=flow.initialized && flow.ready && !flow.closing && !flow.fault &&
        !flow.dispatching && flow.slot.phase==XCX_NATIVE_SLOT_RESERVED &&
        object==flow.local_object && control==flow.local_control && id && id==flow.local_id &&
        owner(c) && world() && flow.tx.valid==1 && flow.tx.native_id==id &&
        flow.tx.peer_id==flow.role && !flow.tx.wire_slot && (relaxed_flow()?flow.tx.values[997]!=0:flow.tx.values[997]==1) &&
        flow.tx.effect_seen<=1 && flow.tx.effect_second_seen<=1 && flow.tx.effect_third_seen<=1 &&
        /* V254: in passthrough the rows are tracked as sent (a later row may
           have been sent without an earlier one); the order terms below
           belonged to the value admission that no longer runs there. */
        (xcx_native_passthrough() || ((!flow.tx.effect_second_seen || flow.tx.effect_seen) &&
        (!flow.tx.effect_third_seen || flow.tx.effect_second_seen)));
    if(ready)*mask=flow.tx.effect_seen | (flow.tx.effect_second_seen<<1) | (flow.tx.effect_third_seen<<2);
    atomic_flag_clear_explicit(&lock,memory_order_release);return ready;
}
static int combat_held(const char **why,const char *gate){if(why)*why=gate;return 0;}
static int combat_player(uint64_t actor,uint32_t handle,uint64_t object,uint64_t control,uint64_t id,int local,const char **why) {
    uint8_t type=0,cleanup=0,enabled=0,gate=1,own=0,ready=0,removed=2;uint16_t kind=0;
    uint64_t strong=UINT64_MAX,record=field(object,0x38),record_control=field(object,0x40);
    uint64_t component=field(actor,0x1d8);uint32_t flags=0;
    if(!(actor && resolve(handle)==actor && word(actor,0x130)==handle &&
        rd(actor+0xb4,&type,1) && type==2 && rd(actor+0xd0,&flags,4) &&
        !(flags&(1u<<16)) && !!(flags&(1u<<6))==!local &&
        rd(actor+0xd6,&cleanup,1) && !(cleanup&6)))return combat_held(why,local?"local actor generation/role/lifecycle":"remote actor generation/role/lifecycle");
    if(!(field(actor,0x1c8)==object && field(actor,0x1d0)==control && object==control+0x20 &&
        field(control,0)==(local?MAIN(0x1c563a0):MAIN(0x1c56a38)) && rd(control+8,&strong,8) && strong<=0x100000))
        return combat_held(why,local?"local holder/control":"remote holder/control");
    if(!(field(object,0)==MAIN(0x1c55b88) && field(object,8)==object && field(object,0x10)==control &&
        field(object,0x18)==flow.manager+0x28 && field(object,0x20)==id))return combat_held(why,local?"local object identity":"remote object identity");
    if(!(field(object,0x28)==(local?flow.role:3-flow.role) && rd(object+0x30,&own,1) && own==local))
        return combat_held(why,local?"local object ownership":"remote object ownership");
    /* Native43f320 local registration sets this byte; received bafe20 typed
       publication and123af0 attachment leave it zero. It is not actor ready. */
    if(!(rd(object+0x48,&ready,1) && ready==local))return combat_held(why,local?"local object registration byte":"remote object registration byte");
    if(!(record && record_control && record==record_control+0x20 &&
        field(record,0)==id && rd(record_control+8,&strong,8) && strong<=0x100000 &&
        rd(record+8,&kind,2) && kind==3 && rd(record+0xc,&removed,1) && !(removed&2)))return combat_held(why,local?"local registration":"remote registration");
    if(!(field(component,0)==MAIN(0x1c33958) && word(component,8)==handle && field(component,0x10)==actor &&
        rd(component+0x60,&enabled,1) && enabled==1 && rd(component+0x20,&gate,1) && !gate))return combat_held(why,local?"local component":"remote component");
    return 1;
}
int xcx_native_player_flow_combat_inspect(Cpu *c,XcxNativePlayerCombatBinding *out,const char **why) {
    if(out)memset(out,0,sizeof *out);
    if(why)*why="player binding accepted";
    /* This owner-thread accessor also runs inside the existing flow lock.
       Acquiring it again would reject every property-bearing combat packet. */
    if(!out || !flow.enabled || !flow.initialized || !flow.ready)return combat_held(why,"player flow not ready");
    if(flow.closing || flow.fault)return combat_held(why,"player flow closing/fault");
    if(flow.slot.phase!=XCX_NATIVE_SLOT_RESERVED)return combat_held(why,"player reserved slot");
    if(!owner(c))return combat_held(why,"player owner Cpu/thread/session");
    if(!world())return combat_held(why,"player world/master lease");
    if((flow.role!=1 && flow.role!=2) || !flow.local_id || !flow.remote_id ||
       (flow.local_id>>48)!=flow.role || (flow.remote_id>>48)!=3-flow.role)return combat_held(why,"player native IDs");
    uint64_t master=resolve(flow.master_handle);
    if(!combat_player(master,flow.master_handle,flow.local_object,flow.local_control,flow.local_id,1,why) ||
       !combat_player(flow.remote_actor,flow.remote_handle,flow.remote_object,flow.remote_control,flow.remote_id,0,why))return 0;
    *out=(XcxNativePlayerCombatBinding){.controller=flow.controller,.session=flow.session,
        .local_id=flow.local_id,.remote_id=flow.remote_id,.local_actor=master,.remote_actor=flow.remote_actor,
        .local_handle=flow.master_handle,.remote_handle=flow.remote_handle,.role=flow.role};return 1;
}
int xcx_native_player_flow_combat_binding(Cpu *c,XcxNativePlayerCombatBinding *out) {
    return xcx_native_player_flow_combat_inspect(c,out,NULL);
}
/* Passthrough (experimental): one overridden packet-gate gameplay refusal. */
static int pass(const char *why){static unsigned notes;return xcx_native_passthrough_note(&notes,"packet gate",why);}
void xcx_native_player_flow_register(int enabled) {
    flow.enabled=!!enabled;
    xcx_native_roster_passthrough=flow.enabled && xcx_native_passthrough();
    xcx_native_opaque_enable(xcx_native_roster_passthrough);   /* V209: Skell objects (registry section 11) */
    xcx_native_enemy_action_open=xcx_native_roster_passthrough;
    if(xcx_native_roster_passthrough)
        rt_log("native passthrough EXPERIMENT: custom gameplay refusals are logged and passed to the original multiplayer code; framing, identity, ownership, memory and native queue checks stay");
    if((!xcx_native_session_transport_players(enabled) ||
        !xcx_native_session_transport_enemies(enabled && xcx_native_enemy_wire_enabled()) ||
        !xcx_native_session_transport_events(xcx_native_roster_passthrough)) && enabled) {
        flow.enabled=0;rt_log("native remote player: transport already initialized; disabled");
    }
    if(flow.enabled && relaxed_flow()) {
        xcx_native_player_packet_relaxed_marker(1);
        xcx_native_player_pending_set_queue_limit(256);
        xcx_native_player_packet_relaxed_fragments(1);
        xcx_native_player_pending_set_fragments(1);
        rt_log("native remote player: relaxed admission: native property queue scan bound 256 entries; "
            "multi-fragment publications and status rows up to %u admitted",(unsigned)XCX_NATIVE_PLAYER_ROWS_MAX);
    }
}
/* Original controller pool uses 256 nodes and a one-based free-index stack.
   Require a drained pool and enough validated entries for this bounded call. */
/* Diagnostic only (V111): the first failing capacity term and its values. */
static void capacity_log(const char *term,unsigned needed,const uint32_t *counts,const uint16_t *links,uint32_t world_count){
    static const char *last;static unsigned reports;static uint64_t last_ms;uint64_t now=plat_now_ms();
    if(reports>=64 || (term==last && now-last_ms<2000))return;
    reports++;last=term;last_ms=now;
    rt_log("native remote player: command capacity refused: %s needed %u free %u used %u links %u/%u world-list %u paused %d",
        term,needed,counts?counts[0]:0,counts?counts[1]:0,links?links[0]:0,links?links[1]:0,world_count,
        xcx_native_players_paused_since(now));
}
static int capacity(unsigned needed) {
    /* Step 3: a carrier of many shared enemies needs more than 5 commands
       (V145: 8); the pool holds 256. */
    /* V223: a carrier may hold more than 16 records (up to 44 enemy deltas
       fit); the bound here was 24 commands. It is now what the checks below
       can hold at all: the world list has 64 entries (world_count term). */
    enum { COMMANDS_MAX=63 };
    uint32_t counts[2]={0},again[2],world_count=0;uint16_t links[2]={0},indices[COMMANDS_MAX],repeat[COMMANDS_MAX];
    uint64_t environment=field(flow.controller,8);
    if(!needed || needed>COMMANDS_MAX){capacity_log("commands needed",needed,NULL,NULL,0);return 0;}
    /* V188 (relaxed/passthrough; audit 2026-11-19 item 3): the original pool
       (reset 0x45c91c) is a one-based stack of free node indices at +0x81f0
       with free/used counts at +0x83f4 adding up to 256; a pool with nodes in
       use is a normal state. The memory-safety requirement is a consistent
       pool with enough free nodes, read from the stack's actual top (V187
       manual: 'not drained' with 255 free and 1 used held the guest's carrier
       of 14 new enemies, so they never appeared and every later carrier
       naming them failed framing). Strict keeps the drained-pool rule. */
    int relaxed=relaxed_flow();unsigned top=0;
    if(!rd(flow.controller+0x83f4,counts,8) || !xcx_native_player_pool_top(counts[0],counts[1],needed,relaxed,&top)){
        capacity_log(relaxed?"controller pool short":"controller pool not drained",needed,counts,NULL,0);return 0;}
    if(!rd(flow.controller+0x21e2,links,4) || links[0] || links[1]){capacity_log("controller links",needed,counts,links,0);return 0;}
    if(!environment || !rd(environment+0xc98,&world_count,4) || world_count>64-needed){
        capacity_log("world list",needed,counts,links,world_count);return 0;}
    for(unsigned i=0;i<needed;i++) {
        unsigned char node[0x60];
        if(!rd(flow.controller+0x81f0+2*(top-i),&indices[i],2) || !indices[i] || indices[i]>256 ||
           !rd(flow.controller+0x2190+0x60*indices[i],node,sizeof node))return 0;
        for(unsigned j=0;j<i;j++)if(indices[j]==indices[i])return 0;
    }
    for(unsigned i=0;i<needed;i++)
        if(!rd(flow.controller+0x81f0+2*(top-i),&repeat[i],2) || repeat[i]!=indices[i])return 0;
    return rd(flow.controller+0x83f4,again,8) && !memcmp(counts,again,8);
}
static int relaxed_flow(void);
/* Relaxed admission, host only: a local world reset retires the spawned enemy
   natively, but its already queued TX publications and the guest's in-flight
   acknowledgements of them remain (V140: 256+ consecutive refusals wedged the
   guest-to-host stream). That retired type4 object is still this host's own
   pinned identity, so it stays an allowed queue/ACK object with the history
   of what was actually published for it. The current enemy's history starts
   empty for its new identity. */
static uint64_t retired_enemy(int local) {
    /* Host: its own TX queue (local publications). Guest: its RX queue of the
       host's publications, for an enemy identity the host replaced. */
    if(!relaxed_flow() || (flow.role!=1 && flow.role!=2) || local!=(flow.role==1))return 0;
    uint64_t id=flow.role==1?xcx_native_enemies_retired_id():xcx_native_enemy_receive_retired_id();if(!id)return 0;
    XcxNativePlayerPendingHistory *current=flow.role==1?&flow.enemy_sent_s[xcx_native_enemy_slot()]:&flow.enemy_received_s[xcx_native_enemy_slot()];
    XcxNativePlayerPendingHistory *retired=flow.role==1?&flow.enemy_retired_sent_s[xcx_native_enemy_slot()]:&flow.enemy_retired_received_s[xcx_native_enemy_slot()];
    if(current->count && current->native_id==id) {
        *retired=*current;memset(current,0,sizeof *current);
        rt_log("native remote player: enemy %llx retired by a world reset or host replacement; %u sequences kept for in-flight acknowledgements",
            (unsigned long long)id,retired->count);
    }
    return id;
}
static size_t add_retired_enemy(int local,XcxNativePlayerPendingObject *objects,size_t count) {
    uint64_t id=retired_enemy(local);if(!id || count>=XCX_NATIVE_PLAYER_PENDING_OBJECTS)return count;
    for(size_t i=0;i<count;i++)if(objects[i].native_id==id)return count;
    const XcxNativePlayerPendingHistory *retired=flow.role==1?&flow.enemy_retired_sent_s[xcx_native_enemy_slot()]:&flow.enemy_retired_received_s[xcx_native_enemy_slot()];
    objects[count++]=(XcxNativePlayerPendingObject){id,4,retired->count && retired->native_id==id?retired:NULL};return count;
}
/* Milestone 1 step 2: the shared enemy id of slot s named by this carrier
   (records, ACKs or controls), or 0. With one slot: the carrier's enemy id. */
static uint64_t carrier_slot_id(const XcxNativeJointPacket *j,unsigned s) {
    if(!j)return 0;
    if(xcx_native_enemy_slots()<=1)return s?0:j->enemy_id;
    /* The slot's bound enemy (host: spawned; guest: received). The native
       TX/RX queues hold nodes of every shared enemy, not only the ones this
       carrier names (V124: every other enemy's node was "unpinned"). */
    if(s<XCX_NATIVE_ENEMY_SLOTS && xcx_native_enemy_spec_table.slot[s].id)return xcx_native_enemy_spec_table.slot[s].id;
    for(unsigned i=0;i<j->enemy_record_count+j->enemy.ack_count+j->enemy.control_count;i++) {
        uint64_t id=i<j->enemy_record_count?j->enemy_records[i].native_id:
            i<j->enemy_record_count+j->enemy.ack_count?j->enemy.acks[i-j->enemy_record_count].native_id:
            j->enemy.controls[i-j->enemy_record_count-j->enemy.ack_count].native_id;
        if(id && xcx_native_enemy_wire_slot(id,j)==(int)s)return id;
    }
    return 0;
}
/* Pending objects of every shared enemy slot: the carrier's id for that slot
   (when included) with the slot's history, then the slot's retired identity. */
static size_t add_enemy_objects(int local,int include,const XcxNativeJointPacket *j,
    XcxNativePlayerPendingObject *objects,size_t count) {
    unsigned slots=xcx_native_enemy_slots();
    for(unsigned s=0;s<slots;s++) {
        unsigned previous=xcx_native_enemy_slot_select(s);
        uint64_t id=include?carrier_slot_id(j,s):0;
        if(id && count<XCX_NATIVE_PLAYER_PENDING_OBJECTS)
            objects[count++]=(XcxNativePlayerPendingObject){id,4,local?&flow.enemy_sent_s[s]:&flow.enemy_received_s[s]};
        count=add_retired_enemy(local,objects,count);
        xcx_native_enemy_slot_select(previous);
    }
    return count;
}
static void pending_refused(const char *where) {
    static const char *last_reason,*last_where;static uint64_t last_id;static unsigned reports;
    uint64_t id=0;unsigned sequence=0;const char *why=xcx_native_player_pending_reason(&id,&sequence);
    if(why==last_reason && where==last_where && id==last_id)return;
    if(reports>=32)return;
    reports++;last_reason=why;last_where=where;last_id=id;
    unsigned node_size=0;const unsigned char *node=xcx_native_player_pending_reason_node(&node_size);
    char hex[2*0x48+1]="-";for(unsigned i=0;i<node_size && i<0x48;i++)snprintf(hex+2*i,3,"%02x",node[i]);
    rt_log("native remote player: %s refused: %s id %llx sequence %u (local %llx remote %llx enemy-wire %llx retired %llx skipped %u) node %s",
        where,why,(unsigned long long)id,sequence,(unsigned long long)flow.local_id,(unsigned long long)flow.remote_id,
        (unsigned long long)xcx_native_enemy_wire_id(),
        (unsigned long long)(flow.role==1?xcx_native_enemies_retired_id():xcx_native_enemy_receive_retired_id()),
        xcx_native_player_pending_retired_skips(),hex);
}
/* Relaxed: queue nodes of the enemy a world reset retired are passed over by
   the pending scans (see coop_native_player_pending.h). */
static void pending_retired(void){
    uint64_t id=0;unsigned slots=xcx_native_enemy_slots();
    for(unsigned s=0;s<slots;s++) {
        unsigned previous=xcx_native_enemy_slot_select(s);
        uint64_t retired=relaxed_flow()?(flow.role==1?xcx_native_enemies_retired_id():
            flow.role==2?xcx_native_enemy_receive_retired_id():0):0;
        xcx_native_enemy_slot_select(previous);
        /* The pending module keeps a set; 0 (no slot retired anything) clears it. */
        if(retired){id=retired;xcx_native_player_pending_set_retired(retired);}
    }
    /* Milestone 2: dead natural enemies (host: its own; guest: followed). */
    {uint64_t dead[XCX_NATIVE_RETIRED_IDS];unsigned d=flow.role==1?xcx_native_enemies_natural_dead_ids(dead,XCX_NATIVE_RETIRED_IDS):
        flow.role==2?xcx_native_enemy_receive_natural_dead_ids(dead,XCX_NATIVE_RETIRED_IDS):0;
     for(unsigned i=0;i<d;i++)xcx_native_player_pending_set_dead(dead[i]);}
    /* Step 3: natural enemies the host refused to adopt are retired too. */
    if(relaxed_flow() && flow.role==1){
        uint64_t rejected[XCX_NATIVE_RETIRED_IDS];unsigned n=xcx_native_enemies_rejected_ids(rejected,XCX_NATIVE_RETIRED_IDS);
        for(unsigned i=0;i<n;i++)if(rejected[i]){id=rejected[i];xcx_native_player_pending_set_retired(rejected[i]);}
    }
    static uint64_t reported;static unsigned last_skips;
    if(!id)xcx_native_player_pending_set_retired(0);
    unsigned skips=xcx_native_player_pending_retired_skips();
    if(id && skips!=last_skips && reported!=id){reported=id;
        rt_log("native remote player: pending scans pass over queue nodes of retired enemy %llx",(unsigned long long)id);}
    last_skips=skips;
}
static int joint_pending(uint64_t child,uint64_t control,unsigned direction,
    const XcxNativePlayerPacket *p,const XcxNativeJointPacket *j,XcxNativePlayerPropertyAck *acks) {
    XcxNativePlayerPendingObject objects[XCX_NATIVE_PLAYER_PENDING_OBJECTS];size_t count=0;
    int local=direction==XCX_NATIVE_PLAYER_ACK_RECEIVED;
    uint64_t player_id=local?flow.local_id:flow.remote_id;
    if(player_id)objects[count++]=(XcxNativePlayerPendingObject){player_id,3,local?&flow.sent:&flow.received};
    count=add_enemy_objects(local,(local && flow.role==1) || (!local && flow.role==2),j,objects,count);
    pending_retired();
    int r=xcx_native_player_pending_acks_many(child,control,direction,p,objects,count,acks,rd);
    if(!r)pending_refused(local?"acknowledgement of local publications":"acknowledgement of remote publications");
    return r;
}
static int enemy_history(int outbound,uint64_t child,uint64_t control,const XcxNativeJointPacket *j) {
    if(!j->enemy_record_count)return 1;
    unsigned slots=xcx_native_enemy_slots();
    for(unsigned s=0;s<slots;s++) {
        uint64_t id=carrier_slot_id(j,s);
        if(!id)continue;
        unsigned previous=xcx_native_enemy_slot_select(s);
        (void)retired_enemy(outbound); /* start the new identity's history after a replacement */
        /* History contains successful ID/sequence publications, not decoded value
           authority. Every enemy record was independently admitted before native
           delivery; this narrow view does not pass through player admission. */
        XcxNativePlayerPacket published={0};
        for(unsigned i=0;i<j->enemy_record_count;i++)if(j->enemy_records[i].native_id==id) {
            unsigned k=published.record_count++;
            published.records[k].native_id=id;
            published.records[k].sequence=j->enemy_records[i].sequence;
            published.records[k].kind=j->enemy_records[i].kind;
        }
        int ok=!published.record_count || xcx_native_player_pending_record(outbound?&flow.enemy_sent_s[s]:&flow.enemy_received_s[s],
            child,control,id,outbound?XCX_NATIVE_PLAYER_ACK_RECEIVED:XCX_NATIVE_PLAYER_ACK_SENT,&published);
        xcx_native_enemy_slot_select(previous);
        if(!ok)return 0;
    }
    return 1;
}
static int battle_held(const BattleProbe *p,const char *term,unsigned sample) {
    unsigned direction=!!p->outbound;
    /* Independent of the broader packet-reason deduplication: a transient
       sample mismatch must not hide a later living-state failure. Only new
       predicate/sample/request combinations are logged, at most8 per side.
       Every displayed native value is cached from the original reads. */
    for(unsigned i=0;i<flow.battle_reports[direction];i++) {
        const BattleReportKey *k=&flow.battle_reported[direction][i];
        if(k->term==term && k->player_term==p->player_term && k->sample==sample && k->requested==p->requested)return 0;
    }
    if(flow.battle_reports[direction]>=8)return 0;
    flow.battle_reported[direction][flow.battle_reports[direction]++]=
        (BattleReportKey){term,p->player_term,sample,p->requested};
    rt_log("native player battle refusal: ms %llu role %u outbound %u term %s player-term %s sample %u requested %u actor %llx handle %08x id %llx object %llx control %llx; cached reads only",
        (unsigned long long)plat_now_ms(),flow.role,direction,term,p->player_term?p->player_term:"none",sample,p->requested,
        (unsigned long long)p->actor,p->handle,(unsigned long long)p->id,
        (unsigned long long)p->object,(unsigned long long)p->control);
    for(unsigned i=0;i<2;i++) {
        const BattleSample *s=&p->samples[i];
        rt_log("native player battle sample: sample %u valid %02x component %llx battle %llx vtable %llx owner %llx handle %08x scalar-max %d hp %d hp-max %d; valid bits 1=route-attempt 2=vtable-attempt 4=handle-read 8=owner-read 16=scalar-read 32=hp-read 64=max-read",
            i,p->valid[i],(unsigned long long)s->component,(unsigned long long)s->battle,
            (unsigned long long)p->vtable[i],(unsigned long long)s->owner,s->handle,s->scalar_max,s->hp,s->hp_max);
    }
    return 0;
}
static int own_unbound(int outbound);
static int battle_maximums(int outbound,int allow_zero,int32_t *scalar_max,int32_t *body_hp_max) {
    BattleProbe p={0};p.outbound=!!outbound;p.requested=(scalar_max?1u:0u)|(body_hp_max?2u:0u);
    const char *mode=cfg_get("XCX_NATIVE_COMBAT"),*custom=cfg_get("XCX_COOP_MODE"),*session=cfg_get("XCX_NATIVE_SESSION");
    if(!mode || strcmp(mode,"living") || !custom || strcmp(custom,"off") || !session ||
       strcmp(session,flow.role==1?"host":"guest") || (!flow.ready && !own_unbound(outbound)))return battle_held(&p,"configuration",0);
    uint64_t actor=outbound?resolve(flow.master_handle):flow.remote_actor;
    uint32_t handle=outbound?flow.master_handle:flow.remote_handle;
    uint64_t object=outbound?flow.local_object:flow.remote_object;
    uint64_t control=outbound?flow.local_control:flow.remote_control;
    uint64_t id=outbound?flow.local_id:flow.remote_id;
    p.actor=actor;p.handle=handle;p.object=object;p.control=control;p.id=id;
    BattleSample *samples=p.samples;
    for(unsigned i=0;i<2;i++) {
        if(!owner(kern_cpu()))return battle_held(&p,"owner",i);
        if(!world())return battle_held(&p,"world",i);
        if(!id || (id>>48)!=(outbound?flow.role:3-flow.role))return battle_held(&p,"native-id",i);
        if(!combat_player(actor,handle,object,control,id,outbound,&p.player_term))return battle_held(&p,"player",i);
        samples[i].component=field(actor,0x1d8);samples[i].battle=field(actor,0x200);
        p.valid[i]|=1;
        /* Original106fd0/1d7064 constructs the player battle class;1ed56c
           attaches it at actor+200 and installs both owner fields. Its bank2
           maximum uses the original1ccb64 field, shared with the enemy class. */
        p.vtable[i]=field(samples[i].battle,0);p.valid[i]|=2;
        if(p.vtable[i]!=MAIN(0x1c32150))return battle_held(&p,"battle-vtable",i);
        if(!rd(samples[i].battle+8,&samples[i].handle,4))return battle_held(&p,"battle-handle-read",i);
        p.valid[i]|=4;
        if(samples[i].handle!=handle)return battle_held(&p,"battle-handle",i);
        if(!rd(samples[i].battle+0x10,&samples[i].owner,8))return battle_held(&p,"battle-owner-read",i);
        p.valid[i]|=8;
        if(samples[i].owner!=actor)return battle_held(&p,"battle-owner",i);
        if(scalar_max) {
            if(!rd(samples[i].battle+0x26c,&samples[i].scalar_max,4))return battle_held(&p,"scalar-read",i);
            p.valid[i]|=16;
            if(samples[i].scalar_max<=0)return battle_held(&p,"scalar-positive",i);
        }
        /* SEND retains exact publication proof after local depletion.
           RECEIVE permits zero only with the owned native defeat policy. */
        if(body_hp_max) {
            if(!rd(samples[i].battle+0x250,&samples[i].hp,4))return battle_held(&p,"hp-read",i);
            p.valid[i]|=32;
            if(!rd(samples[i].battle+0x254,&samples[i].hp_max,4))return battle_held(&p,"max-read",i);
            p.valid[i]|=64;
            if(samples[i].hp<0 || (!outbound && !allow_zero && !samples[i].hp))return battle_held(&p,"hp-positive",i);
            if(samples[i].hp_max<=0)return battle_held(&p,"max-positive",i);
            if(samples[i].hp>samples[i].hp_max)return battle_held(&p,"hp-bounded",i);
        }
    }
    if(memcmp(&samples[0],&samples[1],sizeof samples[0]))return battle_held(&p,"coherence",1);
    if(scalar_max)*scalar_max=samples[0].scalar_max;
    if(body_hp_max)*body_hp_max=samples[0].hp_max;
    return 1;
}
static uint32_t status_word(const unsigned char *p) {uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t status_pointer(const unsigned char *p) {uint64_t v;memcpy(&v,p,8);return v;}
static int status_definition(const unsigned char *p) {
    /* Original586d0's loaded definition18: slot10, ordinary effect21,
       five20s levels and one30s level, no resource or additional effects. */
    if(status_word(p)!=18 || p[4]!=10 || p[5]!=255 || p[6]!=1 || p[7] ||
       status_word(p+8) || status_word(p+0x24)!=21 || status_pointer(p+0x28))return 0;
    for(unsigned i=0;i<6;i++)if(status_word(p+12+4*i)!=(i==5?0x41f00000u:0x41a00000u))return 0;
    return 1;
}
static int status_free_definition(const unsigned char *p,unsigned definition,unsigned effect) {
    /* Captured source-free slot38 definitions81/effect78 and82/effect79:
       six5s levels, no resource pointer or additional effects. */
    if(status_word(p)!=definition || p[4]!=38 || p[5]!=255 || p[6] || p[7] ||
       status_word(p+8) || status_word(p+0x24)!=effect || status_pointer(p+0x28))return 0;
    for(unsigned i=0;i<6;i++)if(status_word(p+12+4*i)!=0x40a00000u)return 0;
    return 1;
}
static int status_self_definition(const unsigned char *p,unsigned definition,unsigned slot,unsigned effect) {
    /* V112 captured both self-source definitions, including the null resource.
       The ordinary native receiver/remote timer path was executed for both. */
    if(status_word(p)!=definition || p[4]!=slot || p[5]!=255 || p[6]!=2 || p[7] ||
       status_word(p+8) || status_word(p+0x24)!=effect || status_pointer(p+0x28))return 0;
    for(unsigned i=0;i<6;i++)if(status_word(p+12+4*i)!=(i==5?0x41f00000u:0x41a00000u))return 0;
    return 1;
}
static int status_bank(const unsigned char *bank,uint32_t handle,uint32_t source,int local,unsigned sample,int allow82,int allow81,int allow33,int allow36,
    uint64_t definitions) {
    flow.refusal="status18 bank owner handle";
    if(status_word(bank+8)!=handle)return 0;
    /* Original435c00 visits every populated slot. Even a clear snapshot may
       remove an old effect. Only explicitly owned definitions are admitted. */
    for(unsigned i=1;i<=62;i++) {
        const unsigned char *p=bank+0x10+0x88*i;uint32_t state=status_word(p+0x78);
        if(!state)continue;
        flow.refusal="status18 slot/state/identity";
        int row81=allow81 && i==38 && status_word(p+4)==81;
        int row82=allow82 && i==38 && status_word(p+4)==82;
        int row33=allow33 && i==23 && status_word(p+4)==33;
        int row36=allow36 && i==26 && status_word(p+4)==36;
        int source_free=row81||row82;
        int source_self=row33||row36;
        /* Relaxed (V108): every other populated slot is checked by structure
           only (V107 manual: Arts buffs such as definition75 in slot37 held
           every player record). The definition must index the loaded table;
           state, timers and angle stay within the original ranges. Slot10
           status18 keeps its enemy source check.
           V110: the captured 33/36/81/82 slots too. V109 manual: definition33
           in slot23 ran 40 s (overdrive-extended), not the captured 20 s, so
           the guest held its own publications - and the acknowledgements in
           them - until the host's reliable-expiry writer faulted. */
        /* Milestone 2: a shared natural enemy's own status18 (slot10) carries
           its level's parameters, not the scripted enemy's captured ones. Its
           source must still be this slot's shared enemy (identity); the rest
           is checked by structure, as every other relaxed slot. */
        int natural18=relaxed_flow() && xcx_native_enemy_slot_natural() && i==10 && status_word(p+4)==18;
        if(natural18 && (status_word(p)!=source || !source || status_word(p+8))) {
            flow.status_refusal.term="natural identity";flow.status_refusal.handle=handle;
            flow.status_refusal.source=status_word(p);flow.status_refusal.definition=18;
            flow.status_refusal.remaining=status_word(p+0x14);flow.status_refusal.duration=status_word(p+0x18);
            flow.status_refusal.angle=status_word(p+0x1c);flow.status_refusal.sample=sample;
            flow.status_refusal.slot=i;flow.status_refusal.state=state;flow.status_refusal.local=!!local;
            return 0;
        }
        if(relaxed_flow() && (natural18 || !(i==10 && status_word(p+4)==18))) {
            uint32_t definition=status_word(p+4),remaining=status_word(p+0x14),duration=status_word(p+0x18),angle=status_word(p+0x1c);
            if(state>4 || !definition || definition>=definitions || (remaining&0x7f800000u)==0x7f800000u ||
               (duration&0x7f800000u)==0x7f800000u || (angle&0x7fffffffu)>0x43340000u) {
                flow.status_refusal.term="relaxed structure";flow.status_refusal.handle=handle;
                flow.status_refusal.source=status_word(p);flow.status_refusal.definition=definition;
                flow.status_refusal.remaining=remaining;flow.status_refusal.duration=duration;
                flow.status_refusal.angle=angle;flow.status_refusal.sample=sample;
                flow.status_refusal.slot=i;flow.status_refusal.state=state;flow.status_refusal.local=!!local;
                return 0;
            }
            continue;
        }
        /* SEND validates what the original serializer can emit. The decoder
           already refuses every wire row outside these slot/definition pairs,
           so another populated local slot (for example a TP buff) is not in
           this publication. V61 manual Raijin held the whole carrier here. */
        if(local && !source_free && !source_self && !(i==10 && status_word(p+4)==18))continue;
        if((i!=10 && !source_free && !source_self) || state>4 || status_word(p)!=(source_free?0:source_self?handle:source) ||
           status_word(p+4)!=(row81?81u:row82?82u:row33?33u:row36?36u:18u) || status_word(p+8) || p[0xc]!=((source_free||source_self)?1:2)) {
            flow.status_refusal.term="identity";flow.status_refusal.handle=handle;
            flow.status_refusal.source=status_word(p);flow.status_refusal.definition=status_word(p+4);
            flow.status_refusal.remaining=status_word(p+0x14);flow.status_refusal.duration=status_word(p+0x18);
            flow.status_refusal.angle=status_word(p+0x1c);flow.status_refusal.sample=sample;
            flow.status_refusal.slot=i;flow.status_refusal.state=state;flow.status_refusal.local=!!local;
            return 0;
        }
        flow.refusal="status18 duration/angle";
        /* Local56f3c stores the expired residual before entering states3/4.
           SEND only verifies this bank and exact retained native TX bytes;
           the residual is not a wire field and is never consumed here.
           Keep RECEIVE nonnegative and preserve all native cleanup callbacks. */
        uint32_t remaining=status_word(p+0x14),duration=status_word(p+0x18),angle=status_word(p+0x1c);
        uint32_t duration_limit=source_free?0x40a00000u:0x41a00000u;
        int timer_valid=remaining<=duration_limit ||
            (local && (state==3 || state==4) && (remaining&0x80000000u) &&
             (remaining&0x7fffffffu)<=duration_limit);
        if(!timer_valid || duration!=duration_limit ||
           (angle&0x7fffffffu)>0x43340000u) {
            /* Diagnostics only: these bytes are already in the sampled bank.
               Keep the first failed predicate and raw IEEE words without
               another native read or floating-point conversion. */
            flow.status_refusal.term=!timer_valid?"remaining":duration!=duration_limit?"duration":"angle";
            flow.status_refusal.handle=handle;flow.status_refusal.source=source;
            flow.status_refusal.remaining=remaining;flow.status_refusal.duration=duration;flow.status_refusal.angle=angle;
            flow.status_refusal.sample=sample;flow.status_refusal.slot=i;flow.status_refusal.state=state;
            flow.status_refusal.definition=status_word(p+4);flow.status_refusal.local=!!local;return 0;
        }
        flow.refusal="status18 parameters/resources/role";
        if(status_word(p+0x2c)!=(row81?78u:row82?79u:row33?51u:row36?54u:21u) || status_word(p+0x30)!=(source_free?0:row36?0x41f00000u:0x41a00000u) ||
           status_word(p+0x38) || status_word(p+0x3c) || status_word(p+0x44) ||
           status_word(p+0x48) || status_word(p+0x50) || status_word(p+0x54) ||
           status_pointer(p+0x60) || status_pointer(p+0x68) || status_pointer(p+0x70) ||
           status_word(p+0x7c)!=(unsigned)!local)return 0;
        /* +80 is a wrapping application counter; +81 copies the received
           marker independently. Neither byte identifies native ownership. */
    }
    return 1;
}
static int status81_transition(const unsigned char *bank,const XcxNativePlayerPacket *packet,uint16_t previous){
    const unsigned char *current=bank+0x10+38*0x88;
    unsigned incoming_definition=0;
    for(unsigned i=0;i<packet->record_count;i++) {
        const XcxNativePlayerPropertyRecord *r=&packet->records[i];
        uint16_t distance=(uint16_t)(r->sequence-previous);
        /* Older/equal publications retain the original SDK no-reapply path.
           They still pass ordinary pure/history/resource/TX admission. */
        if(!distance || distance>=0x8000)continue;
        previous=r->sequence;
        const unsigned char *rows[3]={r->effect_row,r->effect_row_second,r->effect_row_third};
        for(unsigned k=0;k<3;k++)if(rows[k]) {
            unsigned id=status_word(rows[k]+16);
            if(id!=81 && id!=82)continue;
            flow.refusal="status81 mixed slot38 definitions";
            if(incoming_definition && incoming_definition!=id)return 0;
            incoming_definition=id;
            /* Original566e8 compares nested marker with+81, wire revision
               with+80, before ID/angle/state. A different ID with identical
               stamps is ignored, as is an absent/removing slot. Do not treat
               that packet as a successful fresh application or force reset. */
            if(current[0x81]!=1 || current[0x80]!=rows[k][72])continue;
            flow.refusal="status81 fresh row would not apply natively";
            unsigned state=status_word(current+0x78),angle=status_word(current+0x1c),next_angle=status_word(rows[k]+28);
            if((state!=1 && state!=2) || status_word(current+4)!=id ||
               (angle!=next_angle && ((angle|next_angle)&0x7fffffffu)))return 0;
        }
    }
    return 1;
}
/* Relaxed: while a world rebind re-creates the remote actor (flow.ready 0),
   the local player's own outgoing records are still checked against the live
   local actor of the current master. V93 manual: holding them (their checks
   asked for the remote actor) left the original publisher waiting for an
   acknowledgement of a publication that was never sent, so pose and HP
   stopped for the rest of the session while reliable actions still played. */
static int own_unbound(int outbound){return outbound && relaxed_flow() && !flow.ready && flow.initialized && !flow.closing;}
static int own_binding(int outbound,XcxNativePlayerCombatBinding *b){
    if(!own_unbound(outbound))return xcx_native_player_flow_combat_binding(kern_cpu(),b);
    memset(b,0,sizeof *b);
    if(!owner(kern_cpu()) || !world() || !flow.master_handle)return 0;
    b->local_actor=resolve(flow.master_handle);b->local_handle=flow.master_handle;b->local_id=flow.local_id;
    b->controller=flow.controller;b->session=flow.session;b->role=flow.role;
    static uint32_t reported;
    if(b->local_actor && reported!=flow.master_handle){reported=flow.master_handle;
        rt_log("native remote player: own outgoing records checked against local actor %llx (master %08x) while the remote actor is re-created",
            (unsigned long long)b->local_actor,flow.master_handle);}
    return b->local_actor!=0;
}
static int status_source_one(int outbound,int allow_zero,uint64_t *source_id,int require18,int require82,unsigned *allow82,
    int require81,unsigned *allow81,int require33,unsigned *allow33,int require36,unsigned *allow36,
    const XcxNativePlayerPacket *packet,uint16_t previous) {
    const char *mode=cfg_get("XCX_NATIVE_COMBAT"),*custom=cfg_get("XCX_COOP_MODE"),*session=cfg_get("XCX_NATIVE_SESSION");
    flow.refusal="status18 living mode";
    if(!mode || strcmp(mode,"living") || !custom || strcmp(custom,"off") || !session ||
       strcmp(session,flow.role==1?"host":"guest"))return 0;
    struct {
        uint64_t actor,component,battle,enemy_id,enemy_actor,enemy_battle,enemy_object,enemy_control,count,header[2];
        uint32_t handle,enemy_handle;int32_t hp,max_hp,enemy_hp;
        uint64_t effect_component,effect_classes[3];
        uint32_t effect_code[3][2];
        uint8_t ready,has82,has81,has33,has36;
        unsigned char effect_header[24],definition[48],definition82[48],definition81[48],definition33[48],definition36[48],bank[0x2190];
    } samples[2]={{0}};
    for(unsigned i=0;i<2;i++) {
        XcxNativePlayerCombatBinding players;
        flow.refusal="status player ownership";
        if(!own_binding(outbound,&players))return 0;
        samples[i].actor=outbound?players.local_actor:players.remote_actor;
        samples[i].handle=outbound?players.local_handle:players.remote_handle;
        if(!rd(samples[i].actor+0x1d8,&samples[i].component,8))return 0;
        samples[i].battle=field(samples[i].actor,0x200);
        uint64_t battle=samples[i].battle;
        flow.refusal="status18 player battle/positive HP";
        /* SEND only validates owned status resources and an exact retained
           native publication; it does not apply a status to this actor.
           The actor may have depleted after those bytes were published.
           Incoming zero HP additionally requires the native defeat policy. */
        if(field(battle,0)!=MAIN(0x1c32150) || word(battle,8)!=samples[i].handle ||
           field(battle,0x10)!=samples[i].actor || !rd(battle+0x250,&samples[i].hp,8) ||
           samples[i].hp<0 || (!outbound && !allow_zero && !samples[i].hp) || samples[i].max_hp<=0 ||
           samples[i].hp>samples[i].max_hp)return 0;
        flow.refusal="status18 definition readiness";
        if(!rd(MAIN(0x1e0b0e8),&samples[i].ready,1) || !(samples[i].ready&1))return 0;
        flow.refusal="status18 definition header";
        if(!rd(MAIN(0x1e02cc8),samples[i].header,16) || samples[i].header[0]!=MAIN(0x1c25360) ||
           samples[i].header[1]!=MAIN(0x1c25398))return 0;
        flow.refusal="status18 definition count";
        if(!rd(MAIN(0x1e08cd8),&samples[i].count,8) || samples[i].count<18 || samples[i].count>512)return 0;
        flow.refusal="status18 definition fields";
        if(!rd(MAIN(0x1e03008),samples[i].definition,48) || !status_definition(samples[i].definition))return 0;
        flow.refusal="status18 bank read";
        if(!rd(battle+0x358,samples[i].bank,sizeof samples[i].bank))return 0;
        /* Source-free82 and its pose-only history do not consume an enemy
           pointer. A temporarily applying enemy update must not block these
           player publications. Any18 history, incoming18 or active bank18
           still requires the original living enemy owner on both samples. */
        if(require18 || status_word(samples[i].bank+0x10+10*0x88+0x78)) {
            XcxNativeEnemyCombatBinding enemy;
            flow.refusal="status18 enemy source ownership";
            if(!(players.role==1?xcx_native_enemies_combat_binding:xcx_native_enemy_receive_combat_binding)(kern_cpu(),&enemy) ||
               !enemy.ready || !enemy.id || enemy.id!=xcx_native_enemy_wire_id() || (enemy.id>>48)!=1 ||
               enemy.controller!=players.controller || enemy.session!=players.session ||
               !enemy.handle || resolve(enemy.handle)!=enemy.actor || enemy.hp<=0 ||
               enemy.max_hp!=xcx_native_enemy_spec_max_hp() || enemy.hp>enemy.max_hp)return 0;
            samples[i].enemy_id=enemy.id;samples[i].enemy_actor=enemy.actor;samples[i].enemy_battle=enemy.battle;
            samples[i].enemy_object=enemy.object;samples[i].enemy_control=enemy.control;
            samples[i].enemy_handle=enemy.handle;samples[i].enemy_hp=enemy.hp;
        }
        const unsigned char *free_row=samples[i].bank+0x10+38*0x88;
        samples[i].has82=require82 || (status_word(free_row+0x78) && status_word(free_row+4)==82);
        samples[i].has81=require81 || (status_word(free_row+0x78) && status_word(free_row+4)==81);
        const unsigned char *self33=samples[i].bank+0x10+23*0x88,*self36=samples[i].bank+0x10+26*0x88;
        samples[i].has33=require33 || (status_word(self33+0x78) && status_word(self33+4)==33);
        samples[i].has36=require36 || (status_word(self36+0x78) && status_word(self36+4)==36);
        if(samples[i].has82) {
            flow.refusal="status82 definition count";
            if(samples[i].count<82)return 0;
            flow.refusal="status82 definition fields";
            if(!rd(MAIN(0x1e03c08),samples[i].definition82,48) || !status_free_definition(samples[i].definition82,82,79))return 0;
        }
        if(samples[i].has81) {
            flow.refusal="status81 definition count/fields";
            if(samples[i].count<81 || !rd(MAIN(0x1e03bd8),samples[i].definition81,48) ||
               !status_free_definition(samples[i].definition81,81,78))return 0;
        }
        if(samples[i].has33) {
            flow.refusal="status33 definition count/fields";
            if(samples[i].count<33 || !rd(MAIN(0x1e032d8),samples[i].definition33,48) ||
               !status_self_definition(samples[i].definition33,33,23,51))return 0;
        }
        if(samples[i].has36) {
            flow.refusal="status36 definition count/fields";
            if(samples[i].count<36 || !rd(MAIN(0x1e03368),samples[i].definition36,48) ||
               !status_self_definition(samples[i].definition36,36,26,54))return 0;
        }
        if(samples[i].has81 || samples[i].has33 || samples[i].has36) {
            /* Original57398 with null resource handles reaches the class37
               test. This exact owned player class35 skips that asset route;
               do not infer safety for another component or a resource result. */
            flow.refusal="status effect component owner/class";
            if(!rd(samples[i].actor+0x220,&samples[i].effect_component,8) ||
               samples[i].effect_component<0x10000 || samples[i].effect_component>=RT_ADDRESS_LIMIT-0x10000 ||
               (samples[i].effect_component&7) || !rd(samples[i].effect_component,samples[i].effect_header,24) ||
               status_pointer(samples[i].effect_header)!=MAIN(0x1c30978) ||
               status_word(samples[i].effect_header+8)!=samples[i].handle ||
               status_pointer(samples[i].effect_header+16)!=samples[i].actor ||
               !rd(MAIN(0x1c30978)+0x10,samples[i].effect_classes,24))return 0;
            static const unsigned classes[3]={9,0x34,0x35};
            for(unsigned k=0;k<3;k++) {
                uint64_t entry=samples[i].effect_classes[k];
                if(entry<MOD_MAIN_BASE || entry>=MAIN(0x1700000) || !rd(entry,samples[i].effect_code[k],8) ||
                   samples[i].effect_code[k][0]!=(0x52800000u|(classes[k]<<5)) ||
                   samples[i].effect_code[k][1]!=0xd65f03c0u)return 0;
            }
        }
        if(!status_bank(samples[i].bank,samples[i].handle,samples[i].enemy_handle,outbound,i,
            samples[i].has82,samples[i].has81,samples[i].has33,samples[i].has36,samples[i].count))return 0;
        if(!outbound && samples[i].has81 && !status81_transition(samples[i].bank,packet,previous))return 0;
    }
    flow.refusal="status18 changed during sample";
    if(memcmp(&samples[0],&samples[1],sizeof samples[0]))return 0;
    *source_id=samples[0].enemy_id;*allow82=samples[0].has82;*allow81=samples[0].has81;
    *allow33=samples[0].has33;*allow36=samples[0].has36;return 1;
}
/* Milestone 1 step 2: the status row's source is checked against each
   shared enemy slot's binding in turn; the first slot's refusal is kept. */
static uint64_t shared_ids[XCX_NATIVE_ENEMY_SLOTS];
static int held_shared_enemy(uint64_t source) {
    if(!source)return 0;
    unsigned n=xcx_native_enemy_wire_ids(shared_ids);
    for(unsigned i=0;i<n;i++)if(shared_ids[i]==source)return 1;
    return 0;
}
static int status_source(int outbound,int allow_zero,uint64_t *source_id,int require18,int require82,unsigned *allow82,
    int require81,unsigned *allow81,int require33,unsigned *allow33,int require36,unsigned *allow36,
    const XcxNativePlayerPacket *packet,uint16_t previous) {
    unsigned slots=xcx_native_enemy_slots();const char *first=NULL;
    const char *refused[XCX_NATIVE_ENEMY_SLOTS];unsigned refused_slot[XCX_NATIVE_ENEMY_SLOTS],n=0;
    for(unsigned slot=0;slot<slots;slot++) {
        if(!xcx_native_enemy_slot_active(slot))continue;
        unsigned prior_slot=xcx_native_enemy_slot_select(slot);
        int r=status_source_one(outbound,allow_zero,source_id,require18,require82,allow82,require81,allow81,require33,allow33,require36,allow36,packet,previous);
        xcx_native_enemy_slot_select(prior_slot);
        if(r)return r;
        if(!first)first=flow.refusal;
        if(n<XCX_NATIVE_ENEMY_SLOTS){refused[n]=flow.refusal;refused_slot[n++]=slot;}
    }
    /* Diagnostic: each slot's refusal when none admits (changed sets only). */
    static unsigned reports;static const char *last[XCX_NATIVE_ENEMY_SLOTS];static unsigned last_n;
    if(n && reports<12 && (n!=last_n || memcmp(last,refused,n*sizeof *refused))){
        reports++;last_n=n;memcpy(last,refused,n*sizeof *refused);
        char text[1024];size_t used=0;text[0]=0;
        for(unsigned k=0;k<n && used<sizeof text-80;k++)
            used+=(size_t)snprintf(text+used,sizeof text-used,"%s%u:%s",k?"; ":"",refused_slot[k],refused[k]?refused[k]:"-");
        rt_log("native remote player: status source refused by every shared enemy slot (%s) %s",outbound?"outbound":"inbound",text);
    }
    if(first)flow.refusal=first;
    return 0;
}
/* The remote component reapplies SDK bodyHP whenever it differs from battle
   HP. A queued defeat therefore needs a persistent zero property as well. */
static int sdk_zero_hp(uint64_t object,int *zero){
    struct { unsigned char body[8],selector; } samples[2]={{0}};
    for(unsigned i=0;i<2;i++)
        if(!rd(object+0x578,samples[i].body,8) || !rd(object+0x560,&samples[i].selector,1))return 0;
    if(memcmp(samples,samples+1,sizeof samples[0]))return 0;
    *zero=samples[0].body[0]==1 && samples[0].body[1]==samples[0].selector &&
          !status_word(samples[0].body+4);
    return 1;
}
static int defeat_projection(uint64_t fresh_defeat,const XcxNativePlayerPacket *p){
    if(!fresh_defeat)return 1;
    flow.refusal="defeat requires persistent zero HP";
    int zero=0;uint16_t sequence=flow.rx.last_sequence;
    if(fresh_defeat!=flow.remote_id || !flow.rx.valid || !sdk_zero_hp(flow.remote_object,&zero))return 0;
    for(unsigned i=0;i<p->record_count;i++){
        const XcxNativePlayerPropertyRecord *r=&p->records[i];
        uint16_t difference=(uint16_t)(r->sequence-sequence);
        if(!difference || difference>=0x8000)continue;
        sequence=r->sequence;
        if(r->key_mask&(1u<<7)){
            const unsigned char *v=r->values[7];
            if(!v || v[0]!=1 || status_word(v+4))return 0;
            zero=1;
        }
    }
    /* Value admission below still proves ID, selectors, padding and sequence.
       Native parsing stores key7 before the later queued-action tick. */
    return zero;
}
static int defeat_property_policy(int outbound,uint64_t fresh_defeat,int wire_zero,XcxNativePlayerPacketTicket *ticket,int *deferred_zero){
    uint64_t actor=outbound?resolve(flow.master_handle):flow.remote_actor;
    uint32_t handle=outbound?flow.master_handle:flow.remote_handle;
    uint64_t object=outbound?flow.local_object:flow.remote_object;
    uint64_t control=outbound?flow.local_control:flow.remote_control;
    uint64_t id=outbound?flow.local_id:flow.remote_id;
    int32_t current;uint64_t battle=field(actor,0x200);
    flow.refusal="defeat property current HP";
    if(!rd(battle+0x250,&current,4) || current<0)return 0;
    if(!wire_zero && outbound)return 1;
    if(!wire_zero && current>0 && !fresh_defeat){
        int zero=0;
        if(!sdk_zero_hp(object,&zero))return 0;
        if(!zero)return 1;
        /* The zero property can arrive before the queued defeat is consumed.
           Hold intervening properties until native defeat completes. */
        return 0;
    }
    const char *mode=cfg_get("XCX_NATIVE_COMBAT"),*custom=cfg_get("XCX_COOP_MODE"),*session=cfg_get("XCX_NATIVE_SESSION");
    flow.refusal="defeat property configuration";
    if(!mode || strcmp(mode,"living") || !custom || strcmp(custom,"off") || !session ||
       strcmp(session,flow.role==1?"host":"guest") || !flow.ready)return 0;
    struct {
        uint64_t battle,kind,battle_vtable,battle_owner,kind_vtable,kind_owner,callback,counter;
        uint32_t battle_handle,kind_handle,state,native_mode,party_handle;
        int32_t hp,maximum;
        uint16_t slot;
        uint8_t initialized,party_ready,party[3],rule16,protection;
    } samples[2]={{0}};
    int deferred=0;
    for(unsigned i=0;i<2;i++){
        const char *why=NULL;
        flow.refusal="defeat property owned player";
        if(!owner(kern_cpu()) || !world() || !id ||
           !combat_player(actor,handle,object,control,id,outbound,&why))return 0;
        samples[i].battle=field(actor,0x200);samples[i].kind=field(actor,0x1e0);
        samples[i].battle_vtable=field(samples[i].battle,0);samples[i].battle_owner=field(samples[i].battle,16);
        samples[i].battle_handle=word(samples[i].battle,8);
        samples[i].kind_vtable=field(samples[i].kind,0);samples[i].kind_owner=field(samples[i].kind,16);
        samples[i].kind_handle=word(samples[i].kind,8);
        flow.refusal="defeat property native classes";
        if(samples[i].battle_vtable!=MAIN(0x1c32150) || samples[i].battle_owner!=actor ||
           samples[i].battle_handle!=handle || samples[i].kind_vtable!=MAIN(0x1c300f8) ||
           samples[i].kind_owner!=actor || samples[i].kind_handle!=handle ||
           !rd(samples[i].battle+0x250,&samples[i].hp,8) || samples[i].hp<0 ||
           samples[i].maximum<=0 || samples[i].hp>samples[i].maximum ||
           !rd(samples[i].kind+0x34,&samples[i].state,4) || (samples[i].state!=1 && samples[i].state!=2))return 0;
        flow.refusal="defeat property native party/mode";
        if(!rd(MAIN(0x1dc1620),&samples[i].initialized,1) || !(samples[i].initialized&1) ||
           !rd(MAIN(0x1dc1498)+0x180,&samples[i].native_mode,4) || samples[i].native_mode ||
           !rd(actor+0x28e,&samples[i].slot,2) || samples[i].slot>3 ||
           !rd(MAIN(0x1df5950),&samples[i].party_ready,1) || !(samples[i].party_ready&1) ||
           !rd(MAIN(0x1df58d0)+0xc+0x14*samples[i].slot,&samples[i].party_handle,4) ||
           samples[i].party_handle!=handle ||
           !rd(MAIN(0x1df58d0)+0x14+0x14*samples[i].slot,samples[i].party,3) ||
           samples[i].party[0]>1 || samples[i].party[1]!=(unsigned)outbound || samples[i].party[2]!=1 ||
           !rd(samples[i].kind+0x10e8+8+16*24,&samples[i].rule16,1) || samples[i].rule16>1)return 0;
        flow.refusal="defeat property native transition";
        int complete=!samples[i].hp && !samples[i].party[0] && samples[i].rule16==1;
        int pending=!outbound && fresh_defeat==id && samples[i].party[0]==1 && !samples[i].rule16;
        int waiting=deferred_zero && !outbound && wire_zero && !fresh_defeat &&
            samples[i].hp>0 && samples[i].party[0]==1 && !samples[i].rule16;
        if(!complete && !pending && !waiting)return 0;
        if(waiting){deferred=1;continue;}
        /* The original HP0 setter has refill/protection/optional callback
           branches. Only its ordinary owned remote route is admitted here. */
        if(!outbound){
            flow.refusal="defeat property ordinary zero-HP callback";
            if(!rd(samples[i].battle+0x258,&samples[i].counter,8) || samples[i].counter ||
               !rd(samples[i].battle+0x3cbc,&samples[i].protection,1) || samples[i].protection ||
               !rd(samples[i].battle+0x3ce0,&samples[i].callback,8) || samples[i].callback)return 0;
        }
    }
    flow.refusal="defeat property state changed";
    if(memcmp(&samples[0],&samples[1],sizeof samples[0]))return 0;
    if(deferred){
        /* This classifies a held property only. The caller may separately
           admit the unchanged earlier reliable records, never this HP0. */
        *deferred_zero=1;flow.refusal="defeat property native transition";return 0;
    }
    ticket->body_hp_max=samples[0].maximum;
    ticket->body_hp_policy=XCX_NATIVE_PLAYER_HP_ZERO;
    /* Relaxed experiment: a completed defeat may be followed by the native
       revive (V72 help-up); its restored HP stays bounded by the maximum. */
    const char *admission=cfg_get("XCX_NATIVE_ADMISSION");
    if(!outbound && !(admission && (!strcmp(admission,"relaxed")||!strcmp(admission,"passthrough"))))
        ticket->body_hp_policy|=XCX_NATIVE_PLAYER_HP_NO_REVIVE;
    return 1;
}
/* EXPERIMENT (native_admission = relaxed). V72's revived guest published its
   restored HP, which the defeat policy refuses (it admits only the native
   transition to zero), so the host kept the guest downed at zero. When that
   policy refuses, bound the HP by the owned player's live battle maximum
   instead: zero and restored values are both allowed. Ownership, class,
   selectors, sequence and the maximum are still checked by battle_maximums
   and the packet value admission. */
static unsigned relaxed_property_logged;
static int relaxed_property(int outbound,XcxNativePlayerPacketTicket *ticket,int *deferred_zero){
    const char *v=cfg_get("XCX_NATIVE_ADMISSION");
    if(!v || (strcmp(v,"relaxed")&&strcmp(v,"passthrough")))return 0;
    const char *strict=flow.refusal;
    uint64_t actor=outbound?resolve(flow.master_handle):flow.remote_actor;
    uint32_t handle=outbound?flow.master_handle:flow.remote_handle;
    uint64_t battle=field(actor,0x200);int32_t hp[2];
    if(!actor || !battle || field(battle,0)!=MAIN(0x1c32150) || field(battle,16)!=actor || word(battle,8)!=handle ||
       !rd(battle+0x250,hp,8) || hp[0]<0 || hp[1]<=0 || hp[0]>hp[1]){flow.refusal="relaxed property owned battle";return 0;}
    ticket->body_hp_max=hp[1];ticket->body_hp_policy=XCX_NATIVE_PLAYER_HP_ZERO;
    if(deferred_zero)*deferred_zero=0;
    if(relaxed_property_logged<64){relaxed_property_logged++;
        rt_log("native relaxed property admission: ms %llu role %u %s strict-reason %s current-hp %d max-hp %d; structural HP bounds only (experiment)",
            (unsigned long long)plat_now_ms(),flow.role,outbound?"outbound":"inbound",strict,hp[0],hp[1]);}
    return 1;
}
/* Relaxed world-reset recovery (V94 manual): the original property publisher
   retransmits a player record a few times and then stops publishing for the
   rest of the session if that record is never acknowledged. Right after a
   world rebind the live gameplay checks of a player record need actors that
   the rebind is still re-creating (the remote actor, the new enemy), so ANY
   hold there - outbound (status18 enemy source) or inbound (owned battle) -
   froze pose and HP for good. Until the remote actor is ready again, a record
   the live checks refuse is admitted with the bounds the live checks last
   admitted for that direction (HP and battle maxima, status permissions and
   effect source). Framing, identity, sequence and value admission still run
   (packet_admit), and outbound records still need the exact retained
   publication proof. */
static unsigned flow_rebinds,rebind_pending,rebind_attempts;static uint64_t rebind_since,rebind_last;
typedef struct TicketCache {
    int valid;int32_t scalar_max,hp_max;uint64_t effect_source_id;
    unsigned allow82,allow81,allow33,allow36;
} TicketCache;
static TicketCache ticket_cache[2];
static unsigned rebind_window_reports[2];
static int battle_ticket_live(int outbound,uint64_t child,uint64_t control,uint64_t fresh_defeat,
    const XcxNativeJointPacket *j,XcxNativePlayerPacketTicket *ticket,int *deferred_zero) {
    const XcxNativePlayerPacket *p=&j->player;
    if(!ticket->baseline || !ticket->baseline->valid)return 1;
    XcxNativePlayerPendingPublication publications[XCX_NATIVE_PLAYER_RECORDS];size_t count=0;
    int scalar_changed=0,hp_changed=0,wire_zero=0,hp_present=0,status=p->record_count && ticket->baseline->effect_seen;
    int require82=ticket->baseline->effect82_seen,require81=ticket->baseline->effect81_seen;
    int require33=ticket->baseline->effect33_seen,require36=ticket->baseline->effect36_seen;
    int require18=ticket->baseline->effect18_seen ||
        (!relaxed_flow() && ticket->baseline->effect_seen&&!require82&&!require81&&!require33&&!require36);
    for(unsigned i=0;i<p->record_count;i++) {
        const XcxNativePlayerPropertyRecord *r=&p->records[i];
        if(r->key_mask&(1u<<7)){
            hp_present=1;
            if(r->values[7][0]==1 && !status_word(r->values[7]+4))wire_zero=1;
        }
        if(r->key_mask&0x1c00u)status=1;
        const unsigned char *rows[3]={r->effect_row,r->effect_row_second,r->effect_row_third};
        for(unsigned k=0;k<3;k++)if(rows[k]) {
            unsigned definition=status_word(rows[k]+16);
            if(definition==81)require81=1;
            else if(definition==82)require82=1;
            else if(definition==18)require18=1;
            else if(definition==33)require33=1;
            else if(definition==36)require36=1;
        }
    }
    for(unsigned i=0;i<p->record_count;i++) {
        const XcxNativePlayerPropertyRecord *r=&p->records[i];
        /* Compare the full value: first presence activation and retained older
           absent snapshots require the same owned maximum and TX byte proof. */
        int scalar=(r->key_mask&(1u<<8)) && memcmp(r->values[8],ticket->baseline->values+989,8);
        int hp=(r->key_mask&(1u<<7)) && memcmp(r->values[7],ticket->baseline->values+909,80);
        if(scalar || hp || status) {
            scalar_changed|=scalar!=0;hp_changed|=hp!=0;
            publications[count++]=(XcxNativePlayerPendingPublication){p->record_bytes[i],p->record_sizes[i]};
        }
    }
    if((wire_zero || (!outbound && (fresh_defeat || hp_present || status))) &&
       !defeat_property_policy(outbound,fresh_defeat,wire_zero,ticket,deferred_zero) &&
       !relaxed_property(outbound,ticket,deferred_zero))return 0;
    if(!count)return 1; /* Initial and unchanged values retain their old gate. */
    flow.refusal="owned living player battle bounds";
    if((scalar_changed || hp_changed) && !battle_maximums(outbound,ticket->body_hp_policy&XCX_NATIVE_PLAYER_HP_ZERO,scalar_changed?&ticket->battle_scalar_max:NULL,
                       hp_changed?&ticket->body_hp_max:NULL))return 0;
    if(status) {
        flow.refusal="owned living player status18 source/table/bank";
        if(!status_source(outbound,ticket->body_hp_policy&XCX_NATIVE_PLAYER_HP_ZERO,&ticket->effect_source_id,require18,require82,&ticket->allow_status82,
            require81,&ticket->allow_status81,require33,&ticket->allow_status33,require36,&ticket->allow_status36,
            p,ticket->baseline->last_sequence))return 0;
    }
    if(outbound) {
        XcxNativePlayerPendingObject objects[XCX_NATIVE_PLAYER_PENDING_OBJECTS]={{flow.local_id,3,&flow.sent}};size_t objects_count=1;
        objects_count=add_enemy_objects(1,flow.role==1,j,objects,objects_count);
        flow.refusal="exact retained player battle publication";
        /* A retained snapshot may predate the current scalar. Prove every
           changed record's native TX bytes instead of equating it to live state. */
        pending_retired();
        if(!xcx_native_player_pending_publications(child,control,objects,objects_count,publications,count,rd)) {
            pending_refused("player battle publication");return 0;
        }
    }
    return 1;
}
static int battle_ticket(int outbound,uint64_t child,uint64_t control,uint64_t fresh_defeat,
    const XcxNativeJointPacket *j,XcxNativePlayerPacketTicket *ticket,int *deferred_zero) {
    unsigned d=!!outbound;
    int r=battle_ticket_live(outbound,child,control,fresh_defeat,j,ticket,deferred_zero);
    if(r) {
        TicketCache *k=&ticket_cache[d];
        if(ticket->body_hp_max>0){k->hp_max=ticket->body_hp_max;k->valid=1;}
        if(ticket->battle_scalar_max>0){k->scalar_max=ticket->battle_scalar_max;k->valid=1;}
        if(ticket->effect_source_id)k->effect_source_id=ticket->effect_source_id;
        k->allow82|=ticket->allow_status82;k->allow81|=ticket->allow_status81;
        k->allow33|=ticket->allow_status33;k->allow36|=ticket->allow_status36;
        return r;
    }
    const XcxNativePlayerPacket *p=&j->player;
    const char *live=flow.refusal;
    /* V100 reset soak: after a reset a player's status bank can still carry a
       status18 applied by an enemy that is not (yet) this side's living bound
       enemy - the retired one, or the host's new one before the guest has
       received it. The live check then held the player record (host outbound
       after the second wipe; guest inbound after a guest-first game over, where
       the held carriers also contained the new enemy's first publication), and
       the original publisher stalled. That refusal never holds a player record:
       the record is admitted with the cached bounds and the effect source the
       record's own status18 rows name (value admission still requires every
       status18 row to name exactly that source). */
    int enemy_source=live && !strcmp(live,"status18 enemy source ownership");
    if(!relaxed_flow() || !flow.initialized || flow.closing || flow.fault || !ticket_cache[d].valid || !p->record_count ||
       !(enemy_source || (flow_rebinds && !flow.ready)))return 0;
    if(outbound) {
        XcxNativePlayerPendingObject objects[XCX_NATIVE_PLAYER_PENDING_OBJECTS]={{flow.local_id,3,&flow.sent}};size_t objects_count=1;
        objects_count=add_enemy_objects(1,flow.role==1,j,objects,objects_count);
        XcxNativePlayerPendingPublication publications[XCX_NATIVE_PLAYER_RECORDS];
        for(unsigned i=0;i<p->record_count;i++)publications[i]=(XcxNativePlayerPendingPublication){p->record_bytes[i],p->record_sizes[i]};
        pending_retired();
        if(!xcx_native_player_pending_publications(child,control,objects,objects_count,publications,p->record_count,rd)) {
            flow.refusal="exact retained player publication (rebind window)";pending_refused("rebind window player publication");return 0;
        }
    }
    const TicketCache *k=&ticket_cache[d];
    ticket->body_hp_max=k->hp_max;ticket->battle_scalar_max=k->scalar_max;
    ticket->body_hp_policy=k->hp_max>0?XCX_NATIVE_PLAYER_HP_ZERO:0;
    ticket->effect_source_id=k->effect_source_id;
    for(unsigned i=0;i<p->record_count;i++) {
        const unsigned char *rows[XCX_NATIVE_PLAYER_ROWS_MAX];
        unsigned row_count=xcx_native_player_record_rows(&p->records[i],rows);
        for(unsigned r=0;r<row_count;r++) {
            uint64_t source=0;uint32_t definition=0;
            if(!rows[r])continue;
            memcpy(&definition,rows[r]+16,4);memcpy(&source,rows[r]+8,8);
            if(definition==18 && (source>>48)==1)ticket->effect_source_id=source;
        }
    }
    if(!outbound && enemy_source) {
        /* Inbound: the original status18 consumer looks up the source enemy.
           Admit only a source this game still holds natively: the received
           enemy, or an enemy a reset retired (its native object stays retained). */
        uint64_t source=ticket->effect_source_id,ids[XCX_NATIVE_RETIRED_IDS];int known=held_shared_enemy(source);
        pending_retired();
        unsigned n=xcx_native_player_pending_retired_ids(ids,XCX_NATIVE_RETIRED_IDS);
        for(unsigned i=0;i<n;i++)if(source && ids[i]==source)known=1;
        if(!known)return 0;
    }
    ticket->allow_status82=k->allow82;ticket->allow_status81=k->allow81;
    ticket->allow_status33=k->allow33;ticket->allow_status36=k->allow36;
    if(deferred_zero)*deferred_zero=0;
    if(rebind_window_reports[d]<8){rebind_window_reports[d]++;
        rt_log("native remote player: %s: %s player record admitted with cached bounds (hp-max %d scalar-max %d source %llx status %u%u%u%u) instead of holding on: %s",
            enemy_source?"enemy-sourced status":"rebind window",
            outbound?"outbound":"inbound",k->hp_max,k->scalar_max,(unsigned long long)ticket->effect_source_id,
            k->allow82,k->allow81,k->allow33,k->allow36,live?live:"unknown");}
    return 1;
}

/* Relaxed (V107). The original status18 consumer looks up the source enemy
   (see battle_ticket): an inbound status18 row in the relaxed rows 3..7, or
   anywhere in a reassembled publication, is admitted only when its source is
   an enemy this game still holds natively. */
static int held_enemy_source(uint64_t source) {
    if(!source || (source>>48)!=1)return 0;
    if(held_shared_enemy(source))return 1;
    uint64_t ids[XCX_NATIVE_RETIRED_IDS];pending_retired();
    unsigned n=xcx_native_player_pending_retired_ids(ids,XCX_NATIVE_RETIRED_IDS);
    for(unsigned i=0;i<n;i++)if(ids[i]==source)return 1;
    return 0;
}
/* Relaxed (V108): a row of any definition may name a source. None, either
   player, or an enemy this game holds natively is admitted. */
static int rows_held(const XcxNativePlayerPropertyRecord *r,unsigned first) {
    const unsigned char *rows[XCX_NATIVE_PLAYER_ROWS_MAX];
    unsigned n=xcx_native_player_record_rows(r,rows);
    for(unsigned i=first;i<n;i++)if(rows[i]) {
        uint64_t source;memcpy(&source,rows[i]+8,8);
        if(source && source!=flow.local_id && source!=flow.remote_id && !held_enemy_source(source))return 0;
    }
    return 1;
}
static int inbound_status_rows(const XcxNativePlayerPacket *p) {
    for(unsigned i=0;i<p->record_count;i++)if(!rows_held(&p->records[i],0))return 0;
    return 1;
}
/* Relaxed (V107) inbound reassembly of the original multi-fragment
   publications (V106 manual: a four-status full update of 1402 bytes, sent
   as 74 + 1328). Each fragment is copied at its offset; a fragment that
   repeats must repeat the same bytes, and fragments may not overlap. When
   the set is complete the whole stream is parsed with the single-record
   rules and every status18 source is checked; only then may the carrier
   holding the last fragment reach the native receiver. Earlier fragments
   alone change nothing native beyond retained reassembly bytes. */
static struct {
    uint64_t id;uint16_t sequence,total,offsets[XCX_NATIVE_PLAYER_FRAGMENTS_MAX],lengths[XCX_NATIVE_PLAYER_FRAGMENTS_MAX];
    uint8_t kind,count,have;unsigned reports;
    unsigned char bytes[XCX_NATIVE_PLAYER_TOTAL_MAX];
} assembly;
static int fragments_assemble(const XcxNativePlayerPacket *p) {
    for(unsigned i=0;i<p->fragment_count;i++) {
        const XcxNativePlayerPropertyFragment *f=&p->fragments[i];
        if(assembly.id!=f->native_id || assembly.sequence!=f->sequence || assembly.total!=f->total ||
           assembly.count!=f->count || assembly.kind!=f->kind) {
            assembly.id=f->native_id;assembly.sequence=f->sequence;assembly.total=f->total;
            assembly.count=f->count;assembly.kind=f->kind;assembly.have=0;
        }
        unsigned bit=1u<<f->index;
        if(assembly.have&bit) {
            flow.refusal="relaxed fragment differs from its earlier copy";
            if(assembly.offsets[f->index]!=f->offset || assembly.lengths[f->index]!=f->length ||
               memcmp(assembly.bytes+f->offset,f->payload,f->length))return 0;
            continue;
        }
        flow.refusal="relaxed fragment overlap";
        for(unsigned k=0;k<assembly.count;k++)if(assembly.have&(1u<<k))
            if(f->offset<assembly.offsets[k]+assembly.lengths[k] && assembly.offsets[k]<f->offset+f->length)return 0;
        memcpy(assembly.bytes+f->offset,f->payload,f->length);
        assembly.offsets[f->index]=f->offset;assembly.lengths[f->index]=f->length;assembly.have|=(uint8_t)bit;
        if(assembly.have!=(1u<<assembly.count)-1)continue;
        unsigned covered=0;for(unsigned k=0;k<assembly.count;k++)covered+=assembly.lengths[k];
        XcxNativePlayerPropertyRecord r;
        flow.refusal="relaxed reassembled publication";
        int parsed=covered==assembly.total &&
            xcx_native_player_packet_parse_stream(assembly.bytes,assembly.total,assembly.id,assembly.kind,&r);
        int held=parsed && rows_held(&r,0);
        if(assembly.reports<16 || !held) {
            if(assembly.reports<64)assembly.reports++;
            const unsigned char *rows[XCX_NATIVE_PLAYER_ROWS_MAX];unsigned n=parsed?xcx_native_player_record_rows(&r,rows):0,present=0;
            for(unsigned k=0;k<n;k++)if(rows[k])present++;
            rt_log("native remote player: reassembled publication id %llx sequence %u kind %u from %u fragments, %u bytes, %u status rows: %s",
                (unsigned long long)assembly.id,assembly.sequence,assembly.kind,assembly.count,assembly.total,present,
                !parsed?"property stream refused":!held?"status source not held here; refused":"admitted");
            /* Diagnostic only: the first two refused streams, 128 bytes a line. */
            static unsigned dumps;
            if(!held && dumps<2) {
                dumps++;
                for(unsigned at=0;at<assembly.total;at+=128) {
                    char hex[257];unsigned n=assembly.total-at<128?assembly.total-at:128;
                    for(unsigned k=0;k<n;k++){static const char d[]="0123456789abcdef";hex[2*k]=d[assembly.bytes[at+k]>>4];hex[2*k+1]=d[assembly.bytes[at+k]&15];}
                    hex[2*n]=0;
                    rt_log("native remote player: refused reassembled stream offset %u total %u hex %s",at,assembly.total,hex);
                }
            }
        }
        if(!held)return 0;
    }
    return 1;
}
/* Milestone 1 step 2: with several shared enemy slots a carrier may name each
   known id (or a new one from its full record); one slot keeps the original
   single-id decoder unchanged. */
/* The enemy ids this game knows: its shared slots, and the dead, retired and
   refused ones whose last publications still travel. */
static unsigned joint_ids(uint64_t ids[XCX_NATIVE_JOINT_ENEMIES]) {
    unsigned n=xcx_native_enemy_wire_ids(ids);
    /* Milestone 2: a dead natural enemy's id stays known while the original
       publisher retransmits its last publications and removal. */
    uint64_t dead[XCX_NATIVE_RETIRED_IDS];unsigned d=flow.role==1?xcx_native_enemies_natural_dead_ids(dead,XCX_NATIVE_RETIRED_IDS):
        flow.role==2?xcx_native_enemy_receive_natural_dead_ids(dead,XCX_NATIVE_RETIRED_IDS):0;
    for(unsigned i=0;i<d && n<XCX_NATIVE_JOINT_ENEMIES;i++){
        int listed=0;for(unsigned k=0;k<n;k++)if(ids[k]==dead[i])listed=1;
        if(!listed && dead[i])ids[n++]=dead[i];
    }
    /* V193: retired and refused enemies too (world resets, swaps, refused
       adoptions): the original publisher still names them in controls and
       last updates it retransmits (V192 manual: carriers naming them were
       refused for good). */
    {uint64_t more[2*XCX_NATIVE_RETIRED_IDS];unsigned m=0;
     m+=flow.role==1?xcx_native_enemies_rejected_ids(more,XCX_NATIVE_RETIRED_IDS):
        flow.role==2?xcx_native_enemy_receive_retired_ids(more,XCX_NATIVE_RETIRED_IDS):0;
     m+=xcx_native_player_pending_retired_ids(more+m,XCX_NATIVE_RETIRED_IDS);
     for(unsigned i=0;i<m && n<XCX_NATIVE_JOINT_ENEMIES;i++){
        int listed=0;for(unsigned k=0;k<n;k++)if(ids[k]==more[i])listed=1;
        if(!listed && more[i] && (more[i]>>48)==1)ids[n++]=more[i];
     }}
    return n;
}
static int decode_joint(const void *bytes,size_t size,XcxNativeJointPacket *j) {
    if(xcx_native_enemy_slots()<=1)return xcx_native_joint_packet_decode(bytes,size,xcx_native_enemy_wire_id(),j);
    uint64_t ids[XCX_NATIVE_JOINT_ENEMIES];unsigned n=joint_ids(ids);
    return xcx_native_joint_packet_decode_set(bytes,size,ids,n,j);
}
/* V183 (V182 manual: the host's packet gate still took ~1.2 s per 2 s with fast
   guest reads): time each stage of packet() and the sent-history step, logged
   with the 5 s hold summary. Diagnostic only. */
enum { STAGE_DECODE, STAGE_ROSTER, STAGE_PUBLICATIONS, STAGE_ENEMY_WIRE, STAGE_ACKS, STAGE_MARKERS,
       STAGE_TICKET, STAGE_ADMIT, STAGE_HISTORY, STAGE_COUNT };
static uint64_t stage_ns[STAGE_COUNT],stage_calls[STAGE_COUNT];
static const char *const stage_names[STAGE_COUNT]={"decode","roster","publications","enemy-wire","acks","markers",
    "ticket","admit","history"};
#define STAGE(id,expr) ({uint64_t stage_t0=plat_now_ns();__auto_type stage_r=(expr);\
    stage_ns[id]+=plat_now_ns()-stage_t0;stage_calls[id]++;stage_r;})
/* V218 diagnostic: the opaque (Skell) object traffic, counted once per
   carrier - outbound when it was sent, inbound at its pre-dispatch admission.
   [direction][records, acknowledgements, controls, bytes of carriers with a
   record]; read and cleared by the Skell diagnostic line. */
static atomic_uint opaque_wire[2][4];
static void opaque_wire_count(int outbound,const XcxNativeJointPacket *j,size_t size) {
    unsigned d=!!outbound;
    atomic_fetch_add(&opaque_wire[d][0],j->opaque_record_count);
    atomic_fetch_add(&opaque_wire[d][1],j->opaque_ack_count);
    atomic_fetch_add(&opaque_wire[d][2],j->opaque_control_count);
    if(j->opaque_record_count)atomic_fetch_add(&opaque_wire[d][3],(unsigned)size);
}
void xcx_native_player_flow_opaque_wire(unsigned out[8]) {
    for(unsigned d=0;d<2;d++)for(unsigned i=0;i<4;i++)out[d*4+i]=atomic_exchange(&opaque_wire[d][i],0);
}
static int packet(int outbound,int pre_dispatch,uint64_t peer,const void *bytes,size_t size,
    XcxNativeJointPacket *j,XcxNativePlayerBaseline *next,XcxNativeEnemyWireNext *enemy_next,
    uint64_t *child,uint64_t *control,int *deferred_zero) {
    if(deferred_zero)*deferred_zero=0;
    if(!flow.enabled)return -1;
    flow.status_refusal.term=NULL;flow.roster_admitted=0;
    int joint=xcx_native_enemy_wire_enabled();XcxNativePlayerPacket *p=&j->player;
    memset(j,0,sizeof *j);memset(enemy_next,0,sizeof *enemy_next);
    flow.refusal="property framing";
    if(joint) {
        if(!STAGE(STAGE_DECODE,decode_joint(bytes,size,j))){
            /* Milestone 2 diagnostic: the record headers of a carrier that
               fails framing (id, type, kind, +15, +16, length), 8 times. */
            /* V222 (V221 manual: the 8 reports were used up within a second
               of the world rebind, and the refusal that then lasted for the
               rest of the session left no line): the first 8, then one every
               5 s with the failures counted since the last one and the first
               bytes of the property section. */
            static unsigned framing_reports,framing_since[2];static uint64_t framing_last;
            const unsigned char *b=bytes;uint64_t framing_now=plat_now_ms();
            framing_since[!!outbound]++;
            if((framing_reports<8 || framing_now-framing_last>=5000) && size>=16 && b[0]==0x15 && b[1]==0x05){
                uint32_t flags=(uint32_t)b[4]|(uint32_t)b[5]<<8;size_t outer=flags?40:8,off=outer+8;
                if(size>=off){
                    const unsigned char *h=b+outer;size_t ack_bytes=0;
                    /* V223: selective acknowledgements first (original order). */
                    off+=(size_t)h[1]*4;
                    int acks_frame=off<=size && xcx_native_player_packet_acks_span(b+off,size-off,h[0],&ack_bytes);
                    off+=acks_frame?ack_bytes:(size_t)h[0]*11;
                    for(unsigned i=0;i<h[2] && off+6<=size;i++){
                        unsigned total=(unsigned)b[off+2]|(unsigned)b[off+3]<<8,mask=(unsigned)b[off+4]|(unsigned)b[off+5]<<8;off+=6;
                        unsigned power=512;while(power<total)power*=2;unsigned chunk=power/16,count=(total+chunk-1)/chunk;size_t rem=total;
                        for(unsigned k=0;k<count;k++){size_t m=rem<chunk?rem:chunk;if(mask&(1u<<k))off+=m;rem-=m;}
                    }
                    char text[512];size_t used=0;text[0]=0;
                    for(unsigned i=0;i<h[3] && off+16<=size && used<sizeof text-80;i++){
                        uint64_t id;memcpy(&id,b+off,8);unsigned type=(unsigned)b[off+8]|(unsigned)b[off+9]<<8,kind=b[off+14];
                        unsigned length=off+24<=size?((unsigned)b[off+18]|(unsigned)b[off+19]<<8):0;
                        used+=(size_t)snprintf(text+used,sizeof text-used,"%s%llx/t%u/k%u/%02x/%02x/%u",i?" ":"",(unsigned long long)id,type,kind,b[off+15],off+16<size?b[off+16]:0,length);
                        off+=kind==0||kind==1?16:24+length;
                    }
                    char head[2*96+1];size_t shown=size-outer<96?size-outer:96;
                    for(size_t k=0;k<shown;k++)snprintf(head+2*k,3,"%02x",b[outer+k]);
                    head[2*shown]=0;
                    if(framing_reports<8)framing_reports++;
                    framing_last=framing_now;
                    rt_log("native remote player: %s carrier %zu bytes fails framing: acks %u (%s) roster %u/%u records %u: %s; failures since the last report: outbound %u inbound %u; section head %s",
                        outbound?"outbound":"inbound",size,h[0],acks_frame?"frame":"do not frame",h[1],h[2],h[3],text,
                        framing_since[1],framing_since[0],head);
                    framing_since[0]=framing_since[1]=0;
                }
            }
            /* V256 (docs/native-adapter-audit-20261123.md, stage 3). Our
               parser is an observer of the original's carriers, not a
               condition of their delivery: the original builder wrote these
               bytes and the original reader (0xbaf440) parses and applies
               them. Until V255 a carrier this parser did not accept was
               withheld at send and at receive, which stalled the host's
               enemy stream (V250 run native-auto-v250-20261122-235130: a
               status row in a whole record) and refused about one outbound
               carrier in forty at Biahno Lake for the order of a control
               and a publication (native-auto-v254-20261123-105216). In
               passthrough the carrier goes on unread (2): none of our
               bookkeeping is done for it, and the receiving game's objects
               are taken from the original objects in their post-reads.
               Kept: room in the original command pool before the original
               reads records we could not count (as for every carrier). */
            if(xcx_native_passthrough() && flow.initialized && !flow.closing && !flow.fault && peer==(flow.role==1?2u:1u)) {
                if(!outbound && !capacity(2)) {
                    flow.refusal=xcx_native_players_paused_since(plat_now_ms())?"native command capacity (paused world)":"native command capacity";
                    return 0;
                }
                return 2;
            }
            return 0;
        }
        /* V209: opaque native objects (Skells) first seen in a framed record
           join the opaque set; their records stay with the original receiver.
           Diagnostic: the first 24 opaque record headers per direction. */
        if(j->opaque_record_count || j->opaque_ack_count || j->opaque_control_count){
            static unsigned opaque_reports[2];
            for(unsigned i=0;i<j->opaque_record_count;i++)xcx_native_opaque_add(j->opaque_record_ids[i]);
            if(opaque_reports[!!outbound]<24){opaque_reports[!!outbound]++;
                rt_log("native opaque object: %s carrier %zu bytes: records %u (first %llx) acks %u controls %u; framing only, original receiver",
                    outbound?"outbound":"inbound",size,j->opaque_record_count,
                    (unsigned long long)(j->opaque_record_count?j->opaque_record_ids[0]:0),j->opaque_ack_count,j->opaque_control_count);}
        }
        /* Milestone 2: the original removal passes only for a shared natural
           enemy that died: host outbound for its own, guest inbound for one
           it received. Any other removal keeps the framing refusal (the
           relaxed view without it, V96). */
        /* V269. Read in the original (2026-11-23): a removal is a 16-byte
           record of kind 1 (byte +14) whose flag byte (+15) carries the
           "removed" bit. The reader 0xbbbdf8 handles it at 0xbbbe54..0xbbbf30
           without looking any object up: 0xbbbff0 drops older pending entries
           of that id from the acknowledgement queue and 0xbbc200 appends one
           entry {id, sequence, flag byte}; the acknowledgement writer
           0xbbd060 sends its acknowledgement. The carrier reader 0xbaf440
           then looks the id up and only an object that exists takes the entry
           (0xbaf85c skips when there is none; 0xbbcc10 ORs the flag byte into
           the object's record +0xc, which the object's own update reads). A
           removal of an enemy the receiving game does not hold is therefore
           acknowledged and has no other effect, and the sender stops
           retransmitting it.
           Until V268 this gate let a removal pass only for a shared natural
           enemy that our own lists called dead (host outbound) or held (guest
           inbound) and refused the whole carrier otherwise; V96 then cut the
           refused records out on the host. After a host world reset that
           left the guest with copies the host no longer had, full slots and
           no room for a new enemy (user's V267 session). In passthrough the
           removal records are the original's to send and to read; nothing is
           judged here. The other modes keep the rule. */
        for(unsigned i=0;i<j->enemy_removal_count;i++)
            if(!xcx_native_removal_gate(xcx_native_passthrough(),outbound,flow.role,
                   outbound && flow.role==1?xcx_native_enemies_natural_dead_id(j->enemy_removals[i]):0,
                   !outbound && flow.role==2?xcx_native_enemy_receive_natural_removal(j->enemy_removals[i]):0))return 0;
        if(flow.role==1){
            /* V166: the host records each framed removal and the guest's ACK
               of it; a natural slot waits for that ACK before reuse. */
            if(outbound)for(unsigned i=0;i<j->enemy_removal_count;i++)
                xcx_native_enemies_natural_removal_sent(j->enemy_removals[i],j->enemy_removal_sequences[i]);
            /* The dead id's ACK may decode in either section (V166 manual). */
            if(!outbound)for(unsigned i=0;i<j->enemy.ack_count;i++)
                xcx_native_enemies_natural_removal_acknowledged(j->enemy.acks[i].native_id,j->enemy.acks[i].sequence);
            if(!outbound)for(unsigned i=0;i<j->player.ack_count;i++)
                xcx_native_enemies_natural_removal_acknowledged(j->player.acks[i].native_id,j->player.acks[i].sequence);
        }
        if(j->enemy_removal_count){
            static unsigned removal_reports;
            if(removal_reports<16){removal_reports++;
                rt_log("native remote player: %s original removal of shared natural enemy %llx sequence %u admitted to framing",
                    outbound?"outbound":"inbound",(unsigned long long)j->enemy_removals[0],j->enemy_removal_sequences[0]);}
        }
    } else if(!xcx_native_player_packet_decode(bytes,size,p))return 0;
    int properties=p->ack_count || p->record_count || p->fragment_count || p->control_count || j->enemy.ack_count ||
                   j->enemy.control_count || j->enemy_record_count || j->enemy_removal_count;
    /* V218 (V217 manual: a driven Skell's movement reached the other game
       only for stretches; of the guest's first Skell carriers only the one
       that also held a player acknowledgement arrived). A carrier whose
       property section holds only opaque objects (Skell records, their
       acknowledgements or controls) has no player or enemy property, so it
       returned -1 below, which means "no property section" to the session:
       the session then judged the whole carrier by the roster-only framing,
       and that refuses any property section. Such carriers were dropped at
       send and at receive; Skell traffic passed only while it shared a
       carrier with a player or enemy property. They now stay with this
       gate: the roster view is admitted as for every mixed carrier and the
       opaque section is framing-only, as V209 defined it. Unchanged: an
       inbound one before the remote player is ready still returns -1 (the
       sender retransmits it). */
    int opaque=j->opaque_record_count || j->opaque_ack_count || j->opaque_control_count;
    if(!properties && (opaque ? !outbound && !flow.ready : outbound || !flow.ready))return -1;
    flow.refusal="owner/world/slot";
    /* Relaxed: during a world rebind the roster part is still admitted and
       delivered; only the property section waits for native retransmission. */
    int rebinding=relaxed_flow() && flow.initialized && !flow.closing && !flow.fault && owner(kern_cpu()) &&
        peer==(flow.role==1?2u:1u) && (!world() || flow.slot.phase!=XCX_NATIVE_SLOT_RESERVED);
    if(!rebinding && (!flow.initialized || flow.closing || flow.fault || !owner(kern_cpu()) || !world() ||
       peer!=(flow.role==1?2u:1u) || flow.slot.phase!=XCX_NATIVE_SLOT_RESERVED))return 0;
    XcxLocalBackendStatus backend={0};
    flow.refusal="backend owner";
    if(!xcx_local_backend_status(&backend) || backend.faulted || backend.retired)return 0;
    *child=field(backend.peer.object,0x40);*control=field(backend.peer.object,0x48);
    uint64_t fresh_defeat=0;
    /* V255: in passthrough the calls below return at once (see
       coop_native_session_roster.c admit); the stage stays for the readout. */
    int roster=STAGE(STAGE_ROSTER,outbound?xcx_native_session_roster_send_admit(flow.controller,flow.session,backend.peer.object,
        backend.peer.control,flow.role,peer,p->roster_bytes,p->roster_size,rd):
        xcx_native_session_roster_defeat_admit(pre_dispatch?XCX_NATIVE_COMBAT_PRE_DISPATCH:XCX_NATIVE_COMBAT_RECEIVE,
        flow.controller,flow.session,backend.peer.object,backend.peer.control,flow.role,peer,p->roster_bytes,p->roster_size,rd,&fresh_defeat));
    flow.refusal="native roster subrecords";if(!roster)return 0;
    flow.roster_admitted=1;
    if(rebinding){
        /* V267 (user's V266 session native-manual-v266-boss-20261123-180414830-53136:
           after the boss the host's quest scene kept the host's world in its
           reset for 34 s; the guest stayed in the field, V263, and its first
           reliable message of that time, a Skell action frame at ms 221820235,
           was never acknowledged: its original channel gave the host up at
           221850400 and closed the session). The line above says the roster
           part is delivered during a rebind and only the property section
           waits. This return refused every carrier instead, the reliable-only
           view of a refused carrier included, which comes back here with no
           property section and got the same 0. A carrier or view without any
           property section has nothing that needs the rebuilt world: it is
           "no property section" (-1), which the session judges by the roster
           framing, so the original channel keeps receiving the other game's
           messages and acknowledging them. A carrier with a property section
           is refused as before and the original retransmits its records. */
        if(xcx_native_rebind_gate(properties,opaque,fresh_defeat!=0)==XCX_REBIND_ROSTER_ONLY)return -1;
        flow.refusal="world rebind pending";return 0;
    }
    if(!properties && !fresh_defeat){
        if(!opaque)return -1;
        *next=outbound?flow.tx:flow.rx;   /* no player or enemy property: baselines unchanged */
        return 1;
    }
    if(xcx_native_passthrough()) {
        /* V254 (docs/native-adapter-audit-20261123.md, sections 1.1 and 3.1).
           Passthrough ignored the verdict of every stage below (each was
           `!check && !pass(...)`), yet computed all of them for every carrier:
           the walks of the original's pending queues for publications,
           acknowledgements and completion controls, the histories that exist
           only for those walks, the battle ticket, the value admission, the
           status row sources and our own fragment reassembly. On a host with
           35 shared enemies that was 2.2 to 3.0 s of every 5 s
           (native-manual-v253-moimoi-20261123-024332048-19416). The original
           builder wrote these bytes from its own queues and the original
           reader judges them; none of it is ours to repeat.
           What stays here is what the adapter itself consumes:
           - the enemy section's slot lookup or claim (the guest's copy is
             created from it; its value checks are next, audit stage 2);
           - which player object and which of its status rows travelled
             (xcx_native_player_packet_track);
           - room in the original command pool before records are read (a
             paused open world does not drain it; a mission cannot pause). */
        if(joint) {
            flow.refusal="native enemy ownership/properties";
            if(!STAGE(STAGE_ENEMY_WIRE,xcx_native_enemy_wire_admit(outbound,peer,j,enemy_next))) {
                flow.refusal=xcx_native_enemy_wire_refusal();
                if(xcx_native_enemy_wire_holding_new() || !pass(flow.refusal))return 0;
                memset(enemy_next,0,sizeof *enemy_next);
            }
        }
        *next=outbound?flow.tx:flow.rx;
        (void)xcx_native_player_packet_track(p,(unsigned)(outbound?flow.role:peer),next);
        flow.refusal="native command capacity";
        unsigned native_records=p->record_count+p->fragment_count+j->enemy_record_count;
        if(!outbound && native_records && !capacity(native_records+1)) {
            if(xcx_native_players_paused_since(plat_now_ms()))flow.refusal="native command capacity (paused world)";
            return 0;
        }
        return 1;
    }
    if(!outbound && !defeat_projection(fresh_defeat,p) && !pass("defeat projection"))return 0;
    XcxNativePlayerPropertyAck acks[XCX_NATIVE_PLAYER_ACKS];
    if(joint) {
        if(outbound && j->enemy_record_count) {
            XcxNativePlayerPendingObject objects[XCX_NATIVE_PLAYER_PENDING_OBJECTS]={{flow.local_id,3,&flow.sent}};
            size_t objects_count=add_enemy_objects(1,1,j,objects,1);
            XcxNativePlayerPendingPublication publications[XCX_NATIVE_CARRIER_RECORDS];
            for(unsigned i=0;i<j->enemy_record_count;i++) {
                publications[i].bytes=j->enemy_record_bytes[i];
                publications[i].size=j->enemy_record_sizes[i];
            }
            flow.refusal="exact retained enemy publication";
            if(flow.role!=1)return 0;
            pending_retired();
            if(!STAGE(STAGE_PUBLICATIONS,xcx_native_player_pending_publications(*child,*control,
                objects,objects_count,publications,j->enemy_record_count,rd))){pending_refused("enemy publication");if(!pass("exact retained enemy publication"))return 0;}
        }
        flow.refusal="native enemy ownership/properties";
        if(!STAGE(STAGE_ENEMY_WIRE,xcx_native_enemy_wire_admit(outbound,peer,j,enemy_next))) {
            flow.refusal=xcx_native_enemy_wire_refusal();
            /* V201: a new host enemy held until a guest slot takes it is not
               a gameplay refusal to override (see coop_native_enemy_wire.c). */
            if(xcx_native_enemy_wire_holding_new() || !pass(flow.refusal))return 0;
            memset(enemy_next,0,sizeof *enemy_next);   /* nothing of ours is committed for it */
        }
    }
    flow.refusal="exact property acknowledgement";
    if(joint) {
        XcxNativePlayerPacket all={0};XcxNativePlayerPropertyAck checked[XCX_NATIVE_PLAYER_ACKS];
        all.ack_count=p->ack_count+j->enemy.ack_count;
        memcpy(all.acks,p->acks,p->ack_count*sizeof *all.acks);
        memcpy(all.acks+p->ack_count,j->enemy.acks,j->enemy.ack_count*sizeof *all.acks);
        if(!STAGE(STAGE_ACKS,joint_pending(*child,*control,outbound?XCX_NATIVE_PLAYER_ACK_SENT:XCX_NATIVE_PLAYER_ACK_RECEIVED,
            &all,j,checked))){
            if(!pass("exact property acknowledgement"))return 0;
            memcpy(checked,all.acks,p->ack_count*sizeof *checked);
        }
        memcpy(acks,checked,p->ack_count*sizeof *acks);
    } else if(!xcx_native_player_pending_acks(*child,*control,outbound?flow.remote_id:flow.local_id,
        outbound?XCX_NATIVE_PLAYER_ACK_SENT:XCX_NATIVE_PLAYER_ACK_RECEIVED,p,
        outbound?&flow.received:&flow.sent,acks,rd)){
        if(!pass("exact property acknowledgement"))return 0;
        memcpy(acks,p->acks,p->ack_count*sizeof *acks);
    }
    if(p->control_count || j->enemy.control_count) {
        /* A kind0 marker only purges old native reassembly. Validate its exact
           successful publication and current deque using an ACK-shaped view;
           the original control bytes, not this view, reach the native parser. */
        XcxNativePlayerPacket markers={0};XcxNativePlayerPropertyAck checked[XCX_NATIVE_PLAYER_ACKS];
        markers.ack_count=p->control_count+j->enemy.control_count;
        for(unsigned i=0;i<p->control_count;i++) {
            markers.acks[i].native_id=p->controls[i].native_id;
            markers.acks[i].sequence=p->controls[i].sequence;
        }
        for(unsigned i=0;i<j->enemy.control_count;i++) {
            markers.acks[p->control_count+i].native_id=j->enemy.controls[i].native_id;
            markers.acks[p->control_count+i].sequence=j->enemy.controls[i].sequence;
        }
        flow.refusal="exact completion marker history/deque";
        if(joint) {
            if(!STAGE(STAGE_MARKERS,joint_pending(*child,*control,outbound?XCX_NATIVE_PLAYER_ACK_RECEIVED:XCX_NATIVE_PLAYER_ACK_SENT,
                &markers,j,checked)) && !pass("completion marker history"))return 0;
        } else if(!xcx_native_player_pending_acks(*child,*control,outbound?flow.local_id:flow.remote_id,
            outbound?XCX_NATIVE_PLAYER_ACK_RECEIVED:XCX_NATIVE_PLAYER_ACK_SENT,&markers,
            outbound?&flow.sent:&flow.received,checked,rd) && !pass("completion marker history"))return 0;
    }
    XcxNativePlayerPacketTicket ticket={.peer_id=outbound?flow.role:peer,
        .native_id=outbound?flow.local_id:flow.remote_id,.baseline=outbound?&flow.tx:&flow.rx,
        .pending_ack_count=p->ack_count,.pending_acks=acks};
    if(!STAGE(STAGE_TICKET,battle_ticket(outbound,*child,*control,fresh_defeat,j,&ticket,deferred_zero)) && !pass("battle ticket"))return 0;
    flow.refusal="pinned property values";
    if(!STAGE(STAGE_ADMIT,xcx_native_player_packet_admit(p,&ticket,next))) {
        static unsigned reports;static const char *last;static unsigned last_key,last_offset;
        unsigned key=0,offset=0,base=0,value=0;const char *check=xcx_native_player_packet_admit_reason(&key,&offset,&base,&value);
        if(reports<16 && (check!=last || key!=last_key || offset!=last_offset)) {
            reports++;last=check;last_key=key;last_offset=offset;
            rt_log("native remote player: %s value admission refused: %s key %u offset %u baseline %02x value %02x (records %u)",
                outbound?"outbound":"inbound",check,key,offset,base,value,p->record_count);
        }
        if(!pass(check))return 0;
        *next=*ticket.baseline;   /* passthrough: keep the current baseline */
        /* V253: no baseline yet and the refused packet is the remote player's
           first whole record with status rows: the baseline comes from it. */
        if(!next->valid && !outbound && xcx_native_player_packet_first_full(p,&ticket,next)) {
            static unsigned notes;
            if(notes<4){notes++;rt_log("native remote player: first whole record of %llx carries status rows (key mask %04x); baseline taken from it",
                (unsigned long long)next->native_id,p->records[0].key_mask);}
        }
    }
    /* At most four native post-reader appearance notifications plus our one
       explicit creation command; start from the drained controller queue. */
    if(!outbound && relaxed_flow() && !inbound_status_rows(p) && !pass("status row source")) {
        flow.refusal="relaxed status row source";return 0;
    }
    if(!outbound && p->fragment_count && !fragments_assemble(p) && !pass("fragment reassembly"))return 0;
    flow.refusal="native command capacity";
    unsigned records=p->record_count+p->fragment_count+j->enemy_record_count;
    if(!outbound && records && !capacity(records+1)) {
        /* Relaxed (V111): while the verified paused world (map or menu) does
           not drain the native command lists, the property section waits for
           native retransmission and the roster view (reliable actions,
           acknowledgements) is still delivered. V110 automated guest map: this
           PRE refusal of a whole carrier closed the local backend after ~4 s. */
        if(relaxed_flow() && xcx_native_players_paused_since(plat_now_ms()))
            flow.refusal="native command capacity (paused world)";
        return 0;
    }
    return 1;
}
/* Only a property-level refusal may release the roster view: the carrier's
   reliable subrecords were admitted, or only its property framing failed. */
static int property_level_refusal(void) {
    /* Relaxed (V108): a refused reassembled publication or status source is a
       property refusal too; the reliable roster records sharing its carrier
       are still delivered (V107 manual: they were held with it). */
    return flow.roster_admitted || (flow.refusal && (!strcmp(flow.refusal,"property framing") ||
        !strcmp(flow.refusal,"relaxed reassembled publication") || !strcmp(flow.refusal,"relaxed status row source") ||
        !strcmp(flow.refusal,"native command capacity (paused world)") ||
        !strcmp(flow.refusal,"enemy record dispatch (property)")));
}
static void withheld_log(unsigned outbound,const char *why,size_t size,size_t view,unsigned fragments) {
    uint64_t count=++flow.withheld_count[outbound];
    int changed=flow.withheld_reason[outbound]!=why;
    if((!changed || flow.withheld_reports[outbound]>=8) && (count&255))return;
    if(changed && flow.withheld_reports[outbound]<8)flow.withheld_reports[outbound]++;
    flow.withheld_reason[outbound]=why;
    rt_log("native property withheld %s: ms %llu reason %s count %llu; reliable roster view %llu of %llu bytes, %u fragments delivered, property left to native retransmission",
        outbound?"outbound":"inbound",(unsigned long long)plat_now_ms(),why?why:"unknown",(unsigned long long)count,
        (unsigned long long)view,(unsigned long long)size,fragments);
    if(flow.status_refusal.term)
        rt_log("native property withheld status: term %s slot %u definition %u state %u local %u source %08x remaining-bits %08x duration-bits %08x; sampled bytes only",
            flow.status_refusal.term,flow.status_refusal.slot,flow.status_refusal.definition,flow.status_refusal.state,
            flow.status_refusal.local,flow.status_refusal.source,flow.status_refusal.remaining,flow.status_refusal.duration);
}
int xcx_native_player_flow_dispatch_roster(const void *bytes,size_t size,void *out,size_t capacity,size_t *out_size){
    if(out_size)*out_size=0;
    if(!out || !out_size || !flow.enabled || atomic_flag_test_and_set_explicit(&lock,memory_order_acquire))return 0;
    /* Called right after a PRE refusal of this exact carrier. Only a
       property-level refusal yields a view; the caller re-admits it at PRE. */
    const char *why=flow.refusal;size_t n=0;unsigned fragments=0;int result=0;
    if(property_level_refusal() && xcx_native_player_packet_roster_view(bytes,size,out,capacity,&n,&fragments)) {
        withheld_log(0,why,size,n,fragments);*out_size=n;result=1;
    }
    atomic_flag_clear_explicit(&lock,memory_order_release);return result;
}
const char *xcx_native_player_flow_refusal(void){return flow.refusal;}
/* Where the other player is, for this game's own enemies (coop_native_guest_enemies.c): the position the party list
   keeps for the slot it holds here (entry +0xd50, the one the minimap's arrow for it follows, coop_map_markers.c),
   else its Skell's place while it reports riding (coop_native_skell.c xcx_native_skell_teammate_place), else its
   character's actor while that is still the bound remote player. 0 while none is known. The party list comes
   first: after this game's own fast travel the other Skell object's position was found to hold a place next to
   this player (a pair run: 450 m from the guest's placements while the host stood 3.4 km away). */
static int finite3(const float xyz[3]){return isfinite(xyz[0]) && isfinite(xyz[1]) && isfinite(xyz[2]) && (xyz[0]!=0.0f || xyz[2]!=0.0f);}
int xcx_native_player_flow_teammate_place(float xyz[3]){
    if(!xyz || !flow.enabled)return 0;
    uint64_t holder=0,owner=0;uint8_t present=0;
    if(remote_slot && remote_slot<=3 && rd(MAIN(0x1d55158),&holder,8) && rd(holder,&owner,8) && owner) {
        uint64_t entry=owner+0x1d240+(uint64_t)remote_slot*0xdd0;   /* the party list (coop_map_markers.c party_entry) */
        if(rd(entry+0xdb6,&present,1) && present && rd(entry+0xd50,xyz,12) && finite3(xyz))return 1;
    }
    int where=xcx_native_skell_teammate_place(xyz);
    if(where==2 && finite3(xyz))return 1;
    return where==1 && flow.ready && flow.remote_handle && resolve(flow.remote_handle)==flow.remote_actor &&
       rd(flow.remote_actor+0x50,xyz,12) && finite3(xyz);
}
int xcx_native_player_flow_remote_hp(int32_t *hp){
    /* Read only: the remote player's current HP from its native battle class. */
    if(!hp || !flow.enabled || !flow.ready || !flow.remote_actor)return 0;
    uint64_t battle=field(flow.remote_actor,0x200);
    return battle && field(battle,0x10)==flow.remote_actor && rd(battle+0x250,hp,4);
}
/* Relaxed (V96): an outbound carrier whose property framing fails only
   because it carries the original publisher's removal record for the enemy a
   world reset retired. Returns the view without those records; the caller
   then submits the view to the full outbound admission and sends it only if
   that admits it. The native removal node stays queued (the pending scans
   pass over the retired identity). flow.refusal is left unchanged. */
int xcx_native_player_flow_strip_removal(const void *bytes,size_t size,void *out,size_t capacity,size_t *out_size){
    if(out_size)*out_size=0;
    if(!out || !out_size || !flow.enabled || flow.role!=1 || !relaxed_flow() ||
       !flow.refusal || strcmp(flow.refusal,"property framing"))return 0;
    /* V269: passthrough refuses no carrier for a removal record (see the gate
       in packet()), so there is nothing to cut out; the original's carrier
       goes out as the original built it. */
    if(xcx_native_passthrough())return 0;
    pending_retired();
    uint64_t ids[XCX_NATIVE_RETIRED_IDS];unsigned count=xcx_native_player_pending_retired_ids(ids,XCX_NATIVE_RETIRED_IDS),stripped=0;
    /* V268 (user's V267 session native-manual-v267-boss-20261123-181143000-28988:
       after the host's fast travel the guest kept copies of enemies the host
       had long removed, they stood frozen, its 48 slots stayed full and the
       affinity boss was "not mirrored until one frees"; host log: 15 carriers
       sent "without removal record(s)", 52 removals "not acknowledged", 3
       acknowledged; V265 without such carriers: 32 acknowledged). The set of
       retired ids also holds every enemy a slot retired in the ordinary way
       (a death, a swap for a nearer enemy), so once a carrier failed for one
       stale removal record of the world reset, the removal records of those
       ordinary retirements were cut out with it and never reached the guest.
       The original removal of a shared natural enemy that died or left is
       exactly what the admission above lets pass (milestone 2); only the
       others are left out. */
    unsigned listed=count;
    count=xcx_native_strip_ids(ids,count,xcx_native_enemies_natural_dead_id);
    {static unsigned notes;
     if(count<listed && notes<16){notes++;rt_log("native remote player: outbound carrier failed its framing: of %u retired enemy ids %u are ordinary retirements whose removal records stay in the carrier",listed,listed-count);}}
    if(!count || !xcx_native_player_packet_strip_removal(bytes,size,ids,count,out,capacity,out_size,&stripped))return 0;
    static unsigned reports;static unsigned last_count;
    if(reports<8 || count!=last_count){reports++;last_count=count;rt_log("native remote player: outbound carrier without %u removal record(s) of %u retired enemies, latest %llx (%zu of %zu bytes)",
        stripped,count,(unsigned long long)ids[count-1],*out_size,size);
        /* Milestone 2 diagnostic: the stripped record's 16 bytes. */
        const unsigned char *b=bytes;
        for(size_t i=0;i+16<=size && reports<=4;i++){
            uint64_t id;memcpy(&id,b+i,8);int listed=0;
            for(unsigned k=0;k<count;k++)if(id && id==ids[k])listed=1;
            if(listed && b[i+14]==1){
                char hex[33];for(unsigned k=0;k<16;k++)snprintf(hex+2*k,3,"%02x",b[i+k]);
                rt_log("native remote player: removal record at +%zu: %s (dead natural %d)",i,hex,xcx_native_enemies_natural_dead_id(id));
                break;
            }
        }
    }
    return 1;
}
int xcx_native_player_flow_send_roster(const void *bytes,size_t size,void *out,size_t capacity,size_t *out_size){
    if(out_size)*out_size=0;
    if(!out || !out_size || !flow.enabled || atomic_flag_test_and_set_explicit(&lock,memory_order_acquire))return 0;
    /* Called only after the outbound gate refused this carrier. The roster
       view still faces the ordinary roster-only send admission afterwards. */
    const char *why=flow.refusal;size_t n=0;unsigned fragments=0;int result=0;
    if(property_level_refusal() && xcx_native_player_packet_roster_view(bytes,size,out,capacity,&n,&fragments)) {
        withheld_log(1,why,size,n,fragments);*out_size=n;result=1;
    }
    atomic_flag_clear_explicit(&lock,memory_order_release);return result;
}
static int xcx_native_player_flow_receive_roster_timed(uint64_t peer,const void *bytes,size_t size,
    void *out,size_t capacity,size_t *out_size){
    if(out_size)*out_size=0;
    if(!out || !out_size || !flow.enabled || !flow.ready ||
       atomic_flag_test_and_set_explicit(&lock,memory_order_acquire))return 0;
    int result=0,deferred=0;uint64_t child=0,control=0;
    XcxNativeJointPacket original,projected;XcxNativePlayerBaseline next;XcxNativeEnemyWireNext enemy_next;
    int admitted=packet(0,0,peer,bytes,size,&original,&next,&enemy_next,&child,&control,&deferred);
    if(admitted==2)goto done;   /* V256: delivered as it is; no view replaces it */
    if(!admitted && !deferred && xcx_native_passthrough() && xcx_native_enemy_slots()>1 && flow.refusal &&
       !strcmp(flow.refusal,"property framing")) {
        /* V226 (V224 manual: movement of the other Skell arrived late and in
           jumps; the guest refused about 8 of the host's carriers per second
           after a first run of 404, each for one delta record of an enemy the
           guest had never created, and with each carrier the host's
           acknowledgements of the guest's Skell records were lost: the guest
           sent the same full record 60 times a second and received no
           acknowledgement). Framing refuses a delta of an unknown enemy id so
           that the sender retransmits it until a full record has introduced
           the enemy. That stays; what it must not do is take the rest of the
           carrier with it. The carrier is delivered without those records:
           to the original receiver they are lost records, which the original
           sender retransmits, exactly as before. */
        size_t n=0;unsigned stripped=0;uint64_t first=0;
        uint64_t ids[XCX_NATIVE_JOINT_ENEMIES];unsigned count=joint_ids(ids);
        if(xcx_native_joint_packet_strip_unbound(bytes,size,ids,count,out,capacity,&n,&stripped,&first) &&
           packet(0,0,peer,out,n,&projected,&next,&enemy_next,&child,&control,NULL)==1) {
            static unsigned reports;static uint64_t carriers,records,last_ms;uint64_t now=plat_now_ms();
            carriers++;records+=stripped;
            if(reports<8 || now-last_ms>=5000) {
                if(reports<8)reports++;
                last_ms=now;
                rt_log("native remote player: inbound carrier %zu bytes names %u delta(s) of an enemy this game has not created (first %llx); delivered without them (%zu bytes), the sender retransmits them; so far %llu carriers, %llu records",
                    size,stripped,(unsigned long long)first,n,(unsigned long long)carriers,(unsigned long long)records);
            }
            *out_size=n;result=1;goto done;
        }
        flow.refusal="property framing";
    }
    if(!admitted && !deferred && relaxed_flow() && flow.refusal && !strcmp(flow.refusal,"native roster subrecords")) {
        /* V86/V87: a held reliable message (a target this side has not
           received yet, or a stale previous-world record) also held every
           property record sharing its carrier - including the publication
           that would resolve it. Deliver the carrier's property-only view
           instead: to the original receiver this is ordinary loss of the
           reliable fragments, which the sender retransmits unchanged. */
        const char *why=flow.refusal;unsigned value=0,expected=0;
        const char *roster_why=xcx_native_session_roster_reason(&value,&expected);size_t n=0;
        if(xcx_native_player_packet_property_view(bytes,size,out,capacity,&n) &&
           packet(0,0,peer,out,n,&projected,&next,&enemy_next,&child,&control,NULL)==1) {
            static unsigned reports;
            /* V170: every change of the roster refusal is logged with the
               carrier's fragments and the native RX/TX positions. */
            static char last_detail[256];
            const char *detail=xcx_native_session_roster_detail();
            if(reports<16 || (reports<200 && strcmp(last_detail,detail))){reports++;
                snprintf(last_detail,sizeof last_detail,"%s",detail);
                rt_log("native remote player: property-only view delivered (%zu of %zu bytes) while the reliable section is held: %s / %s value %u expected %u; %s",
                n,size,why,roster_why,value,expected,detail);}
            *out_size=n;result=1;goto done;
        }
        flow.refusal=why;
    }
    if(!admitted && !deferred && xcx_native_passthrough()) {
        /* V231 (V230 manual: at a crowded destination the guest's Skell
           records stop leaving about ten seconds after arriving, while the
           guest holds 2 to 10 inbound carriers per 5 s for "enemy record
           admission" - a new host enemy is held for up to 3 s until a slot
           takes it - or "native command capacity"). A held carrier loses its
           whole property section, and with it the other game's
           acknowledgements of our own records. The original writes an
           acknowledgement once (0xbbd1a4 marks the entry as written) and
           repeats it only when the publication is retransmitted, so a lost
           one is not simply sent again. As for the trimmed carrier of V226:
           the records that were refused stay refused, and the
           acknowledgements and reliable messages of the same carrier are
           delivered. Whether this is what stops the guest's records is not
           established. */
        const char *why=flow.refusal;int roster_admitted=flow.roster_admitted;size_t n=0;unsigned acks=0;
        if(xcx_native_player_packet_ack_view(bytes,size,out,capacity,&n,&acks) &&
           packet(0,0,peer,out,n,&projected,&next,&enemy_next,&child,&control,NULL)==1) {
            static unsigned reports;static uint64_t carriers,last_ms;uint64_t now=plat_now_ms();
            carriers++;
            if(reports<8 || now-last_ms>=5000) {
                if(reports<8)reports++;
                last_ms=now;
                rt_log("native remote player: inbound carrier %zu bytes held (%s): its %u acknowledgement(s) and reliable messages delivered without the records (%zu bytes); so far %llu carriers",
                    size,why?why:"?",acks,n,(unsigned long long)carriers);
            }
            *out_size=n;result=1;goto done;
        }
        flow.refusal=why;flow.roster_admitted=roster_admitted;
    }
    if(!admitted && !deferred) {
        /* A refused property section must not hold the reliable messages in
           the same carrier: the native sender retransmits an unacknowledged
           property, but an undelivered reliable sequence blocks every later
           one (V59/V61 manual wedges). Deliver the native roster-only view
           only when it alone is admissible with no property and no defeat. */
        const char *why=flow.refusal;size_t n=0;unsigned fragments=0;
        if(!property_level_refusal() ||
           !xcx_native_player_packet_roster_view(bytes,size,out,capacity,&n,&fragments))goto done;
        if(packet(0,0,peer,out,n,&projected,&next,&enemy_next,&child,&control,NULL)!=-1)goto done;
        withheld_log(0,why,size,n,fragments);
        *out_size=n;result=1;goto done;
    }
    if(admitted!=0 || !deferred)goto done;
    const XcxNativePlayerPacket *p=&original.player;
    if(!p->roster.fragment_count || p->roster_size>capacity)goto done;
    for(unsigned i=0;i<p->record_count;i++)if(p->records[i].native_id!=flow.remote_id)goto done;
    /* The zero property has no defeat authority. Recheck the complete roster
       view independently; -1 means no properties and no fresh defeat. */
    if(packet(0,0,peer,p->roster_bytes,p->roster_size,&projected,&next,&enemy_next,&child,&control,NULL)!=-1)goto done;
    memcpy(out,p->roster_bytes,p->roster_size);*out_size=p->roster_size;result=1;
done:
    atomic_flag_clear_explicit(&lock,memory_order_release);return result;
}
static void property_wire_observe(const XcxNativePlayerPacket *p,unsigned receiving) {
    const char *enabled=cfg_get("XCX_NATIVE_STATUS_QUEUE_OBSERVE");
    if(!enabled || strcmp(enabled,"1"))return;
    typedef struct Shape {
        uint64_t id;unsigned mask,marker,definition[3],revision[3];int length[3];
    } Shape;
    static Shape last[2];static unsigned reports[2],started[2];
    if(receiving>1 || reports[receiving]>=24)return;
    for(unsigned i=0;i<p->record_count && reports[receiving]<24;i++) {
        const XcxNativePlayerPropertyRecord *r=&p->records[i];Shape s={0};
        if(r->native_id!=(receiving?flow.remote_id:flow.local_id))continue;
        s.id=r->native_id;s.mask=r->key_mask&0x1c00u;
        /* Ordinary position deltas omit status fields. Save the finite log
           budget for status records and subsequent full omission snapshots. */
        if(!s.mask && (!started[receiving] || r->kind!=3))continue;
        if(s.mask)started[receiving]=1;
        s.marker=(r->key_mask&(1u<<9))?r->values[9][0]:2;
        const unsigned char *rows[3]={r->effect_row,r->effect_row_second,r->effect_row_third};
        for(unsigned j=0;j<3;j++) {
            s.length[j]=!(s.mask&(1u<<(10+j)))?-1:rows[j]?80:0;
            if(s.length[j]==80){memcpy(&s.definition[j],rows[j]+16,4);s.revision[j]=rows[j][72];}
        }
        if(!memcmp(&s,&last[receiving],sizeof s))continue;
        last[receiving]=s;reports[receiving]++;
        rt_log("native property wire observe: ms %llu role %u phase %s id %llx sequence %u purge %u kind %u marker %u status-mask %x lengths %d,%d,%d definitions %u,%u,%u revisions %u,%u,%u; validated original bytes, -1 omission 0 deletion 80 row",
            (unsigned long long)plat_now_ms(),flow.role,receiving?"PRE":"SEND",(unsigned long long)s.id,
            r->sequence,r->purge_sequence,r->kind,s.marker,s.mask,s.length[0],s.length[1],s.length[2],
            s.definition[0],s.definition[1],s.definition[2],s.revision[0],s.revision[1],s.revision[2]);
    }
}
static unsigned flow_rebinds_count(void){return flow_rebinds;}
/* V93 diagnostics (V92 manual: after a world reset property carriers passed
   both gates but the remote object's pose and HP never changed). The first
   10 dispatched/sent property carriers at session start and after each world
   rebind log every record's kind, sequence, purge and key mask, and the remote
   object's pose before and after the original dispatch. */
static unsigned record_reports[2];static float record_pose_before[3];
static void record_report(unsigned direction,const char *phase,const XcxNativeJointPacket *j,int success) {
    if(record_reports[direction]>=10)return;
    if(direction==0 && phase[0]=='P')record_reports[direction]++;
    if(direction==1)record_reports[direction]++;
    const XcxNativePlayerPacket *p=&j->player;char text[256]="";size_t used=0;
    for(unsigned i=0;i<p->record_count && used<sizeof text-48;i++)
        used+=(size_t)snprintf(text+used,sizeof text-used,"%s%llx/k%u/s%u/p%u/m%04x",i?",":"",
            (unsigned long long)p->records[i].native_id,p->records[i].kind,p->records[i].sequence,
            p->records[i].purge_sequence,p->records[i].key_mask);
    float pose[3]={0};
    if(flow.remote_object)(void)rd(flow.remote_object+0xe8,pose,12);
    if(direction==0 && phase[0]=='P')memcpy(record_pose_before,pose,sizeof pose);
    /* V96: native queue lengths (TX child+b0, RX child+130, count at +0x40)
       and, for the first three inbound dispatches of each window, a raw dump
       of the remote network object, to find the receive state a world reset
       changes (V95: records reached the original dispatch with success but
       were neither applied nor acknowledged after the reset). */
    uint64_t child=flow.dispatch_child,tx=0,rx=0;
    if(!child){XcxLocalBackendStatus b={0};if(xcx_local_backend_status(&b))child=field(b.peer.object,0x40);}
    if(child){(void)rd(child+0xb0+0x40,&tx,8);(void)rd(child+0x130+0x40,&rx,8);}
    rt_log("native remote player: record report %s %s rebinds %u records %u [%s] acks %u enemy-records %u success %d remote-object %llx pose %.3f,%.3f,%.3f%s queues tx %llu rx %llu",
        direction?"outbound":"inbound",phase,flow_rebinds_count(),p->record_count,text,p->ack_count,j->enemy_record_count,success,
        (unsigned long long)flow.remote_object,pose[0],pose[1],pose[2],
        direction==0 && phase[0]=='A' && !memcmp(pose,record_pose_before,sizeof pose)?" (unchanged)":"",
        (unsigned long long)tx,(unsigned long long)rx);
    if(direction==0 && record_reports[0]<=3 && flow.remote_object) {
        unsigned char object[0x180];char hex[2*sizeof object+1];
        if(rd(flow.remote_object,object,sizeof object)) {
            for(unsigned i=0;i<sizeof object;i++)snprintf(hex+2*i,3,"%02x",object[i]);
            rt_log("native remote player: remote object %s %s dump %llx+0: %s",phase,flow_rebinds_count()?"after-rebind":"start",
                (unsigned long long)flow.remote_object,hex);
        }
    }
}
static int xcx_native_player_flow_packet_timed(int outbound,uint64_t peer,const void *bytes,size_t size,int sent) {
    if(!flow.enabled)return -1;
    if(atomic_flag_test_and_set_explicit(&lock,memory_order_acquire))return 0;
    /* V254: the session asks twice about every outbound carrier, before the
       send and after it (sent=1) with the same bytes. Passthrough keeps the
       first answer for the second call instead of decoding and judging the
       carrier again; the after-send step needs only what was staged. */
    static struct { const void *bytes;size_t size;int valid,result;unsigned char head[32];
        XcxNativeJointPacket j;XcxNativePlayerBaseline next;XcxNativeEnemyWireNext enemy_next;uint64_t child,control; } last_out;
    static XcxNativeJointPacket j;XcxNativePlayerPacket *p=&j.player;
    XcxNativePlayerBaseline next;XcxNativeEnemyWireNext enemy_next;uint64_t child=0,control=0;
    int r,native=xcx_native_passthrough();
    if(native && outbound && sent && last_out.valid && last_out.bytes==bytes && last_out.size==size &&
       !memcmp(last_out.head,bytes,size<sizeof last_out.head?size:sizeof last_out.head)) {
        j=last_out.j;next=last_out.next;enemy_next=last_out.enemy_next;child=last_out.child;control=last_out.control;r=last_out.result;
        last_out.valid=0;
    } else {
        r=packet(outbound,0,peer,bytes,size,&j,&next,&enemy_next,&child,&control,NULL);
        last_out.valid=0;
        if(r==2) {   /* V256: unread by our parser; the original's to send and to read */
            static unsigned unread[2];static uint64_t unread_log;uint64_t now_ms=plat_now_ms();
            unread[!!outbound]++;
            if(now_ms-unread_log>=5000){unread_log=now_ms;
                rt_log("native remote player: carriers our parser did not read, passed on unchanged: outbound %u inbound %u (total)",unread[1],unread[0]);}
            atomic_flag_clear_explicit(&lock,memory_order_release);return 1;
        }
        if(native && outbound && !sent && bytes && size) {
            last_out.bytes=bytes;last_out.size=size;last_out.result=r;last_out.valid=1;
            memcpy(last_out.head,bytes,size<sizeof last_out.head?size:sizeof last_out.head);
            last_out.j=j;last_out.next=next;last_out.enemy_next=enemy_next;last_out.child=child;last_out.control=control;
        }
    }
    if(r && outbound && sent)opaque_wire_count(1,&j,size);
    if(r==1 && (outbound?sent:!sent)) {
        /* V228 diagnostic (V227 manual: in an area with 58 shared enemies the
           host published its Skell's position 60 times a second and sent no
           Skell record for minutes): what the original sender put into the
           carriers that went out, per 5 s. V229 (V228 manual: those carriers
           were not full - about 780 bytes with 8 or 9 enemy deltas and no
           player or Skell record - while the guest sent its whole player
           record in every carrier, unacknowledged): the same for the carriers
           admitted at receive, with the acknowledgements by what they name
           and the player records by kind. */
        static struct { uint64_t since;unsigned carriers,bytes,full,acks_local,acks_remote,acks_enemy,acks_opaque,acks_other,sacks,messages,
            player_full,player_delta,player_fragments,enemy_full,enemy_delta,opaque,controls; } comp[2];
        unsigned d=!!outbound;uint64_t now=plat_now_ms();
        if(!comp[d].since)comp[d].since=now;
        comp[d].carriers++;comp[d].bytes+=(unsigned)size;comp[d].full+=size>=1300;
        for(unsigned k=0;k<p->ack_count;k++) {
            if(p->acks[k].native_id==flow.local_id)comp[d].acks_local++;
            else if(p->acks[k].native_id==flow.remote_id)comp[d].acks_remote++;
            else comp[d].acks_other++;
        }
        comp[d].acks_enemy+=j.enemy.ack_count;comp[d].acks_opaque+=j.opaque_ack_count;
        comp[d].sacks+=p->roster.ack_count;comp[d].messages+=p->roster.fragment_count;
        for(unsigned k=0;k<p->record_count;k++){if(p->records[k].kind==3)comp[d].player_full++;else comp[d].player_delta++;}
        comp[d].player_fragments+=p->fragment_count;comp[d].opaque+=j.opaque_record_count;
        comp[d].controls+=p->control_count+j.enemy.control_count+j.opaque_control_count+j.enemy_removal_count;
        for(unsigned k=0;k<j.enemy_record_count;k++){if(j.enemy_records[k].kind==3)comp[d].enemy_full++;else comp[d].enemy_delta++;}
        if(now-comp[d].since>=5000) {
            static unsigned reports[2];
            if(reports[d]<720){reports[d]++;
                uint64_t child_now=0,tx=0,rx=0;XcxLocalBackendStatus b={0};
                if(xcx_local_backend_status(&b))child_now=field(b.peer.object,0x40);
                if(child_now){(void)rd(child_now+0xb0+0x40,&tx,8);(void)rd(child_now+0x130+0x40,&rx,8);}
                rt_log("native remote player: %s carriers %llu ms: %u carriers, %u bytes (%u of 1300 bytes or more); property acknowledgements naming the local player %u, the remote player %u, enemies %u, Skells %u, other %u; selective %u, reliable messages %u; records: player full %u delta %u fragments %u, enemy full %u delta %u, Skell %u, controls and removals %u; original publication queues tx %llu rx %llu",
                    outbound?"outbound":"inbound",(unsigned long long)(now-comp[d].since),comp[d].carriers,comp[d].bytes,comp[d].full,
                    comp[d].acks_local,comp[d].acks_remote,comp[d].acks_enemy,comp[d].acks_opaque,comp[d].acks_other,comp[d].sacks,comp[d].messages,
                    comp[d].player_full,comp[d].player_delta,comp[d].player_fragments,comp[d].enemy_full,comp[d].enemy_delta,comp[d].opaque,comp[d].controls,
                    (unsigned long long)tx,(unsigned long long)rx);}
            /* V231 (V230 manual: at a crowded destination the guest's
               carriers held only acknowledgements for minutes while its Skell
               published on every update; original publication queue tx 1):
               the first nodes of that queue as they are (child +0xb0: map
               +0x18, start +0x38, count +0x40; 56 nodes of 0x48 bytes per
               block; 0xbaedc4..0xbaedf0), when no player or Skell record
               left in the window. Read only. */
            if(outbound && !comp[d].opaque && !comp[d].player_full && !comp[d].player_delta) {
                XcxLocalBackendStatus b2={0};uint64_t child2=0,map=0,start=0,count=0;
                if(xcx_local_backend_status(&b2))child2=field(b2.peer.object,0x40);
                if(child2 && rd(child2+0xb0+0x18,&map,8) && rd(child2+0xb0+0x38,&start,8) && rd(child2+0xb0+0x40,&count,8) && map && count) {
                    static unsigned dumps;
                    for(unsigned k=0;k<count && k<3 && dumps<60;k++) {
                        uint64_t block=field(map,(unsigned)(((start+k)/56)*8)),node=block+((start+k)%56)*0x48;unsigned char raw[0x48];
                        if(!block || !rd(node,raw,sizeof raw))break;
                        char hex[2*sizeof raw+1];for(unsigned m=0;m<sizeof raw;m++)snprintf(hex+2*m,3,"%02x",raw[m]);
                        dumps++;
                        rt_log("native remote player: original publication queue node %u of %llu (no player or Skell record left in the last window): %s",
                            k,(unsigned long long)count,hex);
                    }
                }
            }
            memset(&comp[d],0,sizeof comp[d]);comp[d].since=now;
        }
    }
    if(r==1 && sent && native) {
        /* V254: no publication history (it existed for the queue walks). */
        if(outbound) {
            if(j.enemy_record_count)(void)xcx_native_enemy_wire_commit(1,&enemy_next);
            flow.tx=next;
        }
    } else if(r==1 && sent) {
        if(!outbound || ((p->record_count || p->fragment_count) && !STAGE(STAGE_HISTORY,xcx_native_player_pending_record(&flow.sent,child,control,flow.local_id,
            XCX_NATIVE_PLAYER_ACK_RECEIVED,p))) || !STAGE(STAGE_HISTORY,enemy_history(1,child,control,&j))) {
            if(!pass("sent publication history")){fault("sent publication history");r=0;}
        } else if(j.enemy_record_count && !xcx_native_enemy_wire_commit(1,&enemy_next)) {
            if(!pass("sent enemy publication outcome")){fault("sent enemy publication outcome");r=0;}
        } else flow.tx=next;
    }
    if(r==1 && outbound && sent)property_wire_observe(p,0);
    if(r==1 && outbound && sent && p->record_count)record_report(1,"SENT",&j,1);
    unsigned direction=!!outbound;
    {   /* Hold summary every 5 s per direction: how many carriers carrying
           property records or acknowledgements were held, and the last reason.
           Diagnostic only. */
        static unsigned held[2],passed[2];static const char *last[2];static uint64_t since;
        if(p->record_count+j.enemy_record_count+p->ack_count+j.enemy.ack_count) {
            if(r==0){held[direction]++;last[direction]=flow.refusal;}else if(r==1)passed[direction]++;
        }
        uint64_t now=plat_now_ms();
        if(!since)since=now;
        if(now-since>=5000) {
            {   char text[512];int n=0;text[0]=0;
                for(unsigned i=0;i<STAGE_COUNT && n>=0 && (size_t)n<sizeof text;i++)
                    n+=snprintf(text+n,sizeof text-(size_t)n," %s %llu ms/%llu",stage_names[i],
                        (unsigned long long)(stage_ns[i]/1000000),(unsigned long long)stage_calls[i]);
                static unsigned stage_reports;
                if(stage_reports<720){stage_reports++;rt_log("native packet gate stages 5 s:%s",text);}
                memset(stage_ns,0,sizeof stage_ns);memset(stage_calls,0,sizeof stage_calls);
            }
            if(held[0]||held[1])
                rt_log("native remote player: property hold summary 5 s: outbound held %u passed %u last %s; inbound held %u passed %u last %s",
                    held[1],passed[1],last[1]?last[1]:"-",held[0],passed[0],last[0]?last[0]:"-");
            memset(held,0,sizeof held);memset(passed,0,sizeof passed);memset(last,0,sizeof last);since=now;
        }
    }
    if(r==0 && flow.initialized && !flow.closing && flow.refusal_reports[direction]<4 &&
       flow.reported_refusal[direction]!=flow.refusal && flow.slot.phase==XCX_NATIVE_SLOT_RESERVED) {
        flow.refusal_reports[direction]++;flow.reported_refusal[direction]=flow.refusal;
        rt_log("native remote player: property gate held %s bytes %llu: %s; records %u acknowledgements %u",
            outbound?"outbound":"inbound",(unsigned long long)size,flow.refusal?flow.refusal:"unknown",p->record_count+j.enemy_record_count,p->ack_count+j.enemy.ack_count);
        if(flow.refusal && !strcmp(flow.refusal,"native roster subrecords")) {
            unsigned value=0,expected=0;const char *why=xcx_native_session_roster_reason(&value,&expected);
            rt_log("native remote player: roster refusal %s value %u expected %u; %s",why,value,expected,xcx_native_session_roster_detail());
        }
        if(flow.status_refusal.term)
            rt_log("native remote player: status18 bank refusal %s term %s sample %u slot %u definition %u state %u local %u handle %08x source %08x remaining-bits %08x duration-bits %08x angle-bits %08x; sampled bytes only",
                outbound?"outbound":"inbound",flow.status_refusal.term,flow.status_refusal.sample,
                flow.status_refusal.slot,flow.status_refusal.definition,flow.status_refusal.state,flow.status_refusal.local,
                flow.status_refusal.handle,flow.status_refusal.source,flow.status_refusal.remaining,
                flow.status_refusal.duration,flow.status_refusal.angle);
        /* Preserve bounded refusal changes (at most four per direction), so
           a transient first refusal cannot hide a later admission boundary.
           The caller owns these packet bytes; this reads no additional guest
           memory and does not change admission, history or native callbacks. */
        if(bytes && size<=XCX_NATIVE_PLAYER_PACKET_MAX) {
            static const char digits[]="0123456789abcdef";
            const unsigned char *raw=bytes;
            for(size_t offset=0;offset<size;offset+=64) {
                char hex[129];size_t count=size-offset;if(count>64)count=64;
                for(size_t j=0;j<count;j++) {
                    hex[2*j]=digits[raw[offset+j]>>4];hex[2*j+1]=digits[raw[offset+j]&15];
                }
                hex[2*count]=0;
                rt_log("native remote player: held packet %s offset %u total %u hex %s",
                    outbound?"outbound":"inbound",(unsigned)offset,(unsigned)size,hex);
            }
        }
        if(size==64) {
            uint64_t section[3];memcpy(section,(const unsigned char *)bytes+40,sizeof section);
            rt_log("native remote player: held64 sections %016llx %016llx %016llx",
                (unsigned long long)section[0],(unsigned long long)section[1],(unsigned long long)section[2]);
        }
    }
    atomic_flag_clear_explicit(&lock,memory_order_release);return r;
}
static int xcx_native_player_flow_dispatch_timed(void *unused,Cpu *c,uint64_t peer,const void *bytes,size_t size,unsigned phase,int success) {
    (void)unused;uint16_t event=0;if(bytes && size>=2)memcpy(&event,bytes,2);
    if(!flow.enabled || event!=0x515)return 1;
    if(atomic_flag_test_and_set_explicit(&lock,memory_order_acquire))return 0;
    int r=1;XcxNativeJointPacket j;XcxNativePlayerPacket *p=&j.player;
    if(!phase) {
        uint64_t child=0,control=0;XcxNativePlayerBaseline next;XcxNativeEnemyWireNext enemy_next;
        int allowed=packet(0,1,peer,bytes,size,&j,&next,&enemy_next,&child,&control,NULL);
        if(allowed==2) {
            /* V256: read by the original only. The bracket is still opened
               so that the post-read hooks and the step after the reader run
               as for every carrier; nothing is staged. */
            if(flow.dispatching){r=0;goto done;}
            flow.dispatching=1;flow.next=flow.rx;flow.dispatch_id=0;flow.dispatch_notifications=0;
            flow.enemy_dispatch=0;flow.enemy_untracked=0;flow.dispatch_enemy_id=0;
            memset(&flow.enemy_next,0,sizeof flow.enemy_next);
            flow.dispatch_child=0;flow.dispatch_control=0;
            goto done;
        }
        if(allowed)opaque_wire_count(0,&j,size);
        if(allowed==0 || flow.dispatching){r=0;goto done;}
        if(allowed<0)goto done;
        if(!p->record_count && !j.enemy_record_count)goto done;
        unsigned untracked=0;
        /* V256: in passthrough the guest stages no enemy slot before the
           read (enemy_next names none); its copies follow the objects. */
        if(xcx_native_passthrough() && !enemy_next.records)untracked=!!j.enemy_record_count;
        else if(j.enemy_record_count && !xcx_native_enemy_wire_dispatch(c,0,0,&enemy_next)){
            /* V123 (relaxed): an enemy record refused at PRE is a property
               refusal; the session then dispatches the roster-only view and
               the enemy record is retransmitted (it was fatal before).
               Passthrough: the original receiver applies it; our copy
               tracking is skipped for this carrier (no staging or commit). */
            if(pass("enemy record dispatch"))untracked=1;
            else{flow.refusal=relaxed_flow()?"enemy record dispatch (property)":"enemy record dispatch";r=0;goto done;}
        }
        property_wire_observe(p,1);
        if(p->record_count)record_report(0,"PRE",&j,1);
        flow.dispatching=1;flow.next=next;flow.dispatch_id=next.native_id;flow.dispatch_notifications=0;
        /* V254 (passthrough): the original reader builds the player object
           for any complete publication of an id it does not hold (0xbaf760
           -> 0xbafe20), also when that publication is not a whole record.
           The post-read hook is told the id the carrier names, so that it
           recognises the object instead of stopping the process (V252 run
           native-auto-v252-20261122-235914); the actor still waits for a
           whole record (flow.rx.valid). */
        if(!flow.dispatch_id && xcx_native_passthrough()) {
            for(unsigned i=0;i<p->record_count && !flow.dispatch_id;i++)
                if((p->records[i].native_id>>48)==peer)flow.dispatch_id=p->records[i].native_id;
            for(unsigned i=0;i<p->fragment_count && !flow.dispatch_id;i++)
                if((p->fragments[i].native_id>>48)==peer)flow.dispatch_id=p->fragments[i].native_id;
        }
        flow.enemy_dispatch=!!j.enemy_record_count && !untracked;flow.enemy_untracked=untracked;
        flow.dispatch_enemy_id=j.enemy_id;flow.enemy_next=enemy_next;
        flow.dispatch_child=child;flow.dispatch_control=control;
    } else if(flow.dispatching && xcx_native_passthrough()) {
        /* V254: after the original reader. No second decode, no histories;
           the slot bookkeeping follows the reader's own result. */
        flow.dispatching=0;
        int read=success && owner(c);
        if(flow.enemy_dispatch) {
            int tracked=xcx_native_enemy_wire_dispatch(c,1,read,&flow.enemy_next);
            flow.enemy_dispatch=0;
            if(read && tracked)(void)xcx_native_enemy_wire_commit(0,&flow.enemy_next);
        }
        flow.enemy_untracked=0;
        if(!read) {
            static unsigned reports;
            if(reports<16){reports++;rt_log("native remote player: the original reader did not take the whole carrier (success %d); nothing of ours recorded for it",success);}
            goto done;
        }
        flow.rx=flow.next;
        if(flow.dispatch_notifications) {
            uint32_t counts[2];
            if(!rd(flow.controller+0x83f4,counts,8) || counts[0]!=256-flow.dispatch_notifications ||
               counts[1]!=flow.dispatch_notifications) {fault("native appearance command outcome");r=0;goto done;}
            uint32_t prior=0;
            if(!rd(MAIN(0x1df58d0)+REMOTE_ENTRY,&prior,4)){fault("native refresh party handle");r=0;goto done;}
            uint64_t prior_actor=resolve(prior);
            if(prior && (!prior_actor || field(prior_actor,0x1d0)!=flow.remote_control)) {
                fault("native refresh encountered another actor");r=0;goto done;
            }
            flow.prior_remote_handle=prior;
            flow.ready=0;flow.attempted=1;
            rt_log("native remote player: original post-reader queued %u native appearance creation command(s)",flow.dispatch_notifications);
        }
    } else if(flow.dispatching) {
        flow.dispatching=0;
        memset(&j,0,sizeof j);
        int decoded=xcx_native_enemy_wire_enabled()?
            decode_joint(bytes,size,&j):
            xcx_native_player_packet_decode(bytes,size,p);
        int accepted=success && owner(c) && decoded &&
            ((!p->record_count && !p->fragment_count) || (flow.remote_object && flow.remote_id==flow.next.native_id)) &&
            (!!j.enemy_record_count==(flow.enemy_dispatch||flow.enemy_untracked)) &&
            (!flow.enemy_dispatch || j.enemy_id==flow.dispatch_enemy_id);
        if(flow.enemy_dispatch) {
            if(!xcx_native_enemy_wire_dispatch(c,1,accepted,&flow.enemy_next))accepted=0;
            flow.enemy_dispatch=0;
        }
        if(p->record_count)record_report(0,"AFTER",&j,success);
        const char *outcome=!accepted?(!success?"native receiver reported failure":"dispatch identity/owner/decode"):
            ((p->record_count || p->fragment_count) && !xcx_native_player_pending_record(&flow.received,flow.dispatch_child,flow.dispatch_control,
                flow.next.native_id,XCX_NATIVE_PLAYER_ACK_SENT,p))?"player history record":
            (!flow.enemy_untracked && !enemy_history(0,flow.dispatch_child,flow.dispatch_control,&j))?"enemy history record":
            (j.enemy_record_count && !flow.enemy_untracked && !xcx_native_enemy_wire_commit(0,&flow.enemy_next))?"enemy wire commit":NULL;
        flow.enemy_untracked=0;
        if(outcome) {
            rt_log("native remote player: property dispatch outcome refused: %s (success %d records %u enemy records %u enemy %llx history %llx retired %llx)",
                outcome,success,p->record_count,j.enemy_record_count,(unsigned long long)j.enemy_id,
                (unsigned long long)flow.enemy_received_s[xcx_native_enemy_slot()].native_id,(unsigned long long)xcx_native_enemy_receive_retired_id());
            /* Passthrough: the original receiver already ran; keep the
               session and skip only our bookkeeping for this carrier. */
            if(pass(outcome))goto done;
            fault("native property dispatch outcome");r=0;goto done;
        }
        flow.rx=flow.next;
        if(flow.dispatch_notifications) {
            uint32_t counts[2];
            if(!rd(flow.controller+0x83f4,counts,8) || counts[0]!=256-flow.dispatch_notifications ||
               counts[1]!=flow.dispatch_notifications) {fault("native appearance command outcome");r=0;goto done;}
            uint32_t prior=0;
            if(!rd(MAIN(0x1df58d0)+REMOTE_ENTRY,&prior,4)){fault("native refresh party handle");r=0;goto done;}
            uint64_t prior_actor=resolve(prior);
            if(prior && (!prior_actor || field(prior_actor,0x1d0)!=flow.remote_control)) {
                fault("native refresh encountered another actor");r=0;goto done;
            }
            flow.prior_remote_handle=prior;
            flow.ready=0;flow.attempted=1;
            rt_log("native remote player: original post-reader queued %u native appearance creation command(s)",flow.dispatch_notifications);
        }
    }
done:atomic_flag_clear_explicit(&lock,memory_order_release);return r;
}
int xcx_native_player_flow_post_read(Cpu *c) {
    if(!flow.enabled || !flow.dispatching)return 0;
    /* V307: a further player object of the other game is one of its AI
       companions (coop_native_companions.h); it is not this flow's player. */
    if(xcx_native_companions_post_read(c,c->x[0],flow.remote_id,flow.role==1?2u:1u,remote_slot))return 0;
    /* A failed invariant here cannot safely continue an appearance callback
       against wire slot0. Stop this disposable process instead of skipping a
       required native callback or allowing it to overwrite the master. */
    if(atomic_flag_test_and_set_explicit(&lock,memory_order_acquire))rt_fatal("native remote player: reentrant reader");
    uint64_t object=c->x[0],control=field(object,0x10);uint8_t role=1;int8_t slot=-1;int64_t strong=-1;
    /* V256: when our parser did not name the player object of this carrier
       (it did not read the carrier, or the first publication was not one it
       takes a baseline from), the object itself does: the other peer's id
       namespace, and the player this session already holds if there is one.
       Every other identity term below is unchanged. */
    if(!flow.dispatch_id && xcx_native_passthrough()) {
        uint64_t named=field(object,0x20);
        if((named>>48)==(flow.role==1?2u:1u) && (!flow.remote_id || flow.remote_id==named))flow.dispatch_id=named;
    }
    int owned=owner(c),settled=world();
    int values=rd(control+8,&strong,8) && rd(object+0x30,&role,1) && rd(object+0x1d8,&slot,1);
    /* Native45b610's received-object allocator uses this control specialization;
       local4437e0 uses a different control vtable for the same type3 object. */
    /* Passthrough: when only our world-settled sample fails (liveness or area
       label during loading) and every identity term below matches, the
       post-read continues; any identity mismatch stays fatal. */
    static unsigned unsettled_notes;
    if(!settled && xcx_native_passthrough() && owned && c->x[30]==MAIN(0x3b00d8) && !flow.closing && !flow.fault &&
       flow.slot.phase==XCX_NATIVE_SLOT_RESERVED && object==control+0x20 &&
       field(object,0)==MAIN(0x1c55b88) && field(object,8)==object &&
       field(control,0)==MAIN(0x1c56a38) && values && strong>=0 &&
       field(object,0x18)==flow.manager+0x28 && field(object,0x20)==flow.dispatch_id &&
       field(object,0x28)==(flow.role==1?2u:1u) && !role &&
       (slot==0 || (slot==(int)remote_slot && flow.remote_object==object)) &&
       (!flow.remote_object || (flow.remote_object==object && flow.remote_control==control)) &&
       xcx_native_passthrough_note(&unsettled_notes,"player reader","world not settled"))settled=1;
    /* V428 (run native-auto-v427-20261126-132710, guest log line 1422; the same
       stop in native-auto-v368-20261125-172910 and -v252-20261122-235914): the
       other player's first record came in a carrier our parser did not read,
       which is passed on unchanged (V256), while this game's party slot was
       still being cleared for it (slot phase 1, not yet reserved). Every
       identity term matched; only our own slot was not ready, and the process
       was stopped. The original post-read 0x43ebbc keeps nothing of its own
       between reads: it posts the appearance event whenever the object's
       revision (+0x569) differs from the posted one (+0x1a5d), and sets the
       posted one then. So this read's post-read is left out and the next
       read's posts the same event, by which time the slot is reserved or this
       is asked again. Any identity mismatch stays fatal below. */
    if(owned && settled && c->x[30]==MAIN(0x3b00d8) && !flow.closing && !flow.fault &&
       flow.slot.phase!=XCX_NATIVE_SLOT_RESERVED && !flow.remote_object && object==control+0x20 &&
       field(object,0)==MAIN(0x1c55b88) && field(object,8)==object &&
       field(control,0)==MAIN(0x1c56a38) && values && strong>=0 &&
       field(object,0x18)==flow.manager+0x28 && field(object,0x20)==flow.dispatch_id &&
       field(object,0x28)==(flow.role==1?2u:1u) && !role && slot==0) {
        static unsigned early;uint8_t revision=0,posted=0;(void)rd(object+0x569,&revision,1);(void)rd(object+0x1a5d,&posted,1);
        if(early<12){early++;rt_log("native remote player: the other player's object %llx (id %llx) was read while this game's slot is not reserved yet (slot phase %u); the original post-read 0x43ebbc is left out for this read, revision %u posted %u, so the next read posts the appearance event",
            (unsigned long long)object,(unsigned long long)field(object,0x20),flow.slot.phase,revision,posted);}
        atomic_flag_clear_explicit(&lock,memory_order_release);return 1;
    }
    if(!owned || !settled || c->x[30]!=MAIN(0x3b00d8) || flow.closing || flow.fault ||
       flow.slot.phase!=XCX_NATIVE_SLOT_RESERVED || object!=control+0x20 ||
       field(object,0)!=MAIN(0x1c55b88) || field(object,8)!=object ||
       field(control,0)!=MAIN(0x1c56a38) || !values || strong<0 ||
       field(object,0x18)!=flow.manager+0x28 || field(object,0x20)!=flow.dispatch_id ||
       field(object,0x28)!=(flow.role==1?2u:1u) || role ||
       (slot!=0 && !(slot==(int)remote_slot && flow.remote_object==object)) ||
       (flow.remote_object && (flow.remote_object!=object || flow.remote_control!=control))) {
        rt_log("native remote player: reader refusal owner %d world %d values %d phase %u object %llx control %llx vt %llx id %llx expected %llx peer %llu manager %llx expected %llx role %u slot %d strong %lld lr %llx",
            owned,settled,values,flow.slot.phase,(unsigned long long)object,(unsigned long long)control,
            (unsigned long long)field(control,0),(unsigned long long)field(object,0x20),(unsigned long long)flow.dispatch_id,
            (unsigned long long)field(object,0x28),(unsigned long long)field(object,0x18),(unsigned long long)(flow.manager+0x28),
            role,(int)slot,(long long)strong,(unsigned long long)c->x[30]);
        rt_fatal("native remote player: unexpected owned reader tuple; native post-read not invoked");
    }
    if(!flow.remote_object) {
        if(call(c,MAIN(0x1732d30),1,control,0,0,0,0,0)!=control)rt_fatal("native remote player: reader strong pin failed");
        flow.remote_object=object;flow.remote_control=control;flow.remote_id=flow.dispatch_id;
    }
    (void)call(c,MAIN(0x43e4c0),2,object,remote_slot,0,0,0,0);
    if(!rd(object+0x1d8,&slot,1) || slot!=(int)remote_slot || field(object,0x10)!=control || !owner(c))
        rt_fatal("native remote player: native slot normalization failed");
    uint8_t revision,cached;
    if(!rd(object+0x569,&revision,1) || !rd(object+0x1a5d,&cached,1))
        rt_fatal("native remote player: appearance notification read failed");
    if(revision!=cached)flow.dispatch_notifications++;
    atomic_flag_clear_explicit(&lock,memory_order_release);return 0;
}
static void name_at(uint64_t p,char out[65]) {
    memset(out,0,65);if(!p)return;
    unsigned char bytes[64];if(!rd(p,bytes,sizeof bytes))return;
    for(unsigned i=0;i<64 && bytes[i];i++)out[i]=bytes[i]>=32 && bytes[i]<127?(char)bytes[i]:'?';
}
int xcx_native_player_flow_resource_probe(Cpu *c) {
    if(!flow.enabled || !flow.initialized || !flow.attempted || flow.closing || !owner(c))return 0;
    uint64_t resource=c->x[1],skeleton=0;
    /* The original constructor skips skeleton creation for a null resource.
       Otherwise41164 returns +c0 and3db1c unconditionally activates the result. */
    if(!resource || !rd(resource+0xc0,&skeleton,8))return 0;
    {   /* V402, read-only: every skeleton resource handed to the constructor, with its name, heap id,
           reference count and whether it has a skeleton, so the order of a changed member's files can
           be read from the log. */
        static unsigned every;char n[65];name_at(resource+0x20,n);
        if(every<600){every++;rt_log("native player resource: tick %llu constructor for [%s] heap %u references %u skeleton %llx",
            (unsigned long long)frame_step_ticks(),n,word(resource,0xac),word(resource,8),(unsigned long long)skeleton);}
    }
    if(skeleton && flow.resource_logs>=8)return 0;
    flow.resource_logs++;
    uint32_t h=word(MAIN(0x1df58d0),REMOTE_ENTRY);uint64_t actor=resolve(h),model=field(actor,0x1f0);
    uint64_t loader=field(model,0x1ab8),body=field(resource,0xb0),data=field(body,0);
    char model_name[65],skeleton_name[65],resource_name[65];
    name_at(model?model+0xf04:0,model_name);name_at(loader?loader+0x1a4:0,skeleton_name);name_at(resource+0x20,resource_name);
    rt_log("native player resource: resource %llx skeleton %llx body %llx data %llx magic %x type %u; party1 %x actor %llx actor-type %u parent %x model %llx flags %x loader %llx record %u length %u parsed %llx names [%s] [%s] lr %llx",
        (unsigned long long)resource,(unsigned long long)skeleton,(unsigned long long)body,(unsigned long long)data,
        word(data,0),word(data,4),h,(unsigned long long)actor,(unsigned)(word(actor,0xb4)&255),word(actor,0x134),
        (unsigned long long)model,word(model,0x18),(unsigned long long)loader,word(loader,0x1a0),word(loader,0x224),
        (unsigned long long)field(loader,0x228),model_name,skeleton_name,(unsigned long long)c->x[30]);
    rt_log("native player resource: requested [%s] length %u resource-vt %llx",resource_name,word(resource,0xa0),(unsigned long long)field(resource,0));
    if(!skeleton) {
        /* V314 read-only, before the stop (user's V313 session and run
           native-auto-v313-20261124-233830: the same weapon rig had a skeleton
           in V312 and none in V313): every entry of the original resource
           cache (list at [*(0x1d55590)]+0xa8, next at +0x18, name at +0x20)
           with this name, and its body, data and skeleton. */
        uint64_t cache=field(field(MAIN(0x1d55590),0),0),entry=cache?field(cache,0xa8):0;unsigned walked=0,same=0;
        for(;entry && walked<20000;entry=field(entry,0x18),walked++) {
            char name[65];name_at(entry+0x20,name);
            if(strcmp(name,resource_name))continue;
            uint64_t b=field(entry,0xb0),d=field(b,0);same++;
            rt_log("native player resource: cache entry %u of that name: %llx%s skeleton %llx body %llx data %llx first words %08x %08x %08x length %u hash %x count %u heap id %u",
                same,(unsigned long long)entry,entry==resource?" (the one being activated)":"",(unsigned long long)field(entry,0xc0),
                (unsigned long long)b,(unsigned long long)d,word(d,0),word(d,4),word(d,8),word(entry,0xa0),word(entry,0xa8),word(entry,8),word(entry,0xac));
        }
        {   /* V315: the shared character heap set (16 ids at 0x26e0098) and, for every
               party slot, the heap ids of its character's and Skell's model sets, to
               tell whose heap the request and each cached copy belong to. */
            uint32_t ids[16]={0};(void)rd(MAIN(0x26e0098),ids,sizeof ids);
            rt_log("native player resource: shared heap ids %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u",ids[0],ids[1],ids[2],ids[3],ids[4],ids[5],ids[6],ids[7],ids[8],ids[9],ids[10],ids[11],ids[12],ids[13],ids[14],ids[15]);
            for(unsigned slot=0;slot<4;slot++)for(unsigned k=0;k<2;k++) {
                uint32_t hh=word(MAIN(0x1df58d0),0xc+0x14*slot+4*k);uint64_t a2=resolve(hh),m=a2?field(a2,0x1f0):0;
                if(!m)continue;
                char text[400];size_t used=0;text[0]=0;
                for(unsigned i=0;i<20 && used<sizeof text-40;i++){uint32_t eh=word(m,0x21c+0x88*i),n=word(m,0x21c+0x88*i+0x84);if(n)used+=(size_t)snprintf(text+used,sizeof text-used," %u:%u",i,eh);}
                rt_log("native player resource: party slot %u %s %08x flags %08x model %llx set heaps (index:heap id)%s; weapon children %08x %08x",
                    slot,k?"Skell":"character",hh,word(a2,0xd0),(unsigned long long)m,text,word(a2,0x180),word(a2,0x184));
            }
        }
        rt_log("native player resource: cache walked %u entries, %u of that name; staging buffer %llx length %u first words %08x %08x",
            walked,same,(unsigned long long)field(MAIN(0x1d55598),0),word(field(MAIN(0x1d55598),0),0x800),word(field(MAIN(0x1d55598),0),0),word(field(MAIN(0x1d55598),0),4));
        rt_fatal("native remote player: missing parsed skeleton before native activation; diagnostic stop");
    }
    return 0;
}
static int relaxed_flow(void){const char *v=cfg_get("XCX_NATIVE_ADMISSION");return v && (!strcmp(v,"relaxed")||!strcmp(v,"passthrough"));}
/* V288: the slot is chosen from the original party table when the first
   reservation is tried and kept for the session (a world rebind reserves
   the same slot again). native_remote_slot = free takes a slot that holds
   nobody before a companion's; without it the choice is index 1. */
static int remote_slot_free(void) {
    static int known=-1;
    if(known<0){const char *v=cfg_get("XCX_NATIVE_REMOTE_SLOT");known=v && !strcmp(v,"free")?1:v && !strcmp(v,"last")?2:0;   /* V375: last = the highest free slot */
        if(known)rt_log("native remote player: the other player takes a party slot that holds nobody before a companion's, %s (native_remote_slot = %s)",known==2?"the highest one":"the lowest one",known==2?"last":"free");}
    return known;
}
static unsigned remote_slot_choose(void) {
    uint32_t handle[XCX_PARTY_SLOTS]={0},skell[XCX_PARTY_SLOTS]={0};uint8_t mode[XCX_PARTY_SLOTS]={0},state[XCX_PARTY_SLOTS]={0};
    uint64_t characters=field(MAIN(0x1f90530),0);
    if(!characters)return 0;
    for(unsigned i=0;i<XCX_PARTY_SLOTS;i++)
        if(!rd(MAIN(0x1df58d0)+0xc+0x14*i,&handle[i],4) || !rd(MAIN(0x1df58d0)+0x10+0x14*i,&skell[i],4) ||
           !rd(characters+0x28+0xb0*i+0x12,&mode[i],1) || !rd(characters+0x510+0x748*i+0x78,&state[i],1))return 0;
    unsigned chosen=remote_slot_free()==2?xcx_native_party_slot_choose_last(handle,mode,state,skell,0):
        xcx_native_party_slot_choose(handle,mode,state,skell,0,remote_slot_free());
    static unsigned logged;
    if(chosen && (chosen!=remote_slot || !logged)) {
        logged=1;
        rt_log("native remote player: party slot index %u chosen for the other player (%s); party handles %08x %08x %08x %08x modes %u %u %u %u states %u %u %u %u",
            chosen,xcx_native_party_slot_empty(handle[chosen],mode[chosen],state[chosen],skell[chosen])?"it holds nobody":"its companion is retired for the session",
            handle[0],handle[1],handle[2],handle[3],mode[0],mode[1],mode[2],mode[3],state[0],state[1],state[2],state[3]);
    }
    if(chosen)remote_slot=chosen;
    return chosen;
}
int xcx_native_player_flow_exchange_slot(XcxNativeSessionTransport *transport,unsigned role) {
    if (role==1 && !host_join_slot) {
        uint8_t selector=0;
        if (!rd(MAIN(0x1df58d0)+0x16,&selector,1)) return 0;
        host_join_slot=remote_slot_choose();
        xcx_native_session_transport_set_riding(transport,!selector);
    }
    unsigned received=xcx_native_session_transport_join_slot(transport,host_join_slot);
    if (role==2 && received && !host_join_slot) {
        remote_slot=host_join_slot=received;
        rt_log("native join: using host party slot index %u before native session start",received);
    }
    return host_join_slot!=0;
}
static const char *rebind_reason;static uint64_t rebind_reported;
static XcxNativePlayerSlotState first_slot;static unsigned first_slot_saved,restore_first_backup;
/* Relaxed admission: after a local world reset the players layer re-attaches
   its object to the new master and passes the new master handle here. Start a
   fresh slot1 reservation (the reset restored the offline companion) and let
   the original creation command build the remote actor for the retained
   remote object again. Session, objects and property baselines are kept. */
static void flow_rebind(Cpu *c,uint32_t master_handle){
    flow_rebinds++;
    /* V91 manual: the per-session limit of 4 hold reports per direction was
       used up by the reset itself, so holds after it were invisible. */
    memset(flow.refusal_reports,0,sizeof flow.refusal_reports);
    memset(flow.reported_refusal,0,sizeof flow.reported_refusal);
    memset(record_reports,0,sizeof record_reports);
    memset(rebind_window_reports,0,sizeof rebind_window_reports);
    rt_log("native remote player: world rebind %u: master %08x -> %08x; remote object %llx kept, slot reservation restarted",
        flow_rebinds,flow.master_handle,master_handle,(unsigned long long)flow.remote_object);
    /* Keep the first reservation's backups of the true offline companion:
       session release must restore it, not the rebuilt network record. */
    if(!first_slot_saved && flow.slot.scratch){memcpy(&first_slot,&flow.slot,sizeof first_slot);first_slot_saved=1;}
    memset(&flow.slot,0,sizeof flow.slot);
    flow.master_handle=master_handle;(void)xcx_coop_observe_area(MOD_MAIN_BASE,rd,&flow.area);
    flow.attempted=flow.ready=0;flow.remote_handle=0;flow.remote_actor=0;flow.prior_remote_handle=0;
    flow.reported_pending=0;flow.last_slot_phase=UINT32_MAX;
    rebind_pending=1;rebind_attempts=0;rebind_since=plat_now_ms();rebind_last=0;rebind_reason=NULL;rebind_reported=0;
    (void)c;
}
/* The game builds the local player's character again without a world reset
   when its gear changes in the menus: closing the menu gives party slot 0 a
   new actor and a new handle (host log 20261221-213056: master 00080002 ->
   00308002 right after the game's own block refresh, 0x45e710 asked from
   0x4def80 and 0x462cb0), and every other actor of the world stays, the other
   player's character included. flow_rebind takes any new master for a world
   reset and reserves the other player's slot again; its guard then finds the
   other player's living character there instead of the offline companion a
   reset restores ("slot1 guard: offline actor"), is refused for the rest of
   the session, and every outbound carrier with a property record is held as
   "world rebind pending": the changed character block never left the game.
   When the other player's character is still the one this flow created, in
   its party slot and held by the received object, and the area is the same,
   only the master is new: it is taken over here and in the slot reservation
   (whose release guard compares the master), and nothing is reserved again. */
static int master_replaced(uint32_t master_handle){
    uint64_t master=resolve(master_handle);XcxCoopAreaSnapshot a={0};
    if(rebind_pending || !flow.ready || flow.slot.phase!=XCX_NATIVE_SLOT_RESERVED || !master || !flow.remote_handle ||
       !flow.remote_actor || word(MAIN(0x1df58d0),0xc)!=master_handle ||
       word(MAIN(0x1df58d0),REMOTE_ENTRY)!=flow.remote_handle || resolve(flow.remote_handle)!=flow.remote_actor ||
       field(flow.remote_actor,0x1c8)!=flow.remote_object || field(flow.remote_actor,0x1d0)!=flow.remote_control ||
       !xcx_coop_observe_area(MOD_MAIN_BASE,rd,&a) || memcmp(&a,&flow.area,sizeof a))return 0;
    static unsigned notes;
    if(notes<16){notes++;
        rt_log("native remote player: this game's character was built again without a world reset (master %08x -> %08x); the other player's character %08x is still in party slot index %u, its slot reservation is kept",
            flow.master_handle,master_handle,flow.remote_handle,remote_slot);}
    flow.master_handle=master_handle;flow.slot.master_handle=master_handle;flow.slot.master=master;
    if(first_slot_saved){first_slot.master_handle=master_handle;first_slot.master=master;}
    return 1;
}
/* V136: the reset restores the offline companion gradually; its records were
   not yet ordinary at the first tick. Retry the unchanged original
   reservation guard every 250 ms for up to 20 s; the guard decides. */
static int rebind_reserve(Cpu *c){
    uint64_t now=plat_now_ms();
    if(now-rebind_last<250)return 0;
    rebind_last=now;rebind_attempts++;
    memset(&flow.slot,0,sizeof flow.slot);flow.slot.accept_network_record=1;flow.slot.index=remote_slot;
    int r=xcx_native_player_slot_begin(1,&flow.slot,c,flow.master_handle,rd,resolve);
    if(r>=0){
        restore_first_backup=first_slot_saved;
        rt_log("native remote player: world rebind reservation started after %u attempt(s), %llu ms",
            rebind_attempts,(unsigned long long)(now-rebind_since));
        rebind_pending=0;return 1;
    }
    if(flow.slot.reason!=rebind_reason){rebind_reason=flow.slot.reason;
        rt_log("native remote player: world rebind reservation waiting: %s",rebind_reason?rebind_reason:"unknown");}
    /* V220 (V219 manual: fast travel while riding; the read-only guard
       refused for 20 s, then this limit ended the remote player for the
       session, although getting out of the Skell would have removed the
       cause). A refusal (phase REFUSED) is decided before begin makes any
       native call, so it is retried for as long as it lasts, as the first
       reservation is since V208. The 20 s limit remains for every other
       result. */
    if(now-rebind_since>20000) {
        if(r!=-1 || flow.slot.phase!=XCX_NATIVE_SLOT_REFUSED)fault(flow.slot.reason);
        else if(now-rebind_reported>=10000){rebind_reported=now;
            rt_log("native remote player: world rebind reservation still waiting after %llu s (%u attempts): %s; read-only guard, retried every 250 ms",
                (unsigned long long)((now-rebind_since)/1000),rebind_attempts,rebind_reason?rebind_reason:"unknown");}
    }
    return 0;
}
/* V208 (native-authority audit): the first reservation used to quarantine
   the remote player for the whole session on any guard refusal (V204/V206
   manual on the Skell save: one refusal at connect, players never saw each
   other). A refusal (phase REFUSED) is decided before begin makes any native
   call, so it is retried every 500 ms like the world-rebind reservation;
   only an uncertain result (a native call was made) still quarantines. */
static int initial_pending;static unsigned initial_attempts;static uint64_t initial_last;static const char *initial_reason;
static int initial_reserve(Cpu *c,uint32_t master_handle){
    uint64_t now=plat_now_ms();
    if(initial_attempts && now-initial_last<500)return 0;
    initial_last=now;initial_attempts++;
    flow.master_handle=master_handle;(void)xcx_coop_observe_area(MOD_MAIN_BASE,rd,&flow.area);
    memset(&flow.slot,0,sizeof flow.slot);
    if (xcx_opening_connected()) {
        if (!host_join_slot) return 0;
        remote_slot=host_join_slot;
    } else remote_slot_choose();
    flow.slot.index=remote_slot;
    int r=xcx_native_player_slot_begin(1,&flow.slot,c,master_handle,rd,resolve);
    if(r>=0){
        if(initial_attempts>1)rt_log("native remote player: slot reservation started after %u attempt(s)",initial_attempts);
        if (flow.role==1) host_join_slot=remote_slot;
        initial_pending=0;return 1;
    }
    if(r!=-1 || flow.slot.phase!=XCX_NATIVE_SLOT_REFUSED){fault(flow.slot.reason);return 0;}
    if(flow.slot.reason!=initial_reason){initial_reason=flow.slot.reason;
        rt_log("native remote player: slot reservation waiting: %s; read-only guard, retried every 500 ms",initial_reason?initial_reason:"unknown");}
    return 0;
}
/* V285: native_player_creation = parser restores the condition of V284 and before. */
static int creation_from_parser(void) {
    static int known=-1;
    if(known<0){const char *v=cfg_get("XCX_NATIVE_PLAYER_CREATION");known=v && !strcmp(v,"parser");
        if(known)rt_log("native remote player: the teammate's creation waits for our parser's baseline (native_player_creation = parser)");}
    return known;
}
int xcx_native_player_flow_tick(Cpu *c,uint64_t controller,unsigned role,uint64_t local,uint64_t local_control,uint32_t master_handle,uint64_t positive_ms,int closing) {
    if(!flow.enabled)return 1;
    if(atomic_flag_test_and_set_explicit(&lock,memory_order_acquire))return 0;
    int quiet=0;
    if(closing)flow.closing=1;
    /* A quarantined teammate module does not hold the close (coop_native_players.c
       xcx_native_players_controller, "The close in a changed world"). */
    if(flow.fault){quiet=flow.closing;goto done;}
    uint64_t now=plat_now_ms();
    if(!positive_ms || now<positive_ms || now-positive_ms>250)goto done;
    flow.positive_ms=positive_ms;
    if(!flow.initialized) {
        if(flow.closing){quiet=1;goto done;}
        flow.owner=plat_thread_id();flow.tls=c->tpidr;flow.thread=(uint64_t)(uintptr_t)c->thread;
        flow.controller=controller;flow.session=field(controller,0x18);flow.manager=field(flow.session,0x78);
        flow.interface=field(controller,0x10f0);flow.local_object=local;flow.local_control=local_control;
        flow.local_id=field(local,0x20);flow.role=role;flow.master_handle=master_handle;
        if(!xcx_coop_observe_area(MOD_MAIN_BASE,rd,&flow.area) || !owner(c) || !world()) {fault("initial world ownership");goto done;}
        flow.scratch=mem_kernel_alloc(16,16);if(!flow.scratch){fault("lookup scratch");goto done;}
        flow.initialized=1;initial_pending=1;
    }
    if(initial_pending){
        if(flow.closing || !owner(c) || controller!=flow.controller || role!=flow.role ||
           local!=flow.local_object || local_control!=flow.local_control || !initial_reserve(c,master_handle))goto done;
    }
    if(relaxed_flow() && !flow.closing && owner(c) && controller==flow.controller && role==flow.role &&
       local==flow.local_object && local_control==flow.local_control) {
        if(master_handle!=flow.master_handle && !master_replaced(master_handle))flow_rebind(c,master_handle);
        if(rebind_pending && !rebind_reserve(c))goto done;
        else if(!world()) {
            /* V135: the party slot0 handle changes before the players layer
               re-attaches and passes the new master. Wait for it; adopt only a
               pure area change of the same current master. */
            XcxCoopAreaSnapshot a={0};
            if(word(MAIN(0x1df58d0),0xc)!=flow.master_handle || !xcx_coop_observe_area(MOD_MAIN_BASE,rd,&a))goto done;
            flow.area=a;rt_log("native remote player: area changed with the same master; adopted");
            if(!world())goto done;
        }
        if(flow.fault)goto done;
    }
    if(!owner(c) || !world() || controller!=flow.controller || role!=flow.role || local!=flow.local_object ||
       local_control!=flow.local_control || master_handle!=flow.master_handle){fault("world/session owner changed");goto done;}
    if(flow.slot.phase==XCX_NATIVE_SLOT_RETIRING_OFFLINE || flow.slot.closing) {
        int r=xcx_native_player_slot_poll(1,&flow.slot,c,rd,resolve);
        if(r<0){fault(flow.slot.reason);goto done;}
    }
    /* After a rebind reservation clears slot1, its saved slot1 record is used
       only to restore the companion at session release: use the first
       reservation's record of the true offline companion. */
    if(restore_first_backup && flow.slot.phase==XCX_NATIVE_SLOT_RESERVED) {
        memcpy(flow.slot.backing[remote_slot],first_slot.backing[remote_slot],sizeof flow.slot.backing[remote_slot]);
        memcpy(flow.slot.modes[remote_slot],first_slot.modes[remote_slot],sizeof flow.slot.modes[remote_slot]);
        flow.slot.empty=first_slot.empty;
        restore_first_backup=0;
        rt_log("native remote player: world rebind kept the original offline companion record for release");
    }
    if(flow.last_slot_phase!=flow.slot.phase) {
        flow.last_slot_phase=flow.slot.phase;
        rt_log("native remote player: slot phase %u: %s",flow.slot.phase,flow.slot.reason?flow.slot.reason:"pending");
    }
    if(flow.remote_object) {
        /* V284 stage 1, read-only: the state the other game's player object
           reports (coop_native_presence.h). The character is not removed yet. */
        static uint32_t seen_state=UINT32_MAX;uint16_t state=0;
        if(rd(flow.remote_object+0x64,&state,2) && state!=seen_state) {
            seen_state=state;
            rt_log("native remote player: the other game's player object reports state %u%s; read-only, the teammate's character is left as it is",
                (unsigned)state,state==2?" (its owner is not in the shared world)":"");
        }
    }
    if(flow.attempted && !flow.ready) {
        uint32_t h=word(MAIN(0x1df58d0),REMOTE_ENTRY);uint64_t a=resolve(h);uint16_t slot=0;
        if(a && h!=flow.prior_remote_handle) {
            uint64_t component=field(a,0x1d8);uint8_t type=0,enabled=0,gate=1;
            if(field(a,0x1c8)!=flow.remote_object || field(a,0x1d0)!=flow.remote_control ||
               !(word(a,0xd0)&(1u<<6)) || !rd(a+0xb4,&type,1) || type!=2 || word(a,0x130)!=h ||
               !rd(a+0x28e,&slot,2) || slot!=remote_slot || field(a,0)!=MAIN(0x1c33200) || !field(a,0x1f0) ||
               field(component,0)!=MAIN(0x1c33958) || word(component,8)!=h || field(component,0x10)!=a ||
               !rd(component+0x60,&enabled,1) || enabled>1 || !rd(component+0x20,&gate,1) || gate) {
                rt_log("native remote player: creation tuple actor %llx handle %x self %x type %u flags %x slot %u holder %llx/%llx expected %llx/%llx model %llx component %llx vt %llx owner %llx/%x enabled %u gate %u",
                    (unsigned long long)a,h,word(a,0x130),type,word(a,0xd0),slot,(unsigned long long)field(a,0x1c8),
                    (unsigned long long)field(a,0x1d0),(unsigned long long)flow.remote_object,(unsigned long long)flow.remote_control,
                    (unsigned long long)field(a,0x1f0),(unsigned long long)component,(unsigned long long)field(component,0),
                    (unsigned long long)field(component,0x10),word(component,8),enabled,gate);
                fault("created actor holder/role/slot");goto done;
            }
            if(!enabled || !(word(field(a,0x1f0),0x18)&(1u<<17))) {
                if(flow.reported_pending!=h) {
                    flow.reported_pending=h;
                    rt_log("native remote player: valid actor %x awaiting native model activation; enabled %u model flags %x",
                        h,enabled,word(field(a,0x1f0),0x18));
                }
                goto done;
            }
            flow.ready=1;flow.remote_handle=h;flow.remote_actor=a;
            rt_log("native remote player: NATIVE REMOTE ACTOR READY id %llx actor %llx handle %x component %llx",
                (unsigned long long)flow.remote_id,(unsigned long long)a,h,(unsigned long long)field(a,0x1d8));
        }
    }
    if(flow.closing) {
        if(flow.attempted && !flow.ready)goto done;
        if(!flow.slot.closing) {
            if(!capacity(1))goto done;
            int r=xcx_native_player_slot_release(1,&flow.slot,c,flow.ready?flow.remote_handle:0,
                flow.ready?flow.remote_object:0,flow.ready?flow.remote_control:0,rd,resolve);
            if(r<0){fault(flow.slot.reason);goto done;}
        }
        if(flow.slot.phase!=XCX_NATIVE_SLOT_RESTORED)goto done;
        if(!flow.unregistered) {
            if(!capacity(1))goto done;
            flow.unregistered=1;
            if(flow.remote_object) {
                (void)call(c,MAIN(0x43e380),1,flow.remote_object,0,0,0,0,0);
                (void)call(c,MAIN(0xbae8b0),1,flow.remote_object,0,0,0,0,0);
                (void)call(c,SDK(0x5b7970),1,flow.remote_control,0,0,0,0,0);
                flow.remote_object=flow.remote_control=0;
                rt_log("native remote player: native remote object retired after companion restoration");
            }
        }
        quiet=capacity(1);goto done;
    }
    if(flow.slot.phase!=XCX_NATIVE_SLOT_RESERVED)goto done;
    /* V285 (coop_native_player_creation.h): the creation follows the
       original's player object, not our parser's baseline. */
    uint16_t remote_state=0;
    if(flow.remote_object)(void)rd(flow.remote_object+0x64,&remote_state,2);
    if(xcx_native_player_creation_due(flow.remote_object!=0,remote_state,flow.rx.valid,creation_from_parser()) &&
       !flow.attempted && capacity(1)) {
        uint32_t world_pending,actor_pending;uint64_t actor_queue=field(MAIN(0x1fefcb0),0);
        if(!rd(field(controller,8)+0xc98,&world_pending,4) || world_pending ||
           !actor_queue || !rd(actor_queue+0x40,&actor_pending,4) || actor_pending)goto done;
        flow.scratch[0]=flow.scratch[1]=0;
        (void)call(c,MAIN(0x45a3e0),2,field(MAIN(0x1fefb88),0),flow.remote_id,0,0,0,(uint64_t)(uintptr_t)flow.scratch);
        uint64_t found=flow.scratch[0],control=flow.scratch[1];
        if(control)(void)call(c,SDK(0x5b79f0),1,control,0,0,0,0,0);
        if(!found && !control)goto done;
        if(found!=flow.remote_object || control!=flow.remote_control){fault("native typed player lookup");goto done;}
        if(word(MAIN(0x1df58d0),REMOTE_ENTRY)){fault("reserved party slot occupied before creation");goto done;}
        flow.attempted=1;
        (void)call(c,MAIN(0x445f80),5,flow.interface,0x4a,3,1,flow.remote_object,0);
        if(word(controller,0x83f8)!=1){fault("native creation command outcome");goto done;}
        rt_log("native remote player: original event4a creation queued once for mapped character slot index %u",remote_slot);
        if(!flow.rx.valid)
            rt_log("native remote player: the creation followed the original's player object (state %u); our parser has read no whole record of it",
                (unsigned)remote_state);
    }
    if (xcx_opening_connected() && flow.role==2 && flow.ready && !flow.closing && !flow.fault &&
        flow.remote_handle && resolve(flow.remote_handle)==flow.remote_actor &&
        field(flow.remote_actor,0x1c8)==flow.remote_object)
        xcx_native_fast_travel_join(c,flow.remote_actor);
    /* V307: the other game's companions take their slots after its player. */
    xcx_native_companions_tick(c,controller,flow.interface,flow.master_handle,flow.slot.phase==XCX_NATIVE_SLOT_RESERVED,
        remote_slot,capacity(1),flow_rebinds,
        flow.ready && !flow.closing && !flow.fault && flow.remote_handle && resolve(flow.remote_handle)==flow.remote_actor &&
        field(flow.remote_actor,0x1c8)==flow.remote_object,xcx_opening_connected() && flow.role==2);
    if(flow.ready) {
        /* Diagnostic: highest remote actor height since the last pose line. */
        static float peak;static int peak_valid;float y=0;
        if(rd(flow.remote_actor+0x54,&y,4) && (!peak_valid || y>peak)){peak=y;peak_valid=1;}
        if(plat_now_ms()-flow.last_log>=2000) {
            flow.last_log=plat_now_ms();float p[3]={0},a[3]={0};int32_t hp[2]={0,0};
            /* V397 (user's V396 session native-manual-v396-skell-f12-20261126-
               082548044-24632: the host changed two companions, fast
               travelled straight from the menu, and the guest was lost for
               good; host log line "quarantined: remote actor generation/
               holder changed; no retry" 0.3 s before its own world reset was
               detected; also run native-auto-v395-20261126-024223). This
               two-second readout used to end the flow when the other
               player's handle no longer resolved to the actor it created.
               That is the state between the original taking the party's
               actors down and the world reset being seen (party handles
               00308002,0,0,0 in the lifecycle line of that moment), and the
               reset's rebind builds the actor again, as after every fast
               travel. It was a check of ours on a moment the original
               passes through; nothing is refused here any more: the readout
               is left out for this update and the flow goes on. */
            if(resolve(flow.remote_handle)!=flow.remote_actor || field(flow.remote_actor,0x1d0)!=flow.remote_control) {
                static unsigned notes;
                if(notes<12){notes++;
                    rt_log("native remote player: the other player's handle %08x resolves to %llx (this flow created %llx), holder %llx (expected %llx); the original is rebuilding the party or the world, no fault; the readout is skipped (%u)",
                        flow.remote_handle,(unsigned long long)resolve(flow.remote_handle),(unsigned long long)flow.remote_actor,
                        (unsigned long long)field(flow.remote_actor,0x1d0),(unsigned long long)flow.remote_control,notes);}
                goto done;
            }
            uint64_t battle=field(flow.remote_actor,0x200);if(battle)(void)rd(battle+0x250,hp,8);
            if(rd(flow.remote_object+0xe8,p,12) && rd(flow.remote_actor+0x50,a,12))
                rt_log("native remote player: received pose %.3f,%.3f,%.3f actor %.3f,%.3f,%.3f peak-y %.3f hp %d/%d rebinds %u",
                    p[0],p[1],p[2],a[0],a[1],a[2],peak_valid?peak:a[1],hp[0],hp[1],flow_rebinds);
            peak_valid=0;
            /* Read-only: a checksum of the received character block (object
               +0x218, 0x348 bytes) and the party handle of the other player's
               character, logged when either changes: a new block (gear changed
               on the other game) and the character the original builds again
               for it. */
            static uint32_t seen_sum,seen_handle;static uint8_t seen_v[3];static unsigned lines;unsigned char block[0x348];uint8_t v[3]={0};
            if(lines<100 && rd(flow.remote_object+0x218,block,sizeof block)) {
                uint32_t sum=2166136261u;for(unsigned k=0;k<sizeof block;k++)sum=(sum^block[k])*16777619u;
                uint32_t handle=word(MAIN(0x1df58d0),REMOTE_ENTRY);
                (void)rd(flow.remote_object+0x560,&v[0],1);(void)rd(flow.remote_object+0x569,&v[1],1);(void)rd(flow.remote_object+0x1a5d,&v[2],1);
                if(sum!=seen_sum || handle!=seen_handle || memcmp(v,seen_v,3)){seen_sum=sum;seen_handle=handle;memcpy(seen_v,v,3);lines++;
                    rt_log("native remote player: the other game's object %llx: character block checksum %08x, version %u, revision %u, posted for %u; its character %08x",
                        (unsigned long long)field(flow.remote_object,0x20),sum,v[0],v[1],v[2],handle);}
            }
        }
    }
done:atomic_flag_clear_explicit(&lock,memory_order_release);return quiet;
}
int xcx_native_player_flow_packet(int outbound,uint64_t peer,const void *bytes,size_t size,int sent) {
    XCX_COST_BEGIN;int r=xcx_native_player_flow_packet_timed(outbound,peer,bytes,size,sent);XCX_COST_END(XCX_COST_FLOW_PACKET);return r;
}
int xcx_native_player_flow_receive_roster(uint64_t peer,const void *bytes,size_t size,
    void *out,size_t capacity,size_t *out_size){
    XCX_COST_BEGIN;int r=xcx_native_player_flow_receive_roster_timed(peer,bytes,size,out,capacity,out_size);XCX_COST_END(XCX_COST_FLOW_RECEIVE);return r;
}
int xcx_native_player_flow_dispatch(void *unused,Cpu *c,uint64_t peer,const void *bytes,size_t size,unsigned phase,int success) {
    XCX_COST_BEGIN;int r=xcx_native_player_flow_dispatch_timed(unused,c,peer,bytes,size,phase,success);XCX_COST_END(XCX_COST_FLOW_DISPATCH);return r;
}
