#include "coop_native_world_observe.h"
#include "coop_native_player_flow.h"
#include "coop_observe.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
enum { SNAPSHOT_LIMIT=64, EVENT_LIMIT=8 }; /* room for a second world reset */
typedef struct ObjectSample {
    uint64_t object,control,id,manager,record,record_control,strong;
    uint8_t valid,removed,record_valid;
} ObjectSample;
typedef struct ActorSample {
    uint64_t actor,component;
    uint32_t flags,lifetime;
    uint16_t slot;
    uint8_t valid;
    ObjectSample object;
} ActorSample;
typedef struct WorldSample {
    uint64_t world,session,manager;
    uint32_t flags,handles[4];
    uint8_t party_flags[4][3],old_resolved,area_valid;
    ActorSample actors[2];
    ObjectSample retained[2];
    XcxCoopAreaSnapshot area;
} WorldSample;
static struct {
    unsigned armed,transition,role,snapshots,event_count[6],ready_known,ready_value;
    uint64_t owner,tls,thread,controller,last_ms;
    uint32_t handles[2];
    ObjectSample retained[2];
    WorldSample last;
} trace;
static atomic_flag busy=ATOMIC_FLAG_INIT;
static int pointer(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static int enabled(void) {
    const char *opt=cfg_get("XCX_NATIVE_WORLD_OBSERVE"),*mode=cfg_get("XCX_COOP_MODE"),*combat=cfg_get("XCX_NATIVE_COMBAT");
    return opt && !strcmp(opt,"1") && mode && !strcmp(mode,"off") && combat && !strcmp(combat,"living");
}
static uint64_t resolve(uint32_t h) {
    uint8_t ready=0;uint32_t g=0;uint64_t actor=0;
    if(!(h&0x7ffffu) || !rd(MAIN(0x1df58c0),&ready,1) || !(ready&1))return 0;
    uint64_t slot=MAIN(0x1dc1868)+(uint64_t)((h>>19)&0xfff)*0x18;
    if(h&0x80000000u)slot+=0x1a028;
    if(!rd(slot+0x20,&g,4) || g!=(h&0x7ffffu) || !rd(slot+0x10,&actor,8) || !pointer(actor))return 0;
    return actor;
}
static void object_sample(uint64_t p,uint64_t control,uint64_t expected_id,unsigned local,ObjectSample *s) {
    uint64_t vt=0,self=0,held=0,record_id=0;uint16_t type=0;
    ObjectSample a={0};a.object=p;a.control=control;
    if(!pointer(p) || !pointer(control) || p!=control+0x20 ||
       !rd(p,&vt,8) || vt!=MAIN(0x1c55b88) || !rd(p+8,&self,8) || self!=p ||
       !rd(p+0x10,&held,8) || held!=control || !rd(control,&vt,8) || vt!=(local?MAIN(0x1c563a0):MAIN(0x1c56a38)) ||
       !rd(control+8,&a.strong,8) || a.strong>0x100000 || !rd(p+0x20,&a.id,8) || !a.id ||
       (expected_id && a.id!=expected_id) || !rd(p+0x18,&a.manager,8) ||
       !rd(p+0x38,&a.record,8) || !rd(p+0x40,&a.record_control,8))return;
    a.valid=1;
    if(pointer(a.record) && pointer(a.record_control) && a.record==a.record_control+0x20 &&
       rd(a.record,&record_id,8) && record_id==a.id && rd(a.record+8,&type,2) && type==3 &&
       rd(a.record+0xc,&a.removed,1))a.record_valid=1;
    *s=a;
}
static void actor_sample(uint32_t h,unsigned local,ActorSample *s) {
    uint64_t p=resolve(h),object=0,control=0;uint32_t self=0;uint8_t type=0;
    ActorSample a={0};
    if(!p || !rd(p+0x130,&self,4) || self!=h || !rd(p+0xb4,&type,1) || type!=2 ||
       !rd(p+0xd0,&a.flags,4) || !rd(p+0xd4,&a.lifetime,4) || !rd(p+0x28e,&a.slot,2) || a.slot>=4 ||
       !rd(p+0x1c8,&object,8) || !rd(p+0x1d0,&control,8) || !rd(p+0x1d8,&a.component,8))return;
    a.actor=p;a.valid=1;object_sample(object,control,0,local,&a.object);*s=a;
}
static int sample(WorldSample *s) {
    memset(s,0,sizeof *s);unsigned char party[0x54];
    if(!rd(MAIN(0x1df5960),&s->world,8) || !pointer(s->world) || !rd(s->world+0x10,&s->flags,4) ||
       !rd(MAIN(0x1df58d0),party,sizeof party) || !rd(trace.controller+0x18,&s->session,8) ||
       !pointer(s->session) || !rd(s->session+0x78,&s->manager,8))return 0;
    for(unsigned i=0;i<4;i++) {
        memcpy(&s->handles[i],party+0xc+0x14*i,4);memcpy(s->party_flags[i],party+0x14+0x14*i,3);
        if(i<2) {
            actor_sample(s->handles[i],i==0,&s->actors[i]);
            if(trace.handles[i] && resolve(trace.handles[i]))s->old_resolved|=(uint8_t)(1u<<i);
            object_sample(trace.retained[i].object,trace.retained[i].control,trace.retained[i].id,i==0,&s->retained[i]);
        }
    }
    s->area_valid=(uint8_t)xcx_coop_observe_area(MOD_MAIN_BASE,rd,&s->area);
    return 1;
}
static int coherent(WorldSample *s){WorldSample again;return sample(s) && sample(&again) && !memcmp(s,&again,sizeof *s);}
static int owner(Cpu *c) {
    return c && c==kern_cpu() && c->thread && trace.owner==plat_thread_id() && trace.tls==c->tpidr &&
        trace.thread==(uint64_t)(uintptr_t)c->thread;
}
static void report(const char *site,const WorldSample *s) {
    trace.snapshots++;
    rt_log("native world lifecycle: ms %llu role %u site %s sample %u world %llx flags %08x controller %llx session %llx manager %llx handles %08x,%08x,%08x,%08x party %u%u%u,%u%u%u,%u%u%u,%u%u%u initial-resolved %02x area %u scene %u transition-owner %llx transition %u callback %llx phase [%s]; observation only, no recovery or settled-world claim",
        (unsigned long long)plat_now_ms(),trace.role,site,trace.snapshots,(unsigned long long)s->world,s->flags,
        (unsigned long long)trace.controller,(unsigned long long)s->session,(unsigned long long)s->manager,
        s->handles[0],s->handles[1],s->handles[2],s->handles[3],
        s->party_flags[0][0],s->party_flags[0][1],s->party_flags[0][2],s->party_flags[1][0],s->party_flags[1][1],s->party_flags[1][2],
        s->party_flags[2][0],s->party_flags[2][1],s->party_flags[2][2],s->party_flags[3][0],s->party_flags[3][1],s->party_flags[3][2],
        s->old_resolved,s->area_valid,s->area.scene_type,(unsigned long long)s->area.transition_owner,s->area.transition_active,
        (unsigned long long)s->area.callback,s->area.phase_label);
    for(unsigned i=0;i<2;i++) {
        const ActorSample *a=&s->actors[i];const ObjectSample *o=&a->object,*r=&s->retained[i];
        rt_log("native world actor: sample %u slot %u valid %u actor %llx flags %08x lifetime %08x component %llx object-valid %u object %llx control %llx id %llx manager %llx record %llx record-valid %u removed %02x initial-object-valid %u initial-object %llx initial-manager %llx initial-record %llx initial-record-valid %u initial-removed %02x initial-strong %llu; read only",
            trace.snapshots,i,a->valid,(unsigned long long)a->actor,a->flags,a->lifetime,(unsigned long long)a->component,
            o->valid,(unsigned long long)o->object,(unsigned long long)o->control,(unsigned long long)o->id,(unsigned long long)o->manager,
            (unsigned long long)o->record,o->record_valid,o->removed,r->valid,(unsigned long long)r->object,(unsigned long long)r->manager,
            (unsigned long long)r->record,r->record_valid,r->removed,(unsigned long long)r->strong);
    }
    trace.last=*s;
}
static int changed(const WorldSample *s) {
    WorldSample a=*s,b=trace.last;
    /* Reference counts are evidence, not a reason to spend the trace budget
       while unrelated network callbacks briefly borrow a live object. */
    for(unsigned i=0;i<2;i++) {
        a.actors[i].object.strong=b.actors[i].object.strong=0;
        a.retained[i].strong=b.retained[i].strong=0;
    }
    return memcmp(&a,&b,sizeof a)!=0;
}
void xcx_native_world_observe_tick(Cpu *c,uint64_t controller,unsigned role) {
    if(!enabled() || !c || c!=kern_cpu() || !c->thread || !c->tpidr || !pointer(controller) || (role!=1 && role!=2) ||
       atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return;
    WorldSample s;
    if(!trace.armed) {
        if(!xcx_native_player_flow_ready())goto done;
        trace.controller=controller;
        if(!coherent(&s) || !s.actors[0].valid || !s.actors[1].valid || !s.actors[0].object.valid || !s.actors[1].object.valid ||
           s.actors[0].slot || s.actors[1].slot!=1 || (s.actors[0].flags&(1u<<6)) || !(s.actors[1].flags&(1u<<6)))goto done;
        trace.owner=plat_thread_id();trace.tls=c->tpidr;trace.thread=(uint64_t)(uintptr_t)c->thread;trace.role=role;
        for(unsigned i=0;i<2;i++){trace.handles[i]=s.handles[i];trace.retained[i]=s.actors[i].object;}
        if(!coherent(&s))goto done;
        trace.armed=1;report("armed",&s);goto done;
    }
    if(!owner(c) || controller!=trace.controller || role!=trace.role || !trace.transition || trace.snapshots>=SNAPSHOT_LIMIT)goto done;
    uint64_t now=plat_now_ms();if(now<trace.last_ms || now-trace.last_ms<250)goto done;trace.last_ms=now;
    if(coherent(&s) && changed(&s))report("controller-after-request",&s);
done:atomic_flag_clear_explicit(&busy,memory_order_release);
}
static int event(Cpu *c,unsigned site) {
    if(!enabled() || !trace.armed || !owner(c) || site>=6 ||
       atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    WorldSample s;uint32_t request=UINT32_MAX,again=0;
    if(trace.event_count[site]>=EVENT_LIMIT || trace.snapshots>=SNAPSHOT_LIMIT || !coherent(&s))goto done;
    if(!site) {
        if(!rd(c->x[0],&request,4) || !rd(c->x[0],&again,4) || request!=again)goto done;
    } else if(site==1) {if(!(s.flags&(1u<<7)))goto done;}
    else if(site>=4) {} /* field transition entries 12ca58/12d030: caller frames only */
    else if(site==2) {if(c->x[30]!=MAIN(0xecbb4))goto done;}
    else {
        if(!trace.transition || c->x[30]!=MAIN(0x12354c) || c->x[19]!=MAIN(0x1df5960) || c->x[0]>1 ||
           (trace.ready_known && trace.ready_value==(unsigned)c->x[0]))goto done;
        trace.ready_known=1;trace.ready_value=(unsigned)c->x[0];
    }
    trace.event_count[site]++;trace.transition=1;
    /* Caller chain from the AArch64 frame records (fp -> {fp', lr}), read
       only and bounded, so the game-over/continue producer is named. */
    char frames[8*20]={0};size_t at=0;uint64_t fp=c->x[29];
    for(unsigned i=0;i<6 && at<sizeof frames-20;i++) {
        uint64_t record[2];
        if(!pointer(fp) || !rd(fp,record,sizeof record) || !record[1])break;
        at+=(size_t)snprintf(frames+at,sizeof frames-at,"%s%llx",i?",":"",
            (unsigned long long)(record[1]>=MOD_MAIN_BASE?record[1]-MOD_MAIN_BASE:record[1]));
        if(record[0]<=fp)break;fp=record[0];
    }
    rt_log("native world request: ms %llu role %u site %06x occurrence %u caller %llx frames %s argument %llx request %08x flags %08x native-ready %u; original continues",
        (unsigned long long)plat_now_ms(),trace.role,site==0?0x1231e0:site==1?0xecaf0:site==2?0xecf90:site==3?0x12354c:site==4?0x12ca58:0x12d030,trace.event_count[site],
        (unsigned long long)c->x[30],at?frames:"none",(unsigned long long)c->x[0],request,s.flags,site==3?trace.ready_value:UINT32_MAX);
    report(site==0?"request-entry":site==1?"consume-bit7":site==2?"cleanup-bit7":"native-ready-result",&s);
done:atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
}
int xcx_native_world_request_observe(Cpu *c){return event(c,0);}
/* Spectator investigation: the field transitions that queue the 1231e0
   request (12ca58 via fld_continue, 12d030); their caller frames name the
   game-over decision that runs before the queued reset. */
int xcx_native_world_transition_a_observe(Cpu *c){return event(c,4);}
int xcx_native_world_transition_b_observe(Cpu *c){return event(c,5);}
int xcx_native_world_consume_observe(Cpu *c){return event(c,1);}
int xcx_native_world_cleanup_observe(Cpu *c){return event(c,2);}
int xcx_native_world_ready_observe(Cpu *c){return event(c,3);}
