#include "coop_combat_observe.h"
#include "coop_native_combat_runtime.h"
#include "coop_native_enemy_damage_receive_observe.h"
#include "coop_area_gate.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <math.h>
#include <stdatomic.h>
#include <string.h>

#define CMAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
typedef struct CombatParty {
    unsigned char bytes[0x54];
    uint64_t actor,model,battle;
    uint32_t handle,selected;
} CombatParty;
typedef struct CombatActor {
    uint64_t actor,model,battle,battle_vtable,owner,object,control;
    uint32_t handle,flags;
    uint8_t type,participation,cleanup;
} CombatActor;
typedef struct CombatCapture {
    unsigned char job[0x50];
    CombatActor target,source;
    int32_t hp,maximum;
    uint16_t data,level;
    uint64_t producer,consumer;
    uint32_t producer_count,consumer_count;
} CombatCapture;
static atomic_flag combat_busy=ATOMIC_FLAG_INIT;
static atomic_bool combat_dropped=ATOMIC_VAR_INIT(0);
static struct {
    XcxCoopAreaGate gate;
    XcxCoopAreaSnapshot area;
    CombatParty party;
    uint64_t last_ms,lease_ms;
    uint32_t thread;
    unsigned attempts;
    int clock_seen,leased,stopped;
} combat_observe;

static int combat_enabled(void) {
    const char *v=cfg_get("XCX_COOP_COMBAT_OBSERVE"),*mode=cfg_get("XCX_COOP_MODE");
    return v && !strcmp(v,"1") && mode &&
        (!strcmp(mode,"host") || !strcmp(mode,"client") || !strcmp(mode,"probe"));
}
static int combat_read(uint64_t a,void *out,size_t n) {
    return a>=0x10000 && a<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-a && plat_mem_read(a,out,n);
}
static int combat_pointer(uint64_t a) { return a>=0x10000 && a<RT_ADDRESS_LIMIT && !(a&7); }
static int combat_field(uint64_t a,uint64_t off,void *out,size_t n) {
    return combat_pointer(a) && off<=UINT64_MAX-a && combat_read(a+off,out,n);
}
static uint32_t combat_u32(const void *p) { uint32_t v;memcpy(&v,p,4);return v; }
static uint64_t combat_resolve(uint32_t h) {
    uint8_t ready;uint32_t generation;uint64_t actor;
    if(!(h&0x7ffffu) || !combat_read(CMAIN(0x1df58c0),&ready,1) || !(ready&1))return 0;
    uint64_t entry=CMAIN(0x1dc1868)+(uint64_t)((h>>19)&0xfffu)*0x18;
    if(h&0x80000000u)entry+=0x1a028;
    if(!combat_read(entry+0x20,&generation,4) || generation!=(h&0x7ffffu) ||
       !combat_read(entry+0x10,&actor,8) || !combat_pointer(actor))return 0;
    return actor;
}
static int combat_actor(uint32_t h,uint8_t type,CombatActor *out) {
    CombatActor s={0};uint32_t owner;
    s.handle=h;s.actor=combat_resolve(h);
    if(!s.actor || !combat_field(s.actor,0xb4,&s.type,1) || s.type!=type ||
       !combat_field(s.actor,0x130,&owner,4) || owner!=h ||
       !combat_field(s.actor,0xd0,&s.flags,4) || (s.flags&((1u<<6)|(1u<<16))) ||
       !combat_field(s.actor,0xb6,&s.participation,1) || !combat_field(s.actor,0xd6,&s.cleanup,1) || (s.cleanup&6) ||
       !combat_field(s.actor,0x1f0,&s.model,8) || !combat_pointer(s.model) ||
       !combat_field(s.actor,0x200,&s.battle,8) || !combat_field(s.battle,0,&s.battle_vtable,8) ||
       !combat_pointer(s.battle_vtable) || !combat_field(s.battle,8,&owner,4) || owner!=h ||
       !combat_field(s.battle,0x10,&s.owner,8) || (s.owner && s.owner!=s.actor) ||
       !combat_field(s.actor,0x1c8,&s.object,8) || !combat_field(s.actor,0x1d0,&s.control,8) ||
       (s.object && !combat_pointer(s.object)) || (s.control && !combat_pointer(s.control)) ||
       combat_resolve(h)!=s.actor)return 0;
    /* Weak holder addresses are opaque. Never dereference or lock either word. */
    *out=s;return 1;
}
static int combat_party(CombatParty *out) {
    CombatParty p={0};CombatActor master;
    if(!combat_read(CMAIN(0x1df58d0),p.bytes,sizeof p.bytes) || p.bytes[0x15]!=1 || p.bytes[0x16]!=1)return 0;
    p.handle=combat_u32(p.bytes+0xc);
    if(!combat_actor(p.handle,2,&master) || !combat_field(master.actor,0x138,&p.selected,4))return 0;
    p.actor=master.actor;p.model=master.model;p.battle=master.battle;
    *out=p;return 1;
}
static void combat_stop(const char *why) {
    if(!combat_observe.stopped)rt_log("coop combat capture stopped: %s; no guest writes or native calls",why);
    combat_observe.stopped=1;combat_observe.leased=0;
}
static int combat_clock(uint64_t now) {
    if(combat_observe.clock_seen && now<combat_observe.last_ms) {combat_stop("clock rollback");return 0;}
    combat_observe.clock_seen=1;combat_observe.last_ms=now;return 1;
}
void rt_coop_combat_observe_tick(uint64_t actor,float dt) {
    if(!combat_enabled())return;
    if(atomic_flag_test_and_set_explicit(&combat_busy,memory_order_acquire)) {
        atomic_store_explicit(&combat_dropped,1,memory_order_release);return;
    }
    if(combat_observe.stopped)goto done;
    if(atomic_load_explicit(&combat_dropped,memory_order_acquire)) {combat_stop("contention");goto done;}
    CombatParty p;
    if(!combat_party(&p)) {
        combat_observe.leased=0;
        uint64_t now=kern_now_ns()/1000000;
        if(combat_clock(now))xcx_coop_area_gate_step(&combat_observe.gate,now,actor,0,dt,0,NULL);
        goto done;
    }
    if(p.actor!=actor)goto done;
    uint64_t now=kern_now_ns()/1000000;
    if(!combat_clock(now))goto done;
    XcxCoopAreaSnapshot area={0};CombatParty after;
    int valid=isfinite(dt) && dt>0 && dt<=10 && xcx_coop_observe_area(MOD_MAIN_BASE,combat_read,&area) &&
        combat_party(&after) && !memcmp(&p,&after,sizeof p);
    uint32_t accepted=xcx_coop_area_gate_step(&combat_observe.gate,now,actor,p.handle,dt,valid,&area);
    combat_observe.leased=accepted==XCX_COOP_AREA_OBSERVED_OVERWORLD;
    if(combat_observe.leased) {
        combat_observe.party=p;combat_observe.area=area;combat_observe.lease_ms=now;
        combat_observe.thread=plat_thread_id();
    }
done: atomic_flag_clear_explicit(&combat_busy,memory_order_release);
}
static int combat_sample(uint64_t manager,uint64_t job,CombatCapture *out) {
    CombatCapture s={0};uint64_t current,vt;
    if(!combat_read(CMAIN(0x1f8fb30),&current,8) || current!=manager ||
       !combat_field(manager,0,&vt,8) || vt!=CMAIN(0x1c25ee8) ||
       !combat_field(job,0,s.job,sizeof s.job))return 0;
    memcpy(&vt,s.job,8);if(vt!=CMAIN(0x1c26080))return 0;
    uint32_t target=combat_u32(s.job+0x10),source=combat_u32(s.job+0x14);
    if(target!=combat_observe.party.selected || source!=combat_observe.party.handle || target==source ||
       !combat_actor(target,5,&s.target) || !combat_actor(source,2,&s.source) ||
       s.source.actor!=combat_observe.party.actor || s.source.model!=combat_observe.party.model ||
       s.source.battle!=combat_observe.party.battle || s.target.battle_vtable!=CMAIN(0x1c31748) ||
       !combat_field(s.target.actor,0x28c,&s.data,2) || s.data!=2139 ||
       !combat_field(s.target.battle,0x3e3e,&s.level,2) || s.level!=28 ||
       !combat_field(s.target.battle,0x250,&s.hp,4) || !combat_field(s.target.battle,0x254,&s.maximum,4) ||
       s.maximum!=106381 || s.hp<=0 || s.hp>s.maximum)return 0;
    int32_t amount;memcpy(&amount,s.job+0x30,4);if(amount<=0 || amount>=s.hp)return 0;
    for(unsigned i=0;i<3;i++) {float value;memcpy(&value,s.job+0x20+4*i,4);if(!isfinite(value))return 0;}
    if(!combat_field(manager,8,&s.consumer,8) || !combat_field(manager,0x10,&s.producer,8) ||
       s.consumer==s.producer || !combat_field(s.consumer,0x1218,&s.consumer_count,4) || s.consumer_count>256 ||
       !combat_field(s.producer,0x1218,&s.producer_count,4) || s.producer_count>256)return 0;
    *out=s;return 1;
}
void rt_coop_combat_observe_job(uint64_t manager,uint64_t job,uint64_t sp,uint64_t fp) {
    rt_native_combat_observe_job(manager,job,sp,fp);
    rt_native_enemy_damage_observe_job(manager,job,sp,fp);
    if(!combat_enabled())return;
    if(atomic_flag_test_and_set_explicit(&combat_busy,memory_order_acquire)) {
        atomic_store_explicit(&combat_dropped,1,memory_order_release);return;
    }
    if(combat_observe.stopped)goto done;
    if(atomic_load_explicit(&combat_dropped,memory_order_acquire)) {combat_stop("contention");goto done;}
    if(!combat_observe.leased)goto done;
    uint64_t now=kern_now_ns()/1000000;
    if(!combat_clock(now))goto done;
    if(now<combat_observe.lease_ms || now-combat_observe.lease_ms>250 || plat_thread_id()!=combat_observe.thread) {
        combat_stop("stale or different-thread master lease");goto done;
    }
    uint64_t caller;
    if(!combat_pointer(sp) || (sp&15) || sp>UINT64_MAX-0x80 || fp!=sp+0x60 ||
       !combat_read(sp+0x68,&caller,8)) {combat_stop("factory stack");goto done;}
    if(caller!=CMAIN(0x78db8))goto done; /* Ordinary result conversion only. */
    CombatParty party;XcxCoopAreaSnapshot area;
    if(!combat_party(&party) || memcmp(&party,&combat_observe.party,sizeof party) ||
       !xcx_coop_observe_area(MOD_MAIN_BASE,combat_read,&area) || memcmp(&area,&combat_observe.area,sizeof area)) {
        combat_stop("party, selection or area changed");goto done;
    }
    if(++combat_observe.attempts>16) {combat_stop("capture attempt limit");goto done;}
    CombatCapture s,after;
    if(!combat_sample(manager,job,&s) || !combat_sample(manager,job,&after) || memcmp(&s,&after,sizeof s))goto done;
    CombatParty final;XcxCoopAreaSnapshot final_area;
    if(!combat_party(&final) || memcmp(&party,&final,sizeof party) ||
       !xcx_coop_observe_area(MOD_MAIN_BASE,combat_read,&final_area) || memcmp(&area,&final_area,sizeof area)) {
        combat_stop("capture coherence");goto done;
    }
    int32_t amount;memcpy(&amount,s.job+0x30,4);
    rt_log("coop combat capture: ms %llu thread %u caller %llx manager %llx job %llx target %08x actor %llx source %08x actor %llx hp %d/%d amount %d floats %08x,%08x,%08x controls %08x extra %02x%02x target-flags %08x source-flags %08x participation %02x/%02x target-holder %llx/%llx source-holder %llx/%llx queue-count %u/%u; before enqueue, one captured job, native IDs unresolved, no damage receipt",
        (unsigned long long)now,combat_observe.thread,(unsigned long long)caller,(unsigned long long)manager,(unsigned long long)job,
        s.target.handle,(unsigned long long)s.target.actor,s.source.handle,(unsigned long long)s.source.actor,s.hp,s.maximum,amount,
        combat_u32(s.job+0x20),combat_u32(s.job+0x24),combat_u32(s.job+0x28),combat_u32(s.job+0x34),s.job[0x38],s.job[0x39],
        s.target.flags,s.source.flags,s.target.participation,s.source.participation,
        (unsigned long long)s.target.object,(unsigned long long)s.target.control,
        (unsigned long long)s.source.object,(unsigned long long)s.source.control,s.producer_count,s.consumer_count);
    combat_observe.stopped=1;combat_observe.leased=0; /* Never capture a replacement. */
done: atomic_flag_clear_explicit(&combat_busy,memory_order_release);
}
