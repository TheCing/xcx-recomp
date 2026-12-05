#include "coop_native_enemy_action_observe.h"
#include "coop_native_action_drain.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
enum { PER_KIND=8, KINDS=6, OTHER=8, GATES=4 };
static atomic_flag busy=ATOMIC_FLAG_INIT;
static unsigned counts[KINDS],other_count,other_events[OTHER],gate_count,total;
static const char *gates[GATES];
static int pointer(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static uint16_t u16(const unsigned char *p){uint16_t v;memcpy(&v,p,2);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static int enabled(void){
    const char *a=cfg_get("XCX_NATIVE_ACTIONS"),*b=cfg_get("XCX_NATIVE_COMBAT"),
        *c=cfg_get("XCX_COOP_MODE"),*d=cfg_get("XCX_NATIVE_SESSION");
    return a && !strcmp(a,"basic") && b && !strcmp(b,"living") && c && !strcmp(c,"off") && d && !strcmp(d,"host");
}
static unsigned bucket(unsigned subtype,unsigned event){
    if(subtype==3)return 0;
    if(event==0x14)return 1;
    if(event==0x15)return 2;
    if(event==0x2c)return 3;
    if(event==1)return 4;
    if(event==0x6c)return 5;
    return KINDS;
}
static int exhausted(unsigned kind,unsigned event){
    if(kind<KINDS)return counts[kind]>=PER_KIND;
    if(other_count==OTHER)return 1;
    for(unsigned i=0;i<other_count;i++)if(other_events[i]==event)return 1;
    return 0;
}
static void held(const char *why,uint64_t id,uint64_t caller){
    if(gate_count==GATES)return;
    for(unsigned i=0;i<gate_count;i++)if(!strcmp(gates[i],why))return;
    gates[gate_count++]=why;
    rt_log("native enemy action observe held: ms %llu id %llx first-gate %s caller %llx; diagnostic only, original continues",
        (unsigned long long)plat_now_ms(),(unsigned long long)id,why,(unsigned long long)caller);
}
typedef struct Sample {
    XcxNativeEnemyCombatBinding enemy;
    uint64_t pool,kind,manager,strong,weak;
    uint32_t flags,target,state,selected,manager_owner;
} Sample;
static const char *sample(Cpu *c,uint64_t id,uint64_t pool,Sample *s){
    memset(s,0,sizeof *s);
    const char *why=NULL;uint64_t vt,owner,global;uint32_t handle;
    if(!xcx_native_enemies_publication_target(c,id,&s->enemy,&why))return "retained enemy identity";
    const XcxNativeEnemyCombatBinding *e=&s->enemy;
    if(e->ready || e->id!=id || !pointer(e->actor) || !pointer(e->controller) || !pointer(e->session))return "diagnostic binding shape";
    if(!pointer(pool) || !rd(MAIN(0x1dfc980),&global,8) || global!=pool ||
       !rd(pool,&vt,8) || vt!=MAIN(0x1c565f0) || !rd(pool+0x10,&owner,8) || owner!=e->controller ||
       !rd(e->controller,&vt,8) || vt!=MAIN(0x1c56bc0) ||
       !rd(e->controller+0x18,&owner,8) || owner!=e->session)return "publisher pool/controller";
    s->pool=pool;
    if(!rd(e->actor+0x130,&handle,4) || handle!=e->handle ||
       !rd(e->actor+0xd0,&s->flags,4) || !rd(e->actor+0x138,&s->target,4) ||
       !rd(e->control+8,&s->strong,8) || !rd(e->control+0x10,&s->weak,8))return "enemy actor sample";
    if(!rd(e->actor+0x1e0,&s->kind,8) || !pointer(s->kind) ||
       !rd(s->kind,&vt,8) || vt!=MAIN(0x1c2fe18) ||
       !rd(s->kind+8,&handle,4) || handle!=e->handle ||
       !rd(s->kind+0x10,&owner,8) || owner!=e->actor || !rd(s->kind+0x34,&s->state,4) ||
       !rd(s->kind+0x12b8,&s->manager,8) || !pointer(s->manager) ||
       !rd(s->manager,&vt,8) || vt!=MAIN(0x1c39510) ||
       !rd(s->manager+0x5128,&s->manager_owner,4) || s->manager_owner!=e->handle ||
       !rd(s->manager+0x512c,&s->selected,4))return "enemy kind/manager sample";
    return NULL;
}
int xcx_native_enemy_action_publish_observe(Cpu *c){
    if(!enabled() || !c || c!=kern_cpu() || !c->thread || c->x[1]!=2 ||
       !((c->x[2]==2 && c->x[4]==24) || (c->x[2]==3 && c->x[4]==16)))return 0;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    if(total==KINDS*PER_KIND+OTHER)goto done;
    unsigned char body[24]={0},again[24]={0};size_t size=(size_t)c->x[4];
    if(!rd(c->x[3],body,size))goto done;
    unsigned subtype=(unsigned)c->x[2],event=subtype==2?u16(body+8):0;
    unsigned kind=bucket(subtype,event);
    if(exhausted(kind,event))goto done;
    uint64_t id=u64(body);Sample before,after;
    const char *why=sample(c,id,c->x[0],&before);
    /* An unowned source is common and must not consume diagnostic limits. */
    if(why && !strcmp(why,"retained enemy identity"))goto done;
    if(!why)why=sample(c,id,c->x[0],&after);
    if(!why && memcmp(&before,&after,sizeof before))why="enemy publication sample changed";
    if(!why && (!rd(c->x[3],again,size) || memcmp(body,again,size)))why="publisher body changed";
    if(why){held(why,id,c->x[30]);goto done;}
    if(subtype==2&&event==0x14&&u64(body+16)==1)
        rt_native_action_drain_engagement_observed(before.enemy.controller,id);
    if(kind<KINDS)counts[kind]++;else other_events[other_count++]=event;
    total++;
    char hex[49];static const char digits[]="0123456789abcdef";
    for(size_t i=0;i<size;i++){hex[2*i]=digits[body[i]>>4];hex[2*i+1]=digits[body[i]&15];}
    hex[2*size]=0;
    rt_log("native enemy action observe: ms %llu role host actor %llx id %llx handle %08x subtype %u size %u event %x parameter %llx movement %u target %08x target-id %llx flags %08x strong %llu weak %llu kind-state %u selected %u manager-owner %08x pool %llx caller %llx body %s; coherent pre-publication diagnostic only, original continues",
        (unsigned long long)plat_now_ms(),(unsigned long long)before.enemy.actor,(unsigned long long)id,before.enemy.handle,
        subtype,(unsigned)size,event,(unsigned long long)(subtype==2?u64(body+16):0),subtype==2?u16(body+10):0,
        before.target,(unsigned long long)(subtype==3?u64(body+8):0),before.flags,
        (unsigned long long)before.strong,(unsigned long long)before.weak,before.state,before.selected,before.manager_owner,
        (unsigned long long)before.pool,(unsigned long long)c->x[30],hex);
done:atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
}
