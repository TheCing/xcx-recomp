#include "coop_enemy_death_observe.h"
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

#define DEATH_MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define DEATH_PARTY DEATH_MAIN(0x1df58d0)
#define DEATH_HANDLES DEATH_MAIN(0x1dc1868)
enum { DEATH_LEASE_MS=250, DEATH_HEALTH_MS=2000, DEATH_TIME_MS=900000,
       DEATH_ROWS=1024, DEATH_SCAN_LIMIT=32, DEATH_SCAN_MS=1000 };
typedef struct DeathParty {
    unsigned char bytes[0x54];
    uint64_t actors[4],master,model;
    uint32_t handle,target;
} DeathParty;
typedef struct DeathSample {
    uint64_t model,battle,kind1,kind1_vtable,owner,kind1_owner,counter,callback;
    uint64_t secondary_vtable,predicate,action,manager,drop_count,persistent;
    int32_t hp,max_hp;
    uint32_t selected,flags,queue_count,queue_14,queue_2f,queue_72,manager_value,manager_source,loot_rate,progress,kill_count;
    float progress_scale;
    uint16_t level,threshold,loot_table,progress_extra,kill_index,credit_index;
    uint8_t participation,cleanup,protection,latch,rule_enabled,dead,loot_flag,drop_ready,listener_enabled;
    uint8_t manager_valid,drop_valid,kill_valid,listener_valid;
    /* Coherence check only. Never dereference a queued payload or log its bytes. */
    unsigned char active_nodes[128][32];
} DeathSample;
static atomic_flag death_busy=ATOMIC_FLAG_INIT;
static atomic_bool death_dropped=ATOMIC_VAR_INIT(0);
static struct {
    XcxCoopAreaGate gate;
    XcxCoopAreaSnapshot area;
    DeathParty party,pinned_party;
    XcxCoopEnemyIdentity identity;
    DeathSample last;
    uint64_t last_ms,master_ms,start_ms,row_ms,scan_ms;
    uint32_t master_thread;
    unsigned scans,rows;
    int clock_seen,master_live,pinned,stopped,scan_seen;
} death_state;
static void death_progress_row(uint64_t now,const char *phase);
static void death_final_globals(uint64_t now);

static int death_enabled(void) {
    const char *v=cfg_get("XCX_COOP_ENEMY_DEATH_OBSERVE"),*mode=cfg_get("XCX_COOP_MODE");
    return v && !strcmp(v,"1") && mode &&
        (!strcmp(mode,"probe") || !strcmp(mode,"host") || !strcmp(mode,"client"));
}
static int death_read(uint64_t a,void *out,size_t size) {
    return a>=0x10000 && a<RT_ADDRESS_LIMIT && size<=RT_ADDRESS_LIMIT-a && plat_mem_read(a,out,size);
}
static int death_field(uint64_t a,uint64_t off,void *out,size_t size) {
    return a>=0x10000 && !(a&7) && off<=UINT64_MAX-a && death_read(a+off,out,size);
}
static uint64_t death_resolve(uint32_t handle) {
    uint8_t ready;uint32_t generation;uint64_t actor;
    if (!(handle&0x7ffffu) || !death_read(DEATH_MAIN(0x1df58c0),&ready,1) || !(ready&1)) return 0;
    uint64_t entry=DEATH_HANDLES+(uint64_t)((handle>>19)&0xfffu)*0x18;
    if (handle&0x80000000u) entry+=0x1a028;
    if (!death_read(entry+0x20,&generation,4) || generation!=(handle&0x7ffffu) ||
        !death_read(entry+0x10,&actor,8)) return 0;
    return actor;
}
static void death_stop(uint64_t now,const char *why) {
    if (death_state.stopped) return;
    death_state.stopped=1;death_state.master_live=0;
    /* No enemy pointer is followed here: generation removal can be the first
       observation of completed native cleanup, before another enemy callback. */
    if (death_state.pinned) { death_progress_row(now,"terminal");death_final_globals(now); }
    rt_log("coop enemy death stopped: ms %llu actor %llx handle %08x rows %u scans %u reason %s; read-only stream ended, missing later events unknown, no rearm",
        (unsigned long long)now,(unsigned long long)death_state.identity.actor,
        death_state.identity.local_handle,death_state.rows,death_state.scans,why);
}
static int death_party(DeathParty *out) {
    DeathParty p={0};uint8_t type;uint32_t self,flags;
    if (!death_read(DEATH_PARTY,p.bytes,sizeof p.bytes) || p.bytes[0x15]!=1 || p.bytes[0x16]!=1) return 0;
    for (unsigned i=0;i<4;i++) {
        uint32_t h;memcpy(&h,p.bytes+0xc+i*0x14,4);p.actors[i]=death_resolve(h);if (!i) p.handle=h;
    }
    p.master=p.actors[0];
    if (!p.master || !death_field(p.master,0xb4,&type,1) || type!=2 ||
        !death_field(p.master,0x130,&self,4) || self!=p.handle ||
        !death_field(p.master,0xd0,&flags,4) || (flags&((1u<<6)|(1u<<16))) ||
        !death_field(p.master,0x1f0,&p.model,8) || !p.model ||
        !death_field(p.master,0x138,&p.target,4)) return 0;
    unsigned char again[sizeof p.bytes];
    if (!death_read(DEATH_PARTY,again,sizeof again) || memcmp(again,p.bytes,sizeof again) ||
        death_resolve(p.handle)!=p.master) return 0;
    *out=p;return 1;
}
static int death_same_party(DeathParty a,DeathParty b) {
    a.target=b.target=0;return !memcmp(&a,&b,sizeof a);
}
static int death_site(uint64_t master) {
    float p[3];if (!death_field(master,0x50,p,sizeof p)) return 0;
    for (unsigned i=0;i<3;i++) if (!isfinite(p[i])) return 0;
    float x=p[0]+1796.23f,z=p[2]-5976.34f;
    return x*x+z*z<=350.0f*350.0f && fabsf(p[1]+37.4f)<=150.0f;
}
static int death_queue(uint64_t kind,DeathSample *s) {
    uint8_t sentinel,head,tail;
    if (!death_field(kind,0x10e0,&s->queue_count,4) || s->queue_count>128 ||
        !death_field(kind,0x50,&sentinel,1) || sentinel ||
        !death_field(kind,0x51,&head,1) || !death_field(kind,0x52,&tail,1)) return 0;
    unsigned previous=0,index=head;
    for (unsigned i=0;i<s->queue_count;i++) {
        if (!index || index>128 || s->active_nodes[index-1][0x18]) return 0;
        unsigned char *node=s->active_nodes[index-1];
        if (!death_field(kind,0x38+(uint64_t)index*32,node,32) || node[0x18]!=index || node[0x1a]!=previous) return 0;
        uint32_t event;memcpy(&event,node,4);
        s->queue_14+=event==0x14;s->queue_2f+=event==0x2f;s->queue_72+=event==0x72;
        previous=index;index=node[0x19];
    }
    return !index && previous==tail;
}
static int death_sample(uint64_t actor,uint32_t handle,uint32_t selected,DeathSample *out) {
    DeathSample s={0};uint64_t vt;uint8_t type;uint16_t data;uint32_t self,owner_handle;
    s.selected=selected;
    if (!actor || death_resolve(handle)!=actor ||
        !death_field(actor,0,&vt,8) || vt!=DEATH_MAIN(0x1c33200) ||
        !death_field(actor,0xb4,&type,1) || type!=5 ||
        !death_field(actor,0x130,&self,4) || self!=handle ||
        !death_field(actor,0x28c,&data,2) || data!=2139 ||
        !death_field(actor,0x1f0,&s.model,8) || !s.model ||
        !death_field(actor,0x200,&s.battle,8) || !death_field(s.battle,0,&vt,8) || vt!=DEATH_MAIN(0x1c31748) ||
        !death_field(s.battle,8,&owner_handle,4) || owner_handle!=handle ||
        !death_field(s.battle,0x10,&s.owner,8) || (s.owner && s.owner!=actor) ||
        !death_field(s.battle,0x250,&s.hp,4) || !death_field(s.battle,0x254,&s.max_hp,4) ||
        s.hp<0 || s.hp>s.max_hp || s.max_hp!=106381 ||
        !death_field(s.battle,0x3e3e,&s.level,2) || s.level!=28 ||
        !death_field(s.battle,0x258,&s.counter,8) || !death_field(s.battle,0x3cbc,&s.protection,1) ||
        !death_field(s.battle,0x3ce0,&s.callback,8) || !death_field(s.battle,0x3e50,&s.threshold,2) ||
        !death_field(s.battle,0x3e52,&s.latch,1) ||
        !death_field(actor,0xb6,&s.participation,1) || !death_field(actor,0xd0,&s.flags,4) ||
        !death_field(actor,0xd6,&s.cleanup,1) || !death_field(actor,0x1e0,&s.kind1,8) ||
        !death_field(s.kind1,0,&s.kind1_vtable,8) || s.kind1_vtable!=DEATH_MAIN(0x1c2fe18) ||
        !death_field(s.kind1,8,&owner_handle,4) || owner_handle!=handle ||
        !death_field(s.kind1,0x10,&s.kind1_owner,8) || (s.kind1_owner && s.kind1_owner!=actor) ||
        !death_field(s.kind1,0x10e8,&s.secondary_vtable,8) || s.secondary_vtable!=DEATH_MAIN(0x1c2ff10) ||
        !death_field(s.kind1,0x1120,&s.rule_enabled,1) ||
        !death_field(s.kind1,0x1128,&s.predicate,8) || s.predicate!=DEATH_MAIN(0x193024) ||
        !death_field(s.kind1,0x1130,&s.action,8) || s.action!=DEATH_MAIN(0x193088) ||
        !death_field(s.kind1,0x13b0,&s.dead,1) || !death_queue(s.kind1,&s)) return 0;
    if (!death_field(s.battle,0x3d6a,&s.loot_table,2) || !death_field(s.battle,0x3d60,&s.loot_rate,4) ||
        !death_field(s.battle,0x3d64,&s.loot_flag,1) || !death_field(s.battle,0x3cf4,&s.progress,4) ||
        !death_field(s.battle,0x3cf8,&s.progress_scale,4) || !death_field(s.battle,0x3cfc,&s.progress_extra,2)) return 0;
    if (!death_field(s.battle,0x3d66,&s.credit_index,2) || !death_field(s.battle,0x3d68,&s.kill_index,2)) return 0;
    if (death_resolve(handle)!=actor) return 0;
    *out=s;return 1;
}
static void death_globals_once(DeathSample *s) {
    if (death_read(DEATH_MAIN(0x1e0cc38),&s->manager,8) && s->manager)
        s->manager_valid=death_field(s->manager,0x2e8,&s->manager_value,4) && death_field(s->manager,0x2fc,&s->manager_source,4);
    /* The drop manager is static; its getter must not initialize it here. */
    if (death_read(DEATH_MAIN(0x1f8f198),&s->drop_ready,1) && (s->drop_ready&1))
        s->drop_valid=death_field(DEATH_MAIN(0x1f7ac48),0x14508,&s->drop_count,8) && s->drop_count<=20;
    s->listener_valid=death_read(DEATH_MAIN(0x1f97d84),&s->listener_enabled,1);
    if (death_read(DEATH_MAIN(0x1dc1408),&s->persistent,8) && s->persistent && s->kill_index<=0xbb8)
        s->kill_valid=death_field(s->persistent,0xa0758+(uint64_t)s->kill_index*12,&s->kill_count,4);
}
static void death_globals(DeathSample *s) {
    DeathSample a={0},b={0};a.kill_index=b.kill_index=s->kill_index;
    death_globals_once(&a);death_globals_once(&b);
    if (a.manager_valid && b.manager_valid && a.manager==b.manager && a.manager_value==b.manager_value && a.manager_source==b.manager_source) {
        s->manager_valid=1;s->manager=a.manager;s->manager_value=a.manager_value;s->manager_source=a.manager_source;
    }
    if (a.drop_ready==b.drop_ready) s->drop_ready=a.drop_ready;
    if (a.drop_valid && b.drop_valid && a.drop_ready==b.drop_ready && a.drop_count==b.drop_count) {
        s->drop_valid=1;s->drop_count=a.drop_count;
    }
    if (a.listener_valid && b.listener_valid && a.listener_enabled==b.listener_enabled) {
        s->listener_valid=1;s->listener_enabled=a.listener_enabled;
    }
    if (a.kill_valid && b.kill_valid && a.persistent==b.persistent && a.kill_count==b.kill_count) {
        s->kill_valid=1;s->persistent=a.persistent;s->kill_count=a.kill_count;
    }
}
static void death_final_globals(uint64_t now) {
    DeathSample s={0};s.kill_index=death_state.last.kill_index;death_globals(&s);
    rt_log("coop enemy death final globals: ms %llu persistent %llx kill-index %u kill-valid %u kill-count %u drop-ready %u drop-valid %u drop-count %llu manager-valid %u manager-2e8 %u manager-source %08x; no enemy dereference, local attribution unresolved",
        (unsigned long long)now,(unsigned long long)s.persistent,s.kill_index,s.kill_valid,s.kill_count,
        s.drop_ready,s.drop_valid,(unsigned long long)s.drop_count,s.manager_valid,s.manager_value,s.manager_source);
}
typedef struct DeathEffectRecord {
    uint32_t active,ids[4];
    float values[4];
} DeathEffectRecord;
typedef struct DeathEffects {
    unsigned valid,count_56,count_bc;
    float sum_56,sum_bc;
    const char *status;
} DeathEffects;
static int death_effect_records(uint64_t battle,DeathEffectRecord records[63]) {
    memset(records,0,sizeof(DeathEffectRecord)*63);
    for (unsigned i=0;i<63;i++) {
        uint64_t off=0x368+(uint64_t)i*0x88;
        if (!death_field(battle,off+4,&records[i].active,4)) return 0;
        if (!records[i].active) continue;
        for (unsigned j=0;j<4;j++) {
            if (!death_field(battle,off+0x2c+12*j,&records[i].ids[j],4) ||
                !death_field(battle,off+0x30+12*j,&records[i].values[j],4)) return 0;
        }
    }
    return 1;
}
static int death_effect_binding(uint64_t battle) {
    uint64_t current,vt;
    return death_resolve(death_state.identity.local_handle)==death_state.identity.actor &&
        death_field(death_state.identity.actor,0x200,&current,8) && current==battle &&
        death_field(battle,0,&vt,8) && vt==DEATH_MAIN(0x1c31748);
}
static DeathEffects death_effects(uint64_t battle,uint64_t now) {
    DeathEffects result={.status="binding"};DeathEffectRecord a[63],b[63];
    if (!death_effect_binding(battle)) return result;
    result.status="unreadable";
    if (!death_effect_records(battle,a) || !death_effect_records(battle,b)) return result;
    result.status="changed";if (memcmp(a,b,sizeof a)) return result;
    result.status="binding";if (!death_effect_binding(battle)) return result;
    uint64_t finished=kern_now_ns()/1000000;
    result.status="expired";if (finished<now || finished-now>DEATH_LEASE_MS) return result;
    /* Same record/pair order as the native zero-modifier lookup. This is a
       diagnostic host float sum, not an emulated native effect or lethal gate. */
    for (unsigned i=0;i<63;i++) if (a[i].active) for (unsigned j=0;j<4;j++) {
        uint32_t id=a[i].ids[j];float value=a[i].values[j];
        if (id!=0x56 && id!=0xbc) continue;
        if (!isfinite(value)) { result=(DeathEffects){.status="nonfinite"};return result; }
        if (id==0x56) { result.count_56++;result.sum_56+=value; }
        else { result.count_bc++;result.sum_bc+=value; }
        if (!isfinite(result.sum_56) || !isfinite(result.sum_bc)) {
            result=(DeathEffects){.status="nonfinite"};return result;
        }
    }
    result.valid=1;result.status="coherent";return result;
}
static int death_changed(DeathSample a,DeathSample b) {
    /* Ordinary hits/animation flags/general queue churn may occur every frame.
       Keep them in 2-second health rows, reserving immediate rows for zero HP
       and the tracked death/participation/counter/credit state. */
    if ((a.hp==0)!=(b.hp==0)) return 1;
    a.hp=b.hp=0;a.flags=b.flags=0;a.queue_count=b.queue_count=0;
    return memcmp(&a,&b,offsetof(DeathSample,active_nodes))!=0;
}
static void death_row(uint64_t now,const DeathSample *s) {
    DeathEffects effects=death_effects(s->battle,now);
    if (!death_state.rows || (!death_state.last.dead && s->dead)) death_progress_row(now,s->dead?"dead-flag":"binding");
    death_state.rows++;death_state.row_ms=now;death_state.last=*s;
    rt_log("coop enemy death: ms %llu thread %u actor %llx handle %08x battle %llx key 2:147 data 2139 level %u hp %d/%d counter %llu protection %u actor-b6 %02x flags %08x cleanup %u selected %08x kind1 %llx vtable %llx owner %llx secondary-vtable %llx rule2 %u predicate %llx action %llx dead %u queue %u present-14 %u present-2f %u present-72 %u manager %llx manager-valid %u manager-2e8 %u manager-source %08x callback %llx threshold %u latch %u loot-table %u loot-rate-raw %u loot-flag %u progress %u scale %.9g extra %u drop-ready %u drop-valid %u drop-count %llu listener-valid %u listener-enabled %u persistent %llx credit-index %u kill-index %u kill-valid %u kill-count %u effects-valid %u effects-status %s effect56-count %u sum %.9g effectbc-count %u sum %.9g row %u; own-prebattle read-only presence, not event/reward receipt",
        (unsigned long long)now,plat_thread_id(),(unsigned long long)death_state.identity.actor,
        death_state.identity.local_handle,(unsigned long long)s->battle,s->level,s->hp,s->max_hp,
        (unsigned long long)s->counter,s->protection,s->participation,s->flags,s->cleanup,s->selected,
        (unsigned long long)s->kind1,(unsigned long long)s->kind1_vtable,(unsigned long long)s->kind1_owner,
        (unsigned long long)s->secondary_vtable,s->rule_enabled,(unsigned long long)s->predicate,
        (unsigned long long)s->action,s->dead,s->queue_count,s->queue_14,s->queue_2f,s->queue_72,
        (unsigned long long)s->manager,s->manager_valid,s->manager_value,s->manager_source,(unsigned long long)s->callback,
        s->threshold,s->latch,s->loot_table,s->loot_rate,s->loot_flag,s->progress,(double)s->progress_scale,
        s->progress_extra,s->drop_ready,s->drop_valid,(unsigned long long)s->drop_count,s->listener_valid,s->listener_enabled,
        (unsigned long long)s->persistent,s->credit_index,s->kill_index,s->kill_valid,s->kill_count,
        effects.valid,effects.status,effects.count_56,(double)effects.sum_56,effects.count_bc,(double)effects.sum_bc,death_state.rows);
}

typedef struct DeathProgress {
    uint64_t base;
    uint32_t experience[23],bonus[23];
    uint8_t level[23];
} DeathProgress;
static int death_progress(DeathProgress *out) {
    DeathProgress s={0};uint64_t again;
    if (!death_read(DEATH_MAIN(0x1dc1408),&s.base,8) || !s.base) return 0;
    for (unsigned i=0;i<23;i++) {
        uint64_t off=0xf8+(uint64_t)i*0x7f8;
        if (!death_field(s.base,off+0x7a,&s.level[i],1) ||
            !death_field(s.base,off+0x7c,&s.experience[i],4) ||
            !death_field(s.base,off+0x5ac,&s.bonus[i],4)) return 0;
    }
    if (!death_read(DEATH_MAIN(0x1dc1408),&again,8) || again!=s.base) return 0;
    *out=s;return 1;
}
static void death_progress_row(uint64_t now,const char *phase) {
    DeathProgress a,b;
    if (!death_progress(&a) || !death_progress(&b) || memcmp(&a,&b,sizeof a)) {
        rt_log("coop enemy death progression: ms %llu phase %s unavailable-or-changing; optional diagnostic, no initialization",(unsigned long long)now,phase);
        return;
    }
    char entries[23*40+1]={0};size_t used=0;
    for (unsigned i=0;i<23;i++) {
        int n=snprintf(entries+used,sizeof entries-used,"%s%u:%u/%u/%u",i?" ":"",i,a.level[i],a.experience[i],a.bonus[i]);
        if (n<0 || (size_t)n>=sizeof entries-used) break;
        used+=(size_t)n;
    }
    rt_log("coop enemy death progression: ms %llu phase %s base %llx id:level/within-level-exp/bonus %s; local values only, attribution unresolved",
        (unsigned long long)now,phase,(unsigned long long)a.base,entries);
}

typedef struct DeathListeners {
    uint64_t count,head,pointers[36],vtables[36],targets[36];
    uint8_t ready;
} DeathListeners;
static int death_listeners(DeathListeners *out) {
    DeathListeners s={0};uint64_t dispatcher=DEATH_MAIN(0x1dc1498);
    if (!death_read(DEATH_MAIN(0x1dc1620),&s.ready,1)) return 0;
    if (s.ready&1) {
        if (!death_field(dispatcher,0x140,&s.count,8) || s.count>36 ||
            !death_field(dispatcher,0x148,&s.head,8) || s.head>=36) return 0;
        for (unsigned i=0;i<s.count;i++)
            if (!death_field(dispatcher,0x20+8*((s.head+i)%36),&s.pointers[i],8) ||
                !death_field(s.pointers[i],0,&s.vtables[i],8) ||
                !death_field(s.vtables[i],0x128,&s.targets[i],8)) return 0;
    }
    *out=s;return 1;
}
static void death_listener_row(uint64_t now) {
    DeathListeners a,b;
    if (!death_listeners(&a) || !death_listeners(&b) || memcmp(&a,&b,sizeof a)) {
        rt_log("coop enemy death listeners: ms %llu unavailable-or-changing; optional diagnostic, no initialization or calls",(unsigned long long)now);
        return;
    }
    char entries[36*52+1]={0};size_t used=0;
    for (unsigned i=0;i<a.count;i++) {
        int n=snprintf(entries+used,sizeof entries-used,"%s%llx/%llx/%llx",i?" ":"",
            (unsigned long long)a.pointers[i],(unsigned long long)a.vtables[i],(unsigned long long)a.targets[i]);
        if (n<0 || (size_t)n>=sizeof entries-used) break;
        used+=(size_t)n;
    }
    rt_log("coop enemy death listeners: ms %llu ready %u count %llu head %llu pointer/vtable/slot128 %s; binding-time only, no calls",
        (unsigned long long)now,a.ready,(unsigned long long)a.count,(unsigned long long)a.head,entries);
}

void rt_coop_enemy_death_observe_tick(uint64_t actor,float dt) {
    if (!death_enabled()) return;
    if (atomic_flag_test_and_set_explicit(&death_busy,memory_order_acquire)) {
        atomic_store_explicit(&death_dropped,1,memory_order_relaxed);return;
    }
    if (death_state.stopped) goto done;
    uint64_t now=kern_now_ns()/1000000;
    if (atomic_exchange_explicit(&death_dropped,0,memory_order_relaxed) ||
        (death_state.clock_seen && now<death_state.last_ms)) {
        if (death_state.pinned) { death_stop(now,"contention-or-clock-rollback");goto done; }
        death_state.master_live=0;xcx_coop_area_gate_reset(&death_state.gate);
    }
    death_state.clock_seen=1;death_state.last_ms=now;
    if (death_state.pinned && (now-death_state.start_ms>=DEATH_TIME_MS || death_state.rows>=DEATH_ROWS)) {
        death_stop(now,"observation-budget");goto done;
    }
    /* Unrelated actors cannot read a pinned enemy or advance the master gate. */
    if (death_state.pinned && actor!=death_state.party.master && actor!=death_state.identity.actor) goto done;
    uint8_t type;
    if (!death_field(actor,0xb4,&type,1)) goto invalid;
    if (!death_state.pinned && type!=2 && (type!=5 || actor!=death_resolve(death_state.party.target))) goto done;
    DeathParty party;
    if (!death_party(&party)) goto invalid;
    if (type==2 && actor!=party.master) goto done;
    if (death_state.pinned && !death_same_party(party,death_state.pinned_party)) goto invalid;
    if (!isfinite(dt) || dt<=0 || !death_site(party.master)) goto invalid;
    XcxCoopAreaSnapshot area;
    if (!xcx_coop_observe_area(MOD_MAIN_BASE,death_read,&area)) goto invalid;
    if (death_state.pinned && memcmp(&area,&death_state.area,sizeof area)) goto invalid;
    if (actor==party.master) {
        if (death_state.pinned && death_resolve(death_state.identity.local_handle)!=death_state.identity.actor) goto invalid;
        if (death_state.party.master && !death_same_party(party,death_state.party)) xcx_coop_area_gate_reset(&death_state.gate);
        uint32_t state=xcx_coop_area_gate_step(&death_state.gate,now,actor,party.handle,dt,1,&area);
        DeathParty again;if (!death_party(&again) || memcmp(&party,&again,sizeof party)) goto invalid;
        death_state.party=party;death_state.area=area;death_state.master_ms=now;death_state.master_thread=plat_thread_id();
        death_state.master_live=state==XCX_COOP_AREA_OBSERVED_OVERWORLD;
        if (!death_state.master_live && death_state.pinned) goto invalid;
        goto done;
    }
    if (type!=5 || !death_state.master_live || now<death_state.master_ms || now-death_state.master_ms>DEATH_LEASE_MS ||
        plat_thread_id()!=death_state.master_thread || !death_same_party(party,death_state.party)) goto invalid;
    XcxCoopAreaGate gate=death_state.gate;
    if (memcmp(&area,&death_state.area,sizeof area) ||
        xcx_coop_area_gate_step(&gate,now,party.master,party.handle,dt,1,&area)!=XCX_COOP_AREA_OBSERVED_OVERWORLD) goto invalid;
    uint32_t handle=death_state.pinned?death_state.identity.local_handle:party.target;
    DeathSample sample,again;
    if (!death_sample(actor,handle,party.target,&sample)) goto invalid;
    if (death_state.pinned && (sample.battle!=death_state.identity.battle_component ||
        sample.kind1!=death_state.last.kind1 || sample.model!=death_state.last.model)) goto invalid;
    if (!death_state.pinned) {
        if (!sample.hp || death_resolve(party.target)!=actor) goto done;
        if (death_state.scans>=DEATH_SCAN_LIMIT) { death_stop(now,"initial-identity-scan-budget");goto done; }
        if (death_state.scan_seen && now-death_state.scan_ms<DEATH_SCAN_MS) goto done;
        death_state.scans++;death_state.scan_ms=now;death_state.scan_seen=1;
        XcxCoopEnemyIdentity identity;
        if (!xcx_coop_enemy_identity_for_actor(MOD_MAIN_BASE,handle,actor,death_read,death_resolve,&identity) ||
            identity.source_bank_id!=2 || identity.source_ordinal!=147 || identity.group_key ||
            identity.enemy_data_id!=2139 || identity.battle_component!=sample.battle) goto invalid;
        death_state.identity=identity;
    }
    DeathParty final_party;XcxCoopAreaSnapshot final_area;
    if (!death_sample(actor,handle,party.target,&again) || memcmp(&sample,&again,sizeof sample) ||
        !death_party(&final_party) || memcmp(&party,&final_party,sizeof party) ||
        !xcx_coop_observe_area(MOD_MAIN_BASE,death_read,&final_area) || memcmp(&area,&final_area,sizeof area)) goto invalid;
    death_globals(&sample);
    uint64_t finished=kern_now_ns()/1000000;
    if (finished<now || finished-death_state.master_ms>DEATH_LEASE_MS ||
        atomic_load_explicit(&death_dropped,memory_order_relaxed)) goto invalid;
    if (!death_state.pinned) {
        death_state.pinned=1;death_state.pinned_party=party;death_state.start_ms=finished;
        rt_log("coop enemy death pinned: ms %llu actor %llx handle %08x key 2:147 group 0 data 2139; one generation, target changes observed, <=1024 rows/900000ms, between-callback events may be missed",
            (unsigned long long)finished,(unsigned long long)actor,handle);
        death_listener_row(finished);
    }
    death_state.last_ms=finished;
    if (!death_state.rows || death_changed(sample,death_state.last) || finished-death_state.row_ms>=DEATH_HEALTH_MS)
        death_row(finished,&sample);
    goto done;
invalid:
    if (death_state.pinned) death_stop(now,"binding-lifecycle-or-coherent-read-invalid");
    else { death_state.master_live=0;xcx_coop_area_gate_reset(&death_state.gate); }
done:
    atomic_flag_clear_explicit(&death_busy,memory_order_release);
}
