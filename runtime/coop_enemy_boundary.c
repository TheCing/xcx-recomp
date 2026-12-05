#include "coop_enemy_boundary.h"
#include "coop_area_gate.h"
#include "coop_enemy_identity.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"

#include <math.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>

#define BOUNDARY_PARTY (MOD_MAIN_BASE + 0x1df58d0ull)
#define BOUNDARY_HANDLES (MOD_MAIN_BASE + 0x1dc1868ull)
#define BOUNDARY_READY (MOD_MAIN_BASE + 0x1df58c0ull)
#define BOUNDARY_MASTER_INIT (MOD_MAIN_BASE + 0x1df5950ull)
/* Exact main .text extent for the image checked by recomp/coop_hooks.py. */
#define BOUNDARY_TEXT_END (MOD_MAIN_BASE + 0x1735050ull)
enum { MASTER_AGE_MS=250, SCAN_INTERVAL_MS=1000, SCAN_LIMIT=32, ROW_INTERVAL_MS=1000,
       BINDING_ROW_LIMIT=8, TOTAL_ROW_LIMIT=48, NOTICE_LIMIT=16,
       STACK_FRAME_LIMIT=16, STACK_SPAN=65536 };

typedef struct BoundaryParty {
    unsigned char bytes[0x54];
    uint64_t actors[4];
    uint32_t master_handle, target_handle;
    uint64_t master, target, master_model;
} BoundaryParty;
typedef struct BoundaryDetails {
    uint64_t owner_cache, callback;
    uint64_t release_callback, movement, movement_vtable, movement_update, movement_advance;
    uint64_t child, child_vtable, child_release, child_update, child_dispatch, hp_counter;
    uint32_t actor_flags, threshold_pairs[6];
    uint16_t threshold;
    uint8_t latch, pending_cleanup, child_ready, master_init;
} BoundaryDetails;
enum BoundaryStackStop { STACK_ROOT, STACK_CAP, STACK_BOUNDS, STACK_UNREADABLE,
                         STACK_CHANGED, STACK_NON_MAIN, STACK_LINK };
typedef struct BoundaryStack {
    uint64_t returns[STACK_FRAME_LIMIT], stop_fp, stop_lr;
    unsigned count;
    enum BoundaryStackStop stop;
} BoundaryStack;
static atomic_flag boundary_busy=ATOMIC_FLAG_INIT;
static atomic_bool boundary_dropped=ATOMIC_VAR_INIT(0);
static struct {
    XcxCoopAreaGate gate;
    XcxCoopAreaSnapshot area;
    BoundaryParty party;
    XcxCoopEnemyIdentity identity;
    uint64_t last_ms, master_ms, scan_ms, row_ms;
    uint64_t observed_actor, observed_component, callbacks;
    uint32_t observed_handle, master_thread;
    unsigned scans, rows, binding_rows, notices;
    uint32_t scope_handle, scope_class;
    unsigned last_notice;
    int clock_seen, master_live, gate_dirty, identity_valid, scan_seen, row_seen;
    int scope_seen;
} boundary;

static int boundary_enabled(void) {
    const char *enabled=cfg_get("XCX_COOP_ENEMY_BOUNDARY");
    if (!enabled || strcmp(enabled,"1")) return 0;
    const char *mode=cfg_get("XCX_COOP_MODE");
    return mode && (!strcmp(mode,"probe") || !strcmp(mode,"host") || !strcmp(mode,"client"));
}
static int boundary_read(uint64_t a, void *out, size_t size) {
    return a>=0x10000 && a<RT_ADDRESS_LIMIT && size<=RT_ADDRESS_LIMIT-a && plat_mem_read(a,out,size);
}
static int boundary_field(uint64_t actor, uint64_t offset, void *out, size_t size) {
    return actor>=0x10000 && !(actor&7) && offset<=UINT64_MAX-actor && boundary_read(actor+offset,out,size);
}
static uint64_t boundary_resolve(uint32_t handle) {
    uint8_t ready; uint32_t generation; uint64_t actor;
    if (!(handle&0x7ffffu) || !boundary_read(BOUNDARY_READY,&ready,1) || !(ready&1)) return 0;
    uint64_t entry=BOUNDARY_HANDLES+(uint64_t)((handle>>19)&0xfffu)*0x18;
    if (handle&0x80000000u) entry+=0x1a028;
    if (!boundary_read(entry+0x20,&generation,4) || generation!=(handle&0x7ffffu) ||
        !boundary_read(entry+0x10,&actor,8)) return 0;
    return actor;
}
static void boundary_invalidate(void) {
    boundary.master_live=0;
    boundary.identity_valid=0;
    boundary.gate_dirty=1;
}
enum { NOTICE_NONE, NOTICE_MASTER, NOTICE_LEASE, NOTICE_AREA, NOTICE_ENEMY, NOTICE_IDENTITY, NOTICE_RACE, NOTICE_SCAN_CAP };
static void boundary_rejected(unsigned reason,uint64_t actor) {
    if (reason==boundary.last_notice || boundary.notices>=NOTICE_LIMIT) return;
    static const char *const names[]={"none","master-not-ready","master-lease-or-selection","area-changed",
        "enemy-snapshot","single-spawn-identity","snapshot-race-or-expiry","identity-scan-cap"};
    boundary.last_notice=reason;boundary.notices++;
    rt_log("coop enemy boundary rejected: reason %s candidate %llx notice %u/%u; no validated row, no mutation",
        names[reason],(unsigned long long)actor,boundary.notices,NOTICE_LIMIT);
}
static int boundary_party(BoundaryParty *out) {
    BoundaryParty p={0}; uint8_t type; uint32_t self,flags;
    if (!boundary_read(BOUNDARY_PARTY,p.bytes,sizeof p.bytes) || p.bytes[0x15]!=1 || p.bytes[0x16]!=1) return 0;
    for (unsigned i=0;i<4;i++) {
        uint32_t handle;memcpy(&handle,p.bytes+0xc+i*0x14,4);
        p.actors[i]=boundary_resolve(handle);
        if (i==0) p.master_handle=handle;
    }
    p.master=p.actors[0];
    if (!p.master || !boundary_field(p.master,0xb4,&type,1) || type!=2 ||
        !boundary_field(p.master,0x130,&self,4) || self!=p.master_handle ||
        !boundary_field(p.master,0xd0,&flags,4) || (flags&((1u<<6)|(1u<<16))) ||
        !boundary_field(p.master,0x1f0,&p.master_model,8) || !p.master_model ||
        !boundary_field(p.master,0x138,&p.target_handle,4)) return 0;
    p.target=boundary_resolve(p.target_handle);
    unsigned char after[sizeof p.bytes];
    if (!boundary_read(BOUNDARY_PARTY,after,sizeof after) || memcmp(after,p.bytes,sizeof after) ||
        boundary_resolve(p.master_handle)!=p.master) return 0;
    memcpy(out,&p,sizeof p);
    return 1;
}
static int boundary_same_party(const BoundaryParty *a,const BoundaryParty *b) {
    return !memcmp(a,b,sizeof *a);
}
static int boundary_details(uint64_t actor,uint32_t handle,uint64_t component,BoundaryDetails *out) {
    BoundaryDetails v={0};
    uint64_t bank_actor;
    uint32_t generation;
    uint64_t entry=BOUNDARY_HANDLES+(uint64_t)((handle>>19)&0xfffu)*0x18;
    if (handle&0x80000000u) entry+=0x1a028;
    if (!boundary_field(component,0x10,&v.owner_cache,8) ||
        /* Native 1cc9c4, index 2: LD64 at +0xa8+2*0xd8 == +0x258. */
        !boundary_field(component,0x258,&v.hp_counter,8) ||
        !boundary_field(component,0x3ce0,&v.callback,8) ||
        !boundary_field(component,0x3e50,&v.threshold,2) ||
        !boundary_field(component,0x3e52,&v.latch,1) ||
        !boundary_field(component,0x3e54,v.threshold_pairs,sizeof v.threshold_pairs) ||
        !boundary_field(actor,0xd0,&v.actor_flags,4) ||
        !boundary_field(actor,0xd6,&v.pending_cleanup,1) ||
        !boundary_read(BOUNDARY_MASTER_INIT,&v.master_init,1) ||
        !boundary_read(entry+0x10,&bank_actor,8) || bank_actor!=actor ||
        !boundary_read(entry+0x18,&v.release_callback,8) ||
        !boundary_read(entry+0x20,&generation,4) || generation!=(handle&0x7ffffu) ||
        !boundary_field(actor,0x1f8,&v.movement,8)) return 0;
    if (v.movement &&
        (!boundary_field(v.movement,0,&v.movement_vtable,8) ||
         !boundary_field(v.movement_vtable,0x38,&v.movement_update,8) ||
         !boundary_field(v.movement_vtable,0x78,&v.movement_advance,8) ||
         !boundary_field(v.movement,0x20,&v.child,8))) return 0;
    if (v.child &&
        (!boundary_field(v.child,0,&v.child_vtable,8) ||
         !boundary_field(v.child,0x20,&v.child_ready,1) ||
         !boundary_field(v.child_vtable,8,&v.child_release,8) ||
         !boundary_field(v.child_vtable,0x18,&v.child_update,8) ||
         !boundary_field(v.child_vtable,0x30,&v.child_dispatch,8))) return 0;
    memcpy(out,&v,sizeof v);
    return 1;
}

static void boundary_stack(uint64_t sp,uint64_t fp,BoundaryStack *out) {
    memset(out,0,sizeof *out);
    out->stop_fp=fp;
    if (sp<0x10000 || (sp&15) || sp>RT_ADDRESS_LIMIT-STACK_SPAN) {
        out->stop=STACK_BOUNDS;return;
    }
    while (fp) {
        out->stop_fp=fp;
        out->stop_lr=0;
        if ((fp&7) || fp<sp || fp-sp>STACK_SPAN-16) { out->stop=STACK_BOUNDS;return; }
        uint64_t frame[2],again[2];
        if (!boundary_read(fp,frame,sizeof frame) || !boundary_read(fp,again,sizeof again)) {
            out->stop=STACK_UNREADABLE;return;
        }
        if (memcmp(frame,again,sizeof frame)) { out->stop=STACK_CHANGED;return; }
        out->stop_lr=frame[1];
        if (frame[1]<MOD_MAIN_BASE || frame[1]>=BOUNDARY_TEXT_END || (frame[1]&3)) {
            out->stop=STACK_NON_MAIN;return;
        }
        out->returns[out->count++]=frame[1];
        if (frame[0] && frame[0]<=fp) { out->stop=STACK_LINK;return; }
        fp=frame[0];
        if (out->count==STACK_FRAME_LIMIT && fp) { out->stop_fp=fp;out->stop_lr=0;out->stop=STACK_CAP;return; }
    }
    out->stop_fp=0;out->stop_lr=0;out->stop=STACK_ROOT;
}

static void boundary_stack_log(uint64_t now,uint64_t actor,uint64_t sp,uint64_t fp,
                               uint64_t lr,uint64_t guest_tls,const BoundaryStack *stack) {
    static const char *const stops[]={"null-fp","frame-cap","bounds","unreadable","changed","non-main-return","nonmonotonic-link"};
    char returns[STACK_FRAME_LIMIT*18+1]={0};
    size_t used=0;
    for (unsigned i=0;i<stack->count;i++) {
        int count=snprintf(returns+used,sizeof returns-used,"%s%llx",i?" ":"",(unsigned long long)stack->returns[i]);
        if (count<0 || (size_t)count>=sizeof returns-used) break;
        used+=(size_t)count;
    }
    rt_log("coop enemy boundary stack: ms %llu actor %llx sp %llx fp %llx live-lr %llx guest-tls %llx frames %u/%u stop %s stop-fp %llx stop-lr %llx returns %s; bounded candidate chain, not exclusive ownership",
        (unsigned long long)now,(unsigned long long)actor,(unsigned long long)sp,(unsigned long long)fp,
        (unsigned long long)lr,(unsigned long long)guest_tls,stack->count,STACK_FRAME_LIMIT,stops[stack->stop],
        (unsigned long long)stack->stop_fp,(unsigned long long)stack->stop_lr,returns);
}

void rt_coop_enemy_boundary_tick(uint64_t actor,float dt,uint64_t sp,uint64_t fp,uint64_t lr,uint64_t guest_tls) {
    if (!boundary_enabled()) return;
    if (atomic_flag_test_and_set_explicit(&boundary_busy,memory_order_acquire)) {
        atomic_store_explicit(&boundary_dropped,1,memory_order_relaxed);
        return;
    }
    if (boundary.rows>=TOTAL_ROW_LIMIT) goto done;
    uint64_t now=kern_now_ns()/1000000;
    if (atomic_exchange_explicit(&boundary_dropped,0,memory_order_relaxed)) boundary_invalidate();
    if (boundary.clock_seen && now<boundary.last_ms) { boundary_invalidate();goto done; }
    boundary.last_ms=now;boundary.clock_seen=1;
    uint8_t type;
    if (!boundary_field(actor,0xb4,&type,1) || (type!=2 && type!=5)) goto done;
    // Unselected enemies cannot trigger a scan, advance the gate, or produce rows.
    if (type==5 && actor!=boundary.party.target) goto done;
    if (type==5 && !boundary.master_live) { boundary_rejected(NOTICE_MASTER,actor);goto done; }
    BoundaryParty party;
    if (!boundary_party(&party)) { boundary_invalidate();boundary_rejected(NOTICE_LEASE,actor);goto done; }
    if (actor==party.master) {
        XcxCoopAreaSnapshot area;
        int valid=xcx_coop_observe_area(MOD_MAIN_BASE,boundary_read,&area);
        if (!isfinite(dt) || dt<=0 || !valid) {
            boundary_invalidate();
            xcx_coop_area_gate_step(&boundary.gate,now,actor,party.master_handle,0,0,NULL);
            goto done;
        }
        if (boundary.party.master && (boundary.party.master!=party.master ||
            boundary.party.master_handle!=party.master_handle || boundary.party.master_model!=party.master_model))
            boundary_invalidate();
        if (!boundary_same_party(&boundary.party,&party)) boundary.identity_valid=0;
        if (boundary.gate_dirty) {
            xcx_coop_area_gate_step(&boundary.gate,now,actor,party.master_handle,0,0,NULL);
            boundary.gate_dirty=0;
        }
        uint32_t area_class=xcx_coop_area_gate_step(&boundary.gate,now,actor,party.master_handle,dt,1,&area);
        BoundaryParty after;
        if (!boundary_party(&after) || !boundary_same_party(&party,&after)) { boundary_invalidate();goto done; }
        boundary.party=party;boundary.area=area;boundary.master_ms=now;boundary.master_thread=plat_thread_id();
        boundary.master_live=area_class==XCX_COOP_AREA_OBSERVED_OVERWORLD;
        if (!boundary.master_live) boundary.identity_valid=0;
        if ((!boundary.scope_seen || boundary.scope_handle!=party.target_handle || boundary.scope_class!=area_class) && boundary.notices<NOTICE_LIMIT) {
            boundary.scope_seen=1;boundary.scope_handle=party.target_handle;boundary.scope_class=area_class;boundary.notices++;
            rt_log("coop enemy boundary scope: ms %llu master %llx handle %08x thread %u selected-handle %08x candidate %llx area-class %u notice %u/%u; selection candidates only, no validated enemy row",
                (unsigned long long)now,(unsigned long long)actor,party.master_handle,boundary.master_thread,
                party.target_handle,(unsigned long long)party.target,area_class,boundary.notices,NOTICE_LIMIT);
        }
        goto done;
    }
    if (type!=5 || actor!=party.target) goto done;
    if (!isfinite(dt) || dt<=0 || !boundary.master_live || now<boundary.master_ms || now-boundary.master_ms>MASTER_AGE_MS ||
        !boundary_same_party(&boundary.party,&party)) { boundary_invalidate();boundary_rejected(NOTICE_LEASE,actor);goto done; }
    XcxCoopAreaSnapshot area;
    XcxCoopAreaGate gate=boundary.gate;
    if (!xcx_coop_observe_area(MOD_MAIN_BASE,boundary_read,&area) || memcmp(&area,&boundary.area,sizeof area) ||
        xcx_coop_area_gate_step(&gate,now,party.master,party.master_handle,dt,1,&area)!=XCX_COOP_AREA_OBSERVED_OVERWORLD) {
        boundary_invalidate();boundary_rejected(NOTICE_AREA,actor);goto done;
    }
    XcxCoopEnemySnapshot enemy;
    if (!xcx_coop_observe_enemy(MOD_MAIN_BASE,party.master,party.actors,boundary_read,boundary_resolve,&enemy) || enemy.actor!=actor) {
        boundary.identity_valid=0;boundary_rejected(NOTICE_ENEMY,actor);goto done;
    }
    if (boundary.observed_actor!=actor || boundary.observed_handle!=enemy.local_handle ||
        boundary.observed_component!=enemy.battle_component) {
        boundary.observed_actor=actor;boundary.observed_handle=enemy.local_handle;
        boundary.observed_component=enemy.battle_component;boundary.binding_rows=0;boundary.callbacks=0;boundary.row_seen=0;
    }
    if (boundary.callbacks!=UINT64_MAX) boundary.callbacks++;
    if (boundary.binding_rows>=BINDING_ROW_LIMIT || (boundary.row_seen && now-boundary.row_ms<ROW_INTERVAL_MS)) goto done;
    if (boundary.scans>=SCAN_LIMIT) { boundary_rejected(NOTICE_SCAN_CAP,actor);goto done; }
    if (boundary.scan_seen && now-boundary.scan_ms<SCAN_INTERVAL_MS) goto done;
    boundary.scans++;boundary.scan_seen=1;boundary.scan_ms=now;
    boundary.identity_valid=xcx_coop_enemy_identity_for_actor(MOD_MAIN_BASE,enemy.local_handle,actor,
        boundary_read,boundary_resolve,&boundary.identity);
    if (!boundary.identity_valid || boundary.identity.battle_component!=enemy.battle_component ||
        boundary.identity.enemy_data_id!=enemy.enemy_data_id) { boundary.identity_valid=0;boundary_rejected(NOTICE_IDENTITY,actor);goto done; }
    BoundaryDetails details,details_after;BoundaryParty after;XcxCoopEnemySnapshot enemy_after;XcxCoopAreaSnapshot area_after;
    if (!boundary_details(actor,enemy.local_handle,enemy.battle_component,&details)) {
        boundary_invalidate();boundary_rejected(NOTICE_RACE,actor);goto done;
    }
    BoundaryStack stack;
    boundary_stack(sp,fp,&stack);
    if (!xcx_coop_observe_enemy(MOD_MAIN_BASE,party.master,party.actors,boundary_read,boundary_resolve,&enemy_after) ||
        memcmp(&enemy,&enemy_after,sizeof enemy) ||
        !boundary_details(actor,enemy.local_handle,enemy.battle_component,&details_after) || memcmp(&details,&details_after,sizeof details) ||
        !boundary_party(&after) || !boundary_same_party(&party,&after) ||
        !xcx_coop_observe_area(MOD_MAIN_BASE,boundary_read,&area_after) || memcmp(&area,&area_after,sizeof area)) {
        boundary_invalidate();boundary_rejected(NOTICE_RACE,actor);goto done;
    }
    uint64_t finished=kern_now_ns()/1000000;
    if (finished<now || finished-boundary.master_ms>MASTER_AGE_MS ||
        atomic_exchange_explicit(&boundary_dropped,0,memory_order_relaxed)) { boundary_invalidate();boundary_rejected(NOTICE_RACE,actor);goto done; }
    now=finished;boundary.last_ms=now;
    boundary.rows++;boundary.binding_rows++;boundary.row_seen=1;boundary.row_ms=now;
    boundary.last_notice=NOTICE_NONE;
    rt_log("coop enemy boundary: ms %llu thread %u master-thread %u master-age %llu actor %llx handle %08x component %llx owner-cache %llx key %u:%u group %u data %u level %u hp %d/%d callbacks %llu row %u/%u callback %llx threshold %u latch %u pairs %u %u %u %u %u %u actor-flags %08x cleanup %u hp-counter %llu master-init %u release %llx movement %llx vtable %llx update %llx advance %llx child %llx vtable %llx ready %u release %llx update %llx dispatch %llx; selected pre-battle diagnostic only, not mutation-safe",
        (unsigned long long)now,plat_thread_id(),boundary.master_thread,(unsigned long long)(now-boundary.master_ms),
        (unsigned long long)actor,enemy.local_handle,(unsigned long long)enemy.battle_component,(unsigned long long)details.owner_cache,
        boundary.identity.source_bank_id,boundary.identity.source_ordinal,boundary.identity.group_key,enemy.enemy_data_id,enemy.level,
        enemy.hp,enemy.max_hp,(unsigned long long)boundary.callbacks,boundary.binding_rows,boundary.rows,
        (unsigned long long)details.callback,details.threshold,details.latch,
        details.threshold_pairs[0],details.threshold_pairs[1],details.threshold_pairs[2],details.threshold_pairs[3],details.threshold_pairs[4],details.threshold_pairs[5],details.actor_flags,
        details.pending_cleanup,(unsigned long long)details.hp_counter,details.master_init,(unsigned long long)details.release_callback,
        (unsigned long long)details.movement,(unsigned long long)details.movement_vtable,(unsigned long long)details.movement_update,
        (unsigned long long)details.movement_advance,(unsigned long long)details.child,(unsigned long long)details.child_vtable,
        details.child_ready,(unsigned long long)details.child_release,(unsigned long long)details.child_update,(unsigned long long)details.child_dispatch);
    boundary_stack_log(now,actor,sp,fp,lr,guest_tls,&stack);
done:
    atomic_flag_clear_explicit(&boundary_busy,memory_order_release);
}
