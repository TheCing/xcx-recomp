#include "coop_native_admission.h"
#include "coop_native_combat_runtime.h"
#include "coop_native_enemy_floor.h"
#include "coop_native_enemies.h"
#include "coop_native_enemy_receive.h"
#include "coop_native_players.h"
#include "coop_local_backend.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include "coop_native_enemy_spec.h"
#include <stdatomic.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
/* One packet contains at most8 reliable messages. Keep room and a nonlethal
   budget for every request independently validated before the native drain. */
enum { MAX_REQUESTS=8, QUEUE_BYTES=0x2458, BANK_BYTES=0x1220 };
static const char *refusal="native combat disabled";
enum { TRACE_LIMIT=64 };
static atomic_flag trace_busy=ATOMIC_FLAG_INIT;
static struct { unsigned phase;uint16_t sequence; } traced[TRACE_LIMIT];
static unsigned trace_count,job_trace_count,job_diagnostic_count,mode5_trace_count;
static const char *refusal_traces[2][4];
static unsigned refusal_trace_count[2];
static const char *queue_refusal="native combat queue not sampled";
static unsigned queue_bank,queue_active,queue_free;
static uint64_t queue_job_vtable;
/* Cached only after a coherent effect body read. These fields describe the
   current queue node, never a fresh diagnostic read or admission decision. */
static unsigned queue_effect_valid,queue_effect_mode,queue_effect_boolean,queue_effect_selector,queue_effect_handle;
static int queue_held(const char *why){queue_refusal=why;return 0;}
#define QUEUE_HELD(why) queue_held("native combat queue ownership or capacity: " why)
const char *xcx_native_combat_runtime_refusal(void){return refusal;}
static int held(const char *why){refusal=why;return 0;}
static int pointer(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static uint16_t u16(const unsigned char *p){uint16_t v;memcpy(&v,p,2);return v;}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
enum { MODE5_ROWS=359, MODE5_INDEX=303 };
typedef struct Mode5Owner {
    uint64_t actor,component,head,classes[3],chosen;
    unsigned char identity[24],sentinel[16],row[0x90];
    uint32_t code[3][2];
} Mode5Owner;
typedef struct Mode5Queue {
    XcxNativePlayerCombatBinding players;
    Mode5Owner owner[2];
    unsigned valid[2],bound;
} Mode5Queue;
static int same_player(const XcxNativePlayerCombatBinding *,const XcxNativePlayerCombatBinding *);
static int mode5_owner(uint64_t actor,uint32_t handle,Mode5Owner *out){
    memset(out,0,sizeof *out);out->actor=actor;
    if(!pointer(actor) || !handle || !rd(actor+0x220,&out->component,8) || !pointer(out->component) ||
       !rd(out->component,out->identity,sizeof out->identity) ||
       u64(out->identity)!=MAIN(0x1c30978) || u32(out->identity+8)!=handle ||
       u64(out->identity+16)!=actor || !rd(out->component+0x30,&out->head,8) ||
       out->head!=out->component+0x38 || !rd(out->head,out->sentinel,sizeof out->sentinel) ||
       !rd(MAIN(0x1c30978)+0x10,out->classes,sizeof out->classes))return 0;
    static const unsigned classes[3]={9,0x34,0x35};
    for(unsigned k=0;k<3;k++) {
        uint64_t entry=out->classes[k];
        if(entry<MOD_MAIN_BASE || entry>=MAIN(0x1700000) || !rd(entry,out->code[k],8) ||
           out->code[k][0]!=(0x52800000u|(classes[k]<<5)) || out->code[k][1]!=0xd65f03c0u)return 0;
    }
    return 1;
}
static int mode5_metadata(uint64_t actor,uint32_t handle,Mode5Owner *out){
    /* Original1bd440 selects an ordinal, then1bd150 visits every kind5 row
       with that ID. Validate the whole captured list, including uniqueness,
       so an unrelated second callback cannot acquire a zero damage budget. */
    Mode5Owner first,second;
    unsigned char rows[MODE5_ROWS][0x90],again[0x90];uint64_t addresses[MODE5_ROWS];
    if(!mode5_owner(actor,handle,&first))return QUEUE_HELD("mode5 owned effect class");
    uint64_t cursor=u64(first.sentinel),previous=first.head;unsigned matches=0;
    for(unsigned i=0;i<MODE5_ROWS;i++) {
        if(cursor==first.head || !pointer(cursor) || !rd(cursor,rows[i],sizeof rows[i]) ||
           u64(rows[i]+8)!=previous)return QUEUE_HELD("mode5 metadata list");
        addresses[i]=cursor;
        if(rows[i][0x14]==5 && u32(rows[i]+0x18)==760)matches++;
        previous=cursor;cursor=u64(rows[i]);
    }
    if(cursor!=first.head || previous!=u64(first.sentinel+8) || matches!=1)
        return QUEUE_HELD("mode5 metadata count or unique route");
    const unsigned char *row=rows[MODE5_INDEX];
    if(row[0x14]!=5 || u32(row+0x18)!=760 || row[0x44]!=21 ||
       u32(row+0x70)!=UINT32_C(0x3f800000) || row[0x80] || row[0x81] ||
       memcmp(row+0x20,"ws22_1_240",11) || !pointer(u64(row+0x88)))
        return QUEUE_HELD("mode5 metadata selector or cached resource");
    for(unsigned i=0;i<MODE5_ROWS;i++)
        if(!rd(addresses[i],again,sizeof again) || memcmp(rows[i],again,sizeof again))
            return QUEUE_HELD("mode5 metadata changed during sample");
    if(!mode5_owner(actor,handle,&second) || memcmp(&first,&second,sizeof first))
        return QUEUE_HELD("mode5 effect owner changed during sample");
    first.chosen=addresses[MODE5_INDEX];memcpy(first.row,row,sizeof first.row);*out=first;return 1;
}
static int mode5_job(const unsigned char *body,Mode5Queue *cache){
    if(body[0x40]!=1 || u32(body+0x38)!=0x2012f)
        return QUEUE_HELD("mode5 exact selector or boolean");
    if(!cache->bound) {
        Cpu *c=kern_cpu();
        if(!c || !xcx_native_player_flow_combat_binding(c,&cache->players))
            return QUEUE_HELD("mode5 current player binding");
        cache->bound=1;
    }
    const XcxNativePlayerCombatBinding *p=&cache->players;uint32_t handle=u32(body+0x30);
    unsigned index;
    if(handle==p->local_handle && handle!=p->remote_handle)index=0;
    else if(handle==p->remote_handle && handle!=p->local_handle)index=1;
    else return QUEUE_HELD("mode5 source outside owned player pair");
    if(!cache->valid[index]) {
        if(!mode5_metadata(index?p->remote_actor:p->local_actor,handle,&cache->owner[index]))return 0;
        cache->valid[index]=1;
    }
    return 1;
}
static int mode5_finish(const Mode5Queue *cache){
    if(!cache->bound)return 1;
    XcxNativePlayerCombatBinding after={0};Cpu *c=kern_cpu();
    if(!c || !xcx_native_player_flow_combat_binding(c,&after) || !same_player(&cache->players,&after))
        return QUEUE_HELD("mode5 player binding changed during queue sample");
    for(unsigned i=0;i<2;i++)if(cache->valid[i]) {
        Mode5Owner owner;const Mode5Owner *before=&cache->owner[i];
        /* Unselected rows also matter: a newly matching ID would execute a
           second callback. Revalidate the entire bounded route at the end,
           once per owner, even when several jobs share this cached owner. */
        if(!mode5_metadata(i?after.remote_actor:after.local_actor,i?after.remote_handle:after.local_handle,&owner))return 0;
        if(memcmp(before,&owner,sizeof owner))return QUEUE_HELD("mode5 effect owner changed during queue sample");
    }
    if(!xcx_native_player_flow_combat_binding(c,&after) || !same_player(&cache->players,&after))
        return QUEUE_HELD("mode5 player binding changed after metadata sample");
    return 1;
}
static int effect_job(uint64_t job,Mode5Queue *cache){
    /* Original714cc/72398 construct this0x50-byte effect request. Modes1..4
       and restricted7 reach35021c/273c48's effect command3 enqueue, with no
       immediate HP request. Their position/owner fields are not the damage
       job's target/amount. This only classifies an existing native queue item;
       it neither executes the job nor admits another network action. */
    unsigned char first[0x50],second[0x50];
    if(!rd(job,first,sizeof first) || !rd(job,second,sizeof second) ||
       memcmp(first,second,sizeof first) || u64(first)!=MAIN(0x1c25ff0))
        return QUEUE_HELD("effect job body read or coherence");
    unsigned mode=first[0x34];
    queue_effect_valid=1;queue_effect_mode=mode;
    queue_effect_boolean=first[0x40];queue_effect_selector=u32(first+0x38);
    queue_effect_handle=u32(first+0x30);
    if(!((mode>=1 && mode<=5) || mode==7) || first[0x40]>1)
        return QUEUE_HELD("effect job mode or boolean");
    /* Mode7's low byte selects the resource and bit9 selects its table.
       Bits8/10/11 invoke additional callbacks; keep those branches closed. */
    if(mode==7 && (u32(first+0x38)&~UINT32_C(0x2ff)))
        return QUEUE_HELD("effect job selector flags");
    static const unsigned offsets[]={0x10,0x14,0x18,0x20,0x24,0x28,0x3c};
    for(unsigned i=0;i<sizeof offsets/sizeof offsets[0];i++)
        if((u32(first+offsets[i])&UINT32_C(0x7f800000))==UINT32_C(0x7f800000))
            return QUEUE_HELD("effect job nonfinite transform");
    /* The exact owned mode5/2012f route reaches effect commands2/6/10/13
       and optional model commands11/12. Queue/pool exhaustion also has no
       immediate HP cost. This never calls that route, reads a resource
       pointee, or admits a new Art; it classifies an already queued job. */
    return mode==5?mode5_job(first,cache):1;
}
/* EXPERIMENT (native_admission = relaxed): other native job classes (V73:
   help-up heal/TP and effect jobs) do not block an unrelated damage message.
   The queue's index, cycle, backlink, free-slot and coherence checks remain;
   pending damage is still summed from the established damage class only. */
static int relaxed_queue(void){const char *v=cfg_get("XCX_NATIVE_ADMISSION");return v && (!strcmp(v,"relaxed")||!strcmp(v,"passthrough"));}
static int bank(const unsigned char *b,uint32_t target,uint64_t *pending,unsigned *free_slots,Mode5Queue *cache){
    uint32_t count=u32(b+0x1218),free_count=u32(b+0x1214);
    queue_active=count;queue_free=free_count;queue_job_vtable=0;
    queue_effect_valid=queue_effect_mode=queue_effect_boolean=queue_effect_selector=queue_effect_handle=0;
    if(count>256 || free_count>256 || count+free_count!=256 || u16(b+8))return QUEUE_HELD("bank count/free partition or sentinel");
    unsigned char seen[257]={0};unsigned cursor=u16(b+0xa),tail=u16(b+0xc),previous=0,walked=0;
    while(cursor){
        queue_effect_valid=queue_effect_mode=queue_effect_boolean=queue_effect_selector=queue_effect_handle=0;
        if(cursor>256 || seen[cursor] || ++walked>count)return QUEUE_HELD("active index or cycle");
        seen[cursor]=1;const unsigned char *node=b+16*cursor;
        if(u16(node+8)!=cursor || u16(node+0xc)!=previous)return QUEUE_HELD("active backlink");
        uint64_t job=u64(node),vtable,again_vtable;unsigned char header[0x40],again[0x40];
        if(!pointer(job) || !rd(job,&vtable,8) || !pointer(vtable) ||
           !rd(job,&again_vtable,8) || vtable!=again_vtable)return QUEUE_HELD("job pointer/vtable read or coherence");
        queue_job_vtable=vtable;
        if(vtable==MAIN(0x1c25ff0)){
            if(!effect_job(job,cache) && !relaxed_queue())return 0;
            goto next;
        }
        /* Only this remaining class has established target/amount/control
           layout. Other active jobs keep their original refusal. */
        if(vtable!=MAIN(0x1c26080)){
            if(relaxed_queue())goto next;
            return QUEUE_HELD("unknown active job class");
        }
        {
            if(!rd(job,header,sizeof header) || !rd(job,again,sizeof again) ||
               memcmp(header,again,sizeof header))return QUEUE_HELD("job body read or coherence");
            if(u32(header+0x10)!=target)goto next;
            uint32_t amount=u32(header+0x30),control=u32(header+0x34);
            if(!amount || amount>INT32_MAX)return QUEUE_HELD("queued target amount");
            if(!(control&0x18)){
                if(*pending>UINT64_MAX-amount)return QUEUE_HELD("pending amount overflow");
                *pending+=amount;
            }
        }
next:  previous=cursor;cursor=u16(node+0xa);
    }
    if(previous!=tail || walked!=count)return QUEUE_HELD("active count or tail");
    for(unsigned i=1;i<=free_count;i++){
        unsigned index=u16(b+0x1010+2*i);
        if(!index || index>256 || seen[index])return QUEUE_HELD("free index or duplicate");
        seen[index]=1;
    }
    for(unsigned i=1;i<=256;i++)if(!seen[i])return QUEUE_HELD("unaccounted queue slot");
    *free_slots=free_count;return 1;
}
static int queue(uint32_t target,uint64_t *pending){
    queue_refusal="native combat queue sampled";queue_bank=queue_active=queue_free=0;queue_job_vtable=0;
    queue_effect_valid=queue_effect_mode=queue_effect_boolean=queue_effect_selector=queue_effect_handle=0;
    uint64_t manager,after,world;uint8_t pause_ready,world_flags,mode_ready;uint16_t paused;uint32_t mode;
    unsigned char bytes[QUEUE_BYTES],again[QUEUE_BYTES];
    /* Relaxed (V110): the original receiver queues a peer's damage job while
       the local world is paused by the map or a menu (the queue drains when
       the world resumes). V109 manual: refusing it here held the guest's
       reliable message 42 during the host's map, and every later guest
       message waited behind it. Admitted only while the players layer has
       verified that pause (same master, map and scene); bank structure,
       ownership and producer capacity are still checked below. */
    if(!rd(MAIN(0x1dfb600),&pause_ready,1) || !(pause_ready&1) ||
       !rd(MAIN(0x1dfb5f2),&paused,2) || (paused && !xcx_native_players_paused_since(plat_now_ms())) ||
       !rd(MAIN(0x1df5960),&world,8) || !pointer(world) || !rd(world+0x10,&world_flags,1) ||
       ((world_flags&4) && (!rd(MAIN(0x1dc1620),&mode_ready,1) || !(mode_ready&1) ||
        !rd(MAIN(0x1dc1618),&mode,4) || (mode!=1 && mode!=2))))return QUEUE_HELD("pause/world execution gate");
    if(!rd(MAIN(0x1f8fb30),&manager,8) || !pointer(manager) || !rd(manager,bytes,sizeof bytes) ||
       u64(bytes)!=MAIN(0x1c25ee8))return QUEUE_HELD("manager ownership/read");
    uint64_t consumer=u64(bytes+8),producer=u64(bytes+16);
    if(!((consumer==manager+0x18 && producer==manager+0x1238) ||
         (producer==manager+0x18 && consumer==manager+0x1238)))return QUEUE_HELD("producer/consumer banks");
    unsigned free_consumer,free_producer;*pending=0;Mode5Queue effects={0};
    queue_bank=1;if(!bank(bytes+(size_t)(consumer-manager),target,pending,&free_consumer,&effects))return 0;
    queue_bank=2;if(!bank(bytes+(size_t)(producer-manager),target,pending,&free_producer,&effects))return 0;
    if(free_producer<MAX_REQUESTS)return QUEUE_HELD("producer free capacity");
    if(!mode5_finish(&effects))return 0;
    if(!rd(manager,again,sizeof again) || memcmp(bytes,again,sizeof bytes) ||
       !rd(MAIN(0x1f8fb30),&after,8) || manager!=after)return QUEUE_HELD("manager changed during sample");
    if(effects.bound && mode5_trace_count<4) {
        mode5_trace_count++;
        rt_log("native combat queue mode5 classified: ms %llu local-handle %08x remote-handle %08x owners %u pending %llu; read-only accounting, no effect execution or visual receipt",
            (unsigned long long)plat_now_ms(),effects.players.local_handle,effects.players.remote_handle,
            effects.valid[0]+2*effects.valid[1],(unsigned long long)*pending);
    }
    return 1;
}
static int owned_sample(Cpu *c,uint64_t local,
    XcxNativePlayerCombatBinding *players,XcxNativeEnemyCombatBinding *enemy){
    memset(players,0,sizeof *players);memset(enemy,0,sizeof *enemy);
    return xcx_native_player_flow_combat_binding(c,players) && players->role==local &&
       (players->role==1?xcx_native_enemies_combat_binding(c,enemy):xcx_native_enemy_receive_combat_binding(c,enemy)) &&
       enemy->ready && enemy->controller==players->controller && enemy->session==players->session &&
       pointer(enemy->object) && pointer(enemy->control) && pointer(enemy->actor) && pointer(enemy->battle) &&
       enemy->handle && enemy->hp>0 && enemy->max_hp==xcx_native_enemy_spec_max_hp() && enemy->hp<=enemy->max_hp;
}
int xcx_native_combat_queue_sample(uint32_t target,uint64_t *pending,const char **why){
    if(why)*why="native combat queue target/output unavailable";
    if(!pending)return 0;
    *pending=0;if(!target)return 0;
    uint64_t value=0;
    if(!queue(target,&value)){if(why)*why=queue_refusal;return 0;}
    *pending=value;if(why)*why=NULL;return 1;
}
static int sample(Cpu *c,const XcxNativeCombatContext *context,
    XcxNativePlayerCombatBinding *players,XcxNativeEnemyCombatBinding *enemy){
    if(!owned_sample(c,context->local_peer,players,enemy))return 0;
    XcxLocalBackendStatus backend={0};uint64_t child[2];
    return xcx_local_backend_status(&backend) && !backend.faulted && !backend.retired &&
        rd(backend.peer.object+0x40,child,sizeof child) && child[0]==context->child && child[1]==context->child_control;
}
static int same_player(const XcxNativePlayerCombatBinding *a,const XcxNativePlayerCombatBinding *b){
    return a->controller==b->controller && a->session==b->session && a->local_id==b->local_id &&
        a->remote_id==b->remote_id && a->local_actor==b->local_actor && a->remote_actor==b->remote_actor &&
        a->local_handle==b->local_handle && a->remote_handle==b->remote_handle && a->role==b->role;
}
static int same_enemy(const XcxNativeEnemyCombatBinding *a,const XcxNativeEnemyCombatBinding *b){
    return a->controller==b->controller && a->session==b->session && a->id==b->id &&
        a->object==b->object && a->control==b->control && a->actor==b->actor && a->battle==b->battle &&
        a->handle==b->handle && a->hp==b->hp && a->max_hp==b->max_hp && a->ready==b->ready;
}
static void trace_admitted(const XcxNativeCombatContext *context,const XcxNativeCombatFrame *frame,
    const XcxNativePlayerCombatBinding *p,const XcxNativeEnemyCombatBinding *e,uint64_t pending){
    if(context->retained_queue || (context->phase!=XCX_NATIVE_COMBAT_SEND && context->phase!=XCX_NATIVE_COMBAT_PRE_DISPATCH) ||
       atomic_flag_test_and_set_explicit(&trace_busy,memory_order_acquire))return;
    for(unsigned i=0;i<trace_count;i++)if(traced[i].phase==context->phase && traced[i].sequence==context->sequence)goto done;
    if(trace_count==TRACE_LIMIT)goto done;
    traced[trace_count].phase=context->phase;traced[trace_count++].sequence=context->sequence;
    rt_log("native combat admitted: ms %llu phase %s sequence %u source-id %llx target-id %llx amount %d control %08x hp-before %d pending %llu pending-observed %u controller %llx session %llx; admission only, no damage receipt",
        (unsigned long long)plat_now_ms(),context->phase==XCX_NATIVE_COMBAT_SEND?"SEND":"PRE_DISPATCH",context->sequence,
        (unsigned long long)frame->source_id,(unsigned long long)frame->target_id,frame->amount,frame->control,e->hp,
        (unsigned long long)pending,p->role==1,(unsigned long long)p->controller,(unsigned long long)p->session);
done:atomic_flag_clear_explicit(&trace_busy,memory_order_release);
}
static int authorize_checked(void *unused,const XcxNativeCombatContext *context,
    const XcxNativeCombatFrame *frame,const unsigned char *bytes,size_t size){
    (void)unused;(void)bytes;(void)size;
    const char *mode=cfg_get("XCX_NATIVE_COMBAT");
    if(!mode || strcmp(mode,"living"))return held("native combat disabled");
    Cpu *c=kern_cpu();XcxNativePlayerCombatBinding p,again;XcxNativeEnemyCombatBinding e,after;
    /* Relaxed admission, host receive only (V87 manual): the guest's attack
       on the enemy that this host's world reset retired arrives after the
       reset and was refused forever, wedging every later guest message. The
       original receiver (f_44139c, subtype 6) resolves the target ID and
       returns without a damage job when it resolves to no actor; the retired
       object was already unregistered (bae8b0) before that identity is
       recorded. Admit exactly that stale guest-to-retired-enemy frame. */
    if(relaxed_queue() && context->local_peer==1 && context->phase!=XCX_NATIVE_COMBAT_SEND && c &&
       frame->target_id && (frame->target_id==xcx_native_enemies_retired_id() ||
       xcx_native_enemies_natural_dead_id(frame->target_id)) &&
       xcx_native_player_flow_combat_binding(c,&p) && p.role==1 && frame->source_id==p.remote_id &&
       (frame->source_id>>48)==2) {
        static uint64_t last_stale;static unsigned stale_reports;
        if(stale_reports<16 && last_stale!=((uint64_t)context->phase<<32|context->sequence)) {
            stale_reports++;last_stale=(uint64_t)context->phase<<32|context->sequence;
            rt_log("native combat: stale guest frame admitted: phase %u sequence %u target %llx is the enemy this host's world reset retired; the original receiver drops an unresolved target",
                context->phase,context->sequence,(unsigned long long)frame->target_id);
        }
        refusal="native combat stale previous-world target";return 1;
    }
    /* V169 (V168 manual): the guest's own attack, already sent, still sits in
       its original reliable TX queue when the shared natural enemy it hit
       dies (often the killing blow). The roster snapshot re-admits every TX
       message; refusing this one held every carrier in both directions and
       the reliable expiry closed the session. The host's receiver admits the
       same frame as stale (above); admit the guest's queued copy likewise. */
    if(relaxed_queue() && context->local_peer==2 && context->phase==XCX_NATIVE_COMBAT_SEND && c &&
       frame->target_id && xcx_native_enemy_receive_natural_dead_id(frame->target_id) &&
       xcx_native_player_flow_combat_binding(c,&p) && p.role==2 && frame->source_id==p.local_id &&
       (frame->source_id>>48)==2) {
        static uint64_t last_queued;static unsigned queued_reports;
        if(queued_reports<16 && last_queued!=context->sequence) {
            queued_reports++;last_queued=context->sequence;
            rt_log("native combat: guest's queued frame sequence %u at dead natural enemy %llx admitted; the host's receiver drops an unresolved target",
                context->sequence,(unsigned long long)frame->target_id);
        }
        refusal="native combat stale previous-world target";return 1;
    }
    if(!c || !sample(c,context,&p,&e))return held("native combat owned binding");
    uint64_t source=p.role==1?p.remote_id:p.local_id;
    if(frame->target_id!=e.id || frame->source_id!=source || (source>>48)!=2 || (e.id>>48)!=1)
        return held("native combat source or target ID");
    /* Preserve observed native basic melee/rifle and rifle Arts controls,
       including the produced rifle bit2 form. Other full words stay closed. */
    if((frame->control!=0x01020081 && frame->control!=0x01020085 && frame->control!=0x01010081 &&
        frame->control!=0x01020101 && frame->control!=0x01020103) || frame->amount<=0)
        return held("native combat amount or controls");
    uint64_t pending=0;
    if(!context->retained_queue){
        if(p.role==1 && !queue(e.handle,&pending))return held(queue_refusal);
        /* Reserve the same floor enforced by wire publication and reception,
           including both queued banks and every request in this packet. */
        /* Milestone 2: a natural enemy may take its killing blow; the
           native damage path ends HP at 0 itself. */
        if(xcx_native_enemy_death_allowed()?e.hp<=0:
           (e.hp<xcx_native_enemy_hp_floor() || pending>(uint64_t)e.hp-xcx_native_enemy_hp_floor() ||
           (uint64_t)frame->amount>((uint64_t)e.hp-xcx_native_enemy_hp_floor()-pending)/MAX_REQUESTS))
            return held("native combat nonlethal queued budget");
    }
    if(!sample(c,context,&again,&after) || !same_player(&p,&again) || !same_enemy(&e,&after))
        return held("native combat binding changed");
    trace_admitted(context,frame,&p,&e,pending);
    refusal="native combat admitted";return 1;
}
static int authorize_guarded(void *unused,const XcxNativeCombatContext *context,
    const XcxNativeCombatFrame *frame,const unsigned char *bytes,size_t size){
    int accepted=authorize_checked(unused,context,frame,bytes,size);
    /* The packet admission wrapper already decoded this exact frame and
       validated its direction before invoking us. Repeated validation
       remains read-only; this diagnostic performs no additional native reads. */
    if(accepted || !strcmp(refusal,"native combat disabled") ||
       atomic_flag_test_and_set_explicit(&trace_busy,memory_order_acquire))return accepted;
    unsigned role=(unsigned)context->local_peer-1;
    if(role>1 || refusal_trace_count[role]==4)goto done;
    for(unsigned i=0;i<refusal_trace_count[role];i++)
        if(!strcmp(refusal_traces[role][i],refusal))goto done;
    refusal_traces[role][refusal_trace_count[role]++]=refusal;
    const char *phase=context->phase==XCX_NATIVE_COMBAT_SEND?"SEND":
        context->phase==XCX_NATIVE_COMBAT_RECEIVE?"RECEIVE":"PRE_DISPATCH";
    int queue_failure=refusal==queue_refusal;
    rt_log("native combat refused: ms %llu role %s phase %s sequence %u source-id %llx target-id %llx amount %d control %08x retained %u first-reason %s queue-bank %u active %u free %u job-vtable %llx effect-fields-valid %u effect-mode %u effect-boolean %u effect-selector %x effect-handle %08x; validation refusal, no native dispatch or damage receipt",
        (unsigned long long)plat_now_ms(),role?"guest":"host",phase,context->sequence,
        (unsigned long long)frame->source_id,(unsigned long long)frame->target_id,
        frame->amount,frame->control,context->retained_queue,refusal,queue_failure?queue_bank:0,
        queue_failure?queue_active:0,queue_failure?queue_free:0,(unsigned long long)(queue_failure?queue_job_vtable:0),
        queue_failure?queue_effect_valid:0,queue_failure?queue_effect_mode:0,
        queue_failure?queue_effect_boolean:0,queue_failure?queue_effect_selector:0,queue_failure?queue_effect_handle:0);
done:atomic_flag_clear_explicit(&trace_busy,memory_order_release);return accepted;
}
static void trace_job_diagnostic(Cpu *c,uint64_t manager,uint64_t job,uint64_t sp,uint64_t fp){
    unsigned char bytes[0x50],again[0x50];XcxNativeEnemyCombatBinding target,after,strict;
    XcxNativePlayerCombatBinding players;const char *target_gate="target diagnostic",*player_gate="player diagnostic";
    uint64_t caller=0,current=0,vt=0;const char *gate="strict binding and source accepted";
    if(job_diagnostic_count>=16 || !c || !pointer(job) || !rd(job,bytes,sizeof bytes) ||
       u64(bytes)!=MAIN(0x1c26080) || !xcx_native_enemies_combat_target(c,u32(bytes+0x10),&target,&target_gate))return;
    /* This scope requires the one retained native enemy and current generation.
       No unknown target, arbitrary job class, or unowned actor is logged. */
    int player_ok=xcx_native_player_flow_combat_inspect(c,&players,&player_gate);
    int frame_ok=pointer(sp) && !(sp&15) && fp==sp+0x60 && rd(sp+0x68,&caller,8);
    if(c->x[0]!=manager || c->x[1]!=job)gate="factory Cpu arguments";
    else if(!pointer(manager) || !rd(MAIN(0x1f8fb30),&current,8) || current!=manager ||
            !rd(manager,&vt,8) || vt!=MAIN(0x1c25ee8))gate="factory queue manager";
    else if(!frame_ok)gate="factory stack/frame";
    else if(!player_ok)gate=player_gate;
    else if(players.role!=1 || players.controller!=target.controller || players.session!=target.session)gate="player/target session";
    else if(!xcx_native_enemies_combat_binding(c,&strict))gate=target_gate;
    else if(!((u32(bytes+0x14)==players.local_handle && caller==MAIN(0x78db8)) ||
              (u32(bytes+0x14)==players.remote_handle && caller==MAIN(0x4415d8))))gate="source/caller outside controlled player pair";
    if(!rd(job,again,sizeof again) || memcmp(bytes,again,sizeof bytes) ||
       !xcx_native_enemies_combat_target(c,u32(bytes+0x10),&after,NULL) || !same_enemy(&target,&after))return;
    job_diagnostic_count++;
    rt_log("native combat job diagnostic: ms %llu trace %u target-id %llx target-handle %08x source-handle %08x caller %llx amount %d control %08x hp-before %d first-gate %s target-state %s; exact retained target only, observation is not authority or damage receipt",
        (unsigned long long)plat_now_ms(),job_diagnostic_count,(unsigned long long)target.id,u32(bytes+0x10),u32(bytes+0x14),
        (unsigned long long)caller,(int32_t)u32(bytes+0x30),u32(bytes+0x34),target.hp,gate,target_gate);
}
void rt_native_combat_observe_job(uint64_t manager,uint64_t job,uint64_t sp,uint64_t fp){
    const char *mode=cfg_get("XCX_NATIVE_COMBAT"),*session=cfg_get("XCX_NATIVE_SESSION"),*custom=cfg_get("XCX_COOP_MODE");
    if(!mode || strcmp(mode,"living") || !session || strcmp(session,"host") || !custom || strcmp(custom,"off"))return;
    if(atomic_flag_test_and_set_explicit(&trace_busy,memory_order_acquire))return;
    if(job_trace_count==TRACE_LIMIT)goto done;
    Cpu *c=kern_cpu();XcxNativePlayerCombatBinding p,again;XcxNativeEnemyCombatBinding e,after;
    trace_job_diagnostic(c,manager,job,sp,fp);
    uint64_t current,vt,caller,caller_after;unsigned char first[0x50],second[0x50];
    if(!c || c->x[0]!=manager || c->x[1]!=job || !pointer(manager) || !pointer(job) ||
       !pointer(sp) || (sp&15) || fp!=sp+0x60 || !rd(sp+0x68,&caller,8) ||
       !owned_sample(c,1,&p,&e) || !rd(MAIN(0x1f8fb30),&current,8) || current!=manager ||
       !rd(manager,&vt,8) || vt!=MAIN(0x1c25ee8) || !rd(job,first,sizeof first) ||
       u64(first)!=MAIN(0x1c26080) || u32(first+0x10)!=e.handle || !u32(first+0x30) ||
       u32(first+0x30)>INT32_MAX)goto done;
    uint32_t source=u32(first+0x14);uint64_t source_id;const char *kind;
    if(source==p.local_handle && caller==MAIN(0x78db8)){source_id=p.local_id;kind="host-local";}
    else if(source==p.remote_handle && caller==MAIN(0x4415d8)){source_id=p.remote_id;kind="host-remote";}
    else goto done;
    if((e.id>>48)!=1 || (source_id>>48)!=(source==p.local_handle?1u:2u))goto done;
    for(unsigned i=0;i<3;i++)if((u32(first+0x20+4*i)&0x7f800000u)==0x7f800000u)goto done;
    uint64_t pending=0;int pending_known=queue(e.handle,&pending);
    if(!rd(job,second,sizeof second) || memcmp(first,second,sizeof first) ||
       !rd(sp+0x68,&caller_after,8) || caller!=caller_after ||
       !rd(MAIN(0x1f8fb30),&current,8) || current!=manager ||
       !owned_sample(c,1,&again,&after) || !same_player(&p,&again) || !same_enemy(&e,&after))goto done;
    job_trace_count++;
    rt_log("native combat job: ms %llu trace %u source %s caller %llx manager %llx job %llx source-id %llx target-id %llx source-handle %08x target-handle %08x amount %d control %08x hp-before %d pending %llu pending-observed %u queue-reason %s queue-bank %u active %u free %u job-vtable %llx effect-fields-valid %u effect-mode %u effect-boolean %u effect-selector %x effect-handle %08x; before native enqueue, no damage receipt",
        (unsigned long long)plat_now_ms(),job_trace_count,kind,(unsigned long long)caller,
        (unsigned long long)manager,(unsigned long long)job,(unsigned long long)source_id,(unsigned long long)e.id,
        source,e.handle,(int32_t)u32(first+0x30),u32(first+0x34),e.hp,(unsigned long long)pending,pending_known,
        queue_refusal,queue_bank,queue_active,queue_free,(unsigned long long)queue_job_vtable,
        queue_effect_valid,queue_effect_mode,queue_effect_boolean,queue_effect_selector,queue_effect_handle);
done:atomic_flag_clear_explicit(&trace_busy,memory_order_release);
}
/* Passthrough (experimental): the guarded authority still runs and keeps its
   bookkeeping; a gameplay refusal is logged and the frame goes to the original
   multiplayer handlers. A disabled feature still refuses. The admission
   wrapper already checked framing, peer direction and ID namespaces. */
static int authorize(void *unused,const XcxNativeCombatContext *context,const XcxNativeCombatFrame *frame,
    const unsigned char *bytes,size_t size){
    int accepted=authorize_guarded(unused,context,frame,bytes,size);
    static unsigned notes;
    if(accepted!=1 && strcmp(refusal,"native combat disabled") && xcx_native_passthrough_note(&notes,"combat authority",refusal))accepted=1;
    return accepted;
}
void rt_native_combat_register(void){
    const char *mode=cfg_get("XCX_NATIVE_COMBAT"),*session=cfg_get("XCX_NATIVE_SESSION"),*custom=cfg_get("XCX_COOP_MODE");
    if(!mode || strcmp(mode,"living") || !session || (strcmp(session,"host") && strcmp(session,"guest")) ||
       !custom || strcmp(custom,"off"))return;
    if(xcx_native_combat_set_authority(authorize,NULL))
        rt_log("native combat: living host-authoritative request admission enabled; native reliable delivery owns replay suppression");
}
