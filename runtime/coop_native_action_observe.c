#include "coop_native_action_observe.h"
#include "coop_native_enemy_action_observe.h"
#include "coop_native_combat_runtime.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
enum { LIMIT=64, GATES=4, OTHER_EVENTS=8 };
static atomic_flag busy=ATOMIC_FLAG_INIT;
static unsigned count[2],gate_count[2];
static const char *gates[2][GATES];
static unsigned other_count[2],other_events[2][OTHER_EVENTS];
/* One coherent defeat per local/remote actor at each site, independent of the
   ordinary caps. Failed snapshots leave this diagnostic reserve available. */
static unsigned defeat_seen[2];
/* A stale cache can only discard a diagnostic. Every matching candidate still
   passes the current owner binding and the repeated snapshots below. */
static XcxNativePlayerCombatBinding cached;
static int cache_ready;
static uint64_t retry_after[2];
static int pointer(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static uint16_t u16(const unsigned char *p){uint16_t v;memcpy(&v,p,2);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static int enabled(void){
    const char *a=cfg_get("XCX_NATIVE_ACTIONS"),*b=cfg_get("XCX_NATIVE_COMBAT"),
        *c=cfg_get("XCX_COOP_MODE"),*d=cfg_get("XCX_NATIVE_SESSION");
    return a && !strcmp(a,"basic") && b && !strcmp(b,"living") && c && !strcmp(c,"off") &&
        d && (!strcmp(d,"host") || !strcmp(d,"guest"));
}
static void gate(unsigned site,const char *why,uint64_t caller){
    if(gate_count[site]==GATES)return;
    for(unsigned i=0;i<gate_count[site];i++)if(!strcmp(gates[site][i],why))return;
    gates[site][gate_count[site]++]=why;
    rt_log("native action observe held: ms %llu site %s first-gate %s caller %llx; diagnostic only, original continues",
        (unsigned long long)plat_now_ms(),site?"publish":"produce",why,(unsigned long long)caller);
}
typedef struct ActorSample {
    uint64_t actor,id,object,control,strong,weak,kind,manager;
    uint32_t handle,flags,target,state,mode,pending,selected,manager_owner;
} ActorSample;
static const char *actor_sample(const XcxNativePlayerCombatBinding *p,int local,ActorSample *s){
    memset(s,0,sizeof *s);s->actor=local?p->local_actor:p->remote_actor;
    s->handle=local?p->local_handle:p->remote_handle;s->id=local?p->local_id:p->remote_id;
    uint64_t vt,self,owner,id;uint32_t handle;
    if(!pointer(s->actor) || !rd(s->actor+0x130,&handle,4) || handle!=s->handle ||
       !rd(s->actor+0xd0,&s->flags,4) || !rd(s->actor+0x138,&s->target,4) ||
       !rd(s->actor+0x1c8,&s->object,8) || !rd(s->actor+0x1d0,&s->control,8) ||
       !pointer(s->control) || s->object!=s->control+0x20 ||
       !rd(s->control,&vt,8) || vt!=(local?MAIN(0x1c563a0):MAIN(0x1c56a38)) ||
       !rd(s->control+8,&s->strong,8) || !rd(s->control+0x10,&s->weak,8) ||
       !rd(s->object,&vt,8) || vt!=MAIN(0x1c55b88) ||
       !rd(s->object+8,&self,8) || self!=s->object ||
       !rd(s->object+0x10,&owner,8) || owner!=s->control ||
       !rd(s->object+0x20,&id,8) || id!=s->id)return "actor/holder snapshot";
    if(!rd(s->actor+0x1e0,&s->kind,8) || !pointer(s->kind) ||
       !rd(s->kind,&vt,8) || vt!=MAIN(0x1c300f8) ||
       !rd(s->kind+8,&handle,4) || handle!=s->handle ||
       !rd(s->kind+0x10,&owner,8) || owner!=s->actor ||
       !rd(s->kind+0x34,&s->state,4) || !rd(s->kind+0x139c,&s->mode,4) ||
       !rd(s->kind+0x13a0,&s->pending,4) || !rd(s->kind+0x12b8,&s->manager,8) ||
       !pointer(s->manager) || !rd(s->manager,&vt,8) || vt!=MAIN(0x1c39580) ||
       !rd(s->manager+0x5128,&s->manager_owner,4) || s->manager_owner!=s->handle ||
       !rd(s->manager+0x512c,&s->selected,4))return "kind/manager snapshot";
    return NULL;
}
static int pool_sample(uint64_t pool,uint64_t controller,uint64_t *global){
    uint64_t vt,back;
    return pointer(pool) && pointer(controller) && rd(MAIN(0x1dfc980),global,8) && *global==pool &&
        rd(pool,&vt,8) && vt==MAIN(0x1c565f0) && rd(pool+0x10,&back,8) && back==controller &&
        rd(controller,&vt,8) && vt==MAIN(0x1c56bc0);
}
static int same_binding(const XcxNativePlayerCombatBinding *a,const XcxNativePlayerCombatBinding *b){
    return a->controller==b->controller && a->session==b->session && a->local_id==b->local_id &&
        a->remote_id==b->remote_id && a->local_actor==b->local_actor && a->remote_actor==b->remote_actor &&
        a->local_handle==b->local_handle && a->remote_handle==b->remote_handle && a->role==b->role;
}
static int exhausted(unsigned site,unsigned event,unsigned subtype){
    if(event==0x2f && subtype!=3)return defeat_seen[site]==3;
    if(event==0x2c || subtype==3)return count[site]==LIMIT;
    if(other_count[site]==OTHER_EVENTS)return 1;
    for(unsigned i=0;i<other_count[site];i++)if(other_events[site][i]==event)return 1;
    return 0;
}
/* V217 diagnostic (registry section 11, open question: does a ridden Skell
   publish action records under its own network id, which the drains would
   drop unseen?). Tally of every category-2 subtype-2/3 record the original
   publisher (0x456bd8) is handed, whatever its source: subtype, event (for
   subtype 2) and the source id. It uses the body the observer below has
   already read (no memory read of its own). Logged at most every 10 s while
   records arrive, 120 lines; the observer itself logs only the two players'
   records, each event once. */
static void publish_tally(unsigned subtype,const unsigned char *body){
    static struct { uint64_t id; uint16_t event; uint8_t subtype; unsigned n; } rows[40];
    static unsigned used,overflow,reports;static uint64_t since;
    if(reports>=120)return;
    uint64_t id=u64(body);unsigned event=subtype==2?u16(body+8):0;
    unsigned i=0;
    while(i<used && !(rows[i].id==id && rows[i].event==event && rows[i].subtype==subtype))i++;
    if(i<used)rows[i].n++;
    else if(used<sizeof rows/sizeof rows[0]){
        rows[used].id=id;rows[used].event=(uint16_t)event;rows[used].subtype=(uint8_t)subtype;rows[used].n=1;used++;
    }else overflow++;
    uint64_t now=plat_now_ms();
    if(!since)since=now;
    if(now-since>=10000){
        char text[1500];size_t at=0;text[0]=0;
        for(unsigned k=0;k<used && at<sizeof text-48;k++)
            at+=(size_t)snprintf(text+at,sizeof text-at," %u/%x@%llx x%u",rows[k].subtype,rows[k].event,
                (unsigned long long)rows[k].id,rows[k].n);
        rt_log("native action publish tally: last 10 s, every source (subtype/event@source-id xcount):%s other %u",text,overflow);
        used=0;overflow=0;since=now;reports++;
    }
}
static int observe(Cpu *c,unsigned site){
    if(!enabled() || !c || c!=kern_cpu() || !c->thread)return 0;
    unsigned subtype=0;size_t size=0;
    if(site){
        if(c->x[1]!=2 || !((c->x[2]==2 && c->x[4]==24) || (c->x[2]==3 && c->x[4]==16)))return 0;
        subtype=(unsigned)c->x[2];size=(size_t)c->x[4];
    }
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    if(count[site]==LIMIT && other_count[site]==OTHER_EVENTS && defeat_seen[site]==3)goto done;
    unsigned char body[24]={0},repeat[24]={0};uint64_t global=0,after_global=0;
    uint64_t source=c->x[0],parameter=c->x[2],target_id=0;unsigned event=(uint32_t)c->x[1],movement=0;
    int body_read=0;
    if(site && cache_ready){
        if(!pool_sample(c->x[0],cached.controller,&global) || !rd(c->x[3],body,size))goto done;
        body_read=1;source=u64(body);
        publish_tally(subtype,body);
        if(source!=cached.local_id && source!=cached.remote_id)goto done;
        event=subtype==2?u16(body+8):0;
        if(exhausted(site,event,subtype))goto done;
    }else if(!site){
        if(exhausted(site,event,0) || (cache_ready && source!=cached.local_actor && source!=cached.remote_actor))goto done;
    }
    uint64_t now=plat_now_ms();
    if(now<retry_after[site])goto done;
    XcxNativePlayerCombatBinding p={0},again={0};const char *why=NULL;
    if(!xcx_native_player_flow_combat_inspect(c,&p,&why)){
        retry_after[site]=now+250;
        gate(site,why?why:"owned player binding",c->x[30]);goto done;
    }
    if((p.role!=1 && p.role!=2) || strcmp(cfg_get("XCX_NATIVE_SESSION"),p.role==1?"host":"guest")){
        gate(site,"configured role mismatch",c->x[30]);goto done;
    }
    cached=p;cache_ready=1;retry_after[site]=0;
    int local;
    if(site){
        if(!pool_sample(c->x[0],p.controller,&global)){gate(site,"publisher pool/controller",c->x[30]);goto done;}
        if(!body_read && !rd(c->x[3],body,size)){gate(site,"publisher body read",c->x[30]);goto done;}
        if(!body_read)publish_tally(subtype,body);
        source=u64(body);
        if(source!=p.local_id && source!=p.remote_id)goto done;
        local=source==p.local_id;
        if(subtype==2){event=u16(body+8);movement=u16(body+10);parameter=u64(body+16);}
        else{event=0;parameter=0;target_id=u64(body+8);}
    }else{
        if(source!=p.local_actor && source!=p.remote_actor)goto done;
        local=source==p.local_actor;
    }
    int other=event!=0x2c && !(site && subtype==3);
    int defeat=event==0x2f && !(site && subtype==3);
    if(defeat){
        if(defeat_seen[site]&(1u<<local))goto done;
    }else if(other){
        if(other_count[site]==OTHER_EVENTS)goto done;
        for(unsigned i=0;i<other_count[site];i++)if(other_events[site][i]==event)goto done;
        other_events[site][other_count[site]++]=event;
    }else if(count[site]==LIMIT)goto done;
    ActorSample before,after;why=actor_sample(&p,local,&before);
    if(!why){
        const char *second_why=NULL;
        if(!xcx_native_player_flow_combat_inspect(c,&again,&second_why))why=second_why?second_why:"owned binding changed";
        else if(!same_binding(&p,&again))why="owned binding changed";
    }
    if(!why)why=actor_sample(&again,local,&after);
    if(!why && memcmp(&before,&after,sizeof before))why="actor snapshot changed";
    if(!why && site && (!pool_sample(c->x[0],p.controller,&after_global) || global!=after_global ||
        !rd(c->x[3],repeat,size) || memcmp(body,repeat,size)))why="publisher snapshot changed";
    if(defeat){
        if(why){gate(site,why,c->x[30]);goto done;}
        defeat_seen[site]|=1u<<local;
    }
    if(!other)count[site]++;
    rt_log("native action observe: ms %llu site %s role %u source %s actor %llx id %llx handle %08x subtype %u size %u event %x index %llu movement %u target %08x target-id %llx flags %08x strong %llu weak %llu kind-state %u mode %u pending %u selected %u manager-owner %08x pool %llx caller %llx status %s; diagnostic only, original continues",
        (unsigned long long)plat_now_ms(),site?"publish":"produce",p.role,local?"local":"remote",
        (unsigned long long)before.actor,(unsigned long long)before.id,before.handle,subtype,(unsigned)size,event,
        (unsigned long long)parameter,movement,before.target,(unsigned long long)target_id,before.flags,
        (unsigned long long)before.strong,(unsigned long long)before.weak,before.state,before.mode,before.pending,
        before.selected,before.manager_owner,(unsigned long long)(site?c->x[0]:0),(unsigned long long)c->x[30],why?why:"coherent");
done:atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
}
int xcx_native_action_produce_observe(Cpu *c){return observe(c,0);}
int xcx_native_action_publish_observe(Cpu *c){
    (void)xcx_native_enemy_action_publish_observe(c);
    return observe(c,1);
}
