#include "coop_native_enemy_attack_observe.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
enum { LIMIT=8, GATES=4 };
static atomic_flag busy=ATOMIC_FLAG_INIT;
static unsigned counts[2],gate_count;
static const char *gates[GATES];
static int pointer(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static int enabled(void){
    const char *a=cfg_get("XCX_NATIVE_ACTIONS"),*b=cfg_get("XCX_NATIVE_COMBAT"),
        *c=cfg_get("XCX_COOP_MODE"),*d=cfg_get("XCX_NATIVE_SESSION");
    return a && !strcmp(a,"basic") && b && !strcmp(b,"living") && c && !strcmp(c,"off") && d && !strcmp(d,"host");
}
typedef struct Sample {
    XcxNativeEnemyCombatBinding enemy;
    unsigned char pool[0x5a8],ai[0x54];
    uint64_t kind,manager,strong,weak,gate_route[8];
    uint32_t flags,target,state,selected,gate_valid;
    uint16_t reserve_tag;
    uint8_t pool_ready;
} Sample;
/* Native4d3f0/49a98 owner pool: exact active/free partition, no allocation. */
static int pool_owned(const unsigned char *p,uint64_t ai){
    if(u64(p)!=MAIN(0x1c251b8)||u64(p+8)!=MAIN(0x1c25210)||u64(p+16)!=MAIN(0x1c25258))return 0;
    unsigned active=u32(p+0x5a0),free=u32(p+0x59c);
    if(active>82||free>82||active+free!=82||p[0x20])return 0;
    unsigned char seen[83]={0};unsigned at=p[0x21],previous=0,count=0,matches=0;
    while(at){
        if(at>82||seen[at]||count>=active)return 0;
        seen[at]=1;const unsigned char *node=p+0x18+16*at;
        if(node[8]!=at||node[10]!=previous||!pointer(u64(node)))return 0;
        matches+=u64(node)==ai;previous=at;at=node[9];count++;
    }
    if(count!=active||previous!=p[0x22]||matches!=1)return 0;
    for(unsigned i=0;i<free;i++){at=p[0x549+i];if(!at||at>82||seen[at])return 0;seen[at]=1;}
    for(unsigned i=1;i<=82;i++)if(!seen[i])return 0;
    return 1;
}
/*46014c/4de23c/45e710/3bcd08 pointer route only. The native result is
  observed separately; these optional raw fields neither grant authority nor
  call the backend virtual method. A valid mask distinguishes unread zeros. */
static void gate_inputs(Sample *s){
    static const uint32_t offsets[]={0x78,0xcf0,0x18,0x58,0x18,0,0x20};
    uint64_t next;
    if(!rd(MAIN(0x1e0cc48),&next,8))return;
    s->gate_route[0]=next;s->gate_valid=1;
    for(unsigned i=0;i<7;i++){
        if(!pointer(next)||!rd(next+offsets[i],&next,8))return;
        s->gate_route[i+1]=next;s->gate_valid|=1u<<(i+1);
    }
}
static const char *sample(Cpu *c,uint64_t ai,uint64_t actor,Sample *s){
    memset(s,0,sizeof *s);uint64_t vt,owner;uint32_t handle;const char *why=NULL;
    if(!pointer(ai)||!rd(ai,s->ai,sizeof s->ai)||u64(s->ai)!=MAIN(0x1c25288))return "AI owner header";
    handle=u32(s->ai+8);
    if(!xcx_native_enemies_combat_target(c,handle,&s->enemy,&why))return "retained enemy identity";
    const XcxNativeEnemyCombatBinding *e=&s->enemy;
    if(e->ready||e->handle!=handle||!pointer(e->actor)|| (actor && actor!=e->actor) ||
       u64(s->ai+0x48)!=ai)return "AI context or actor binding";
    if(!rd(MAIN(0x1dfc430),&s->pool_ready,1)||!(s->pool_ready&1)||
       !rd(MAIN(0x1dfb610),s->pool,sizeof s->pool)||!pool_owned(s->pool,ai))return "AI active owner pool";
    if(!rd(e->actor+0x130,&handle,4)||handle!=e->handle||
       !rd(e->actor+0xd0,&s->flags,4)||(s->flags&((1u<<6)|(1u<<16)))||
       !rd(e->actor+0x138,&s->target,4)||!rd(e->control+8,&s->strong,8)||
       !rd(e->control+0x10,&s->weak,8)||!rd(ai+0x2b4,&s->reserve_tag,2))return "enemy actor sample";
    if(!rd(e->actor+0x1e0,&s->kind,8)||!pointer(s->kind)||
       !rd(s->kind,&vt,8)||vt!=MAIN(0x1c2fe18)||!rd(s->kind+8,&handle,4)||handle!=e->handle||
       !rd(s->kind+0x10,&owner,8)||owner!=e->actor||!rd(s->kind+0x34,&s->state,4)||
       !rd(s->kind+0x12b8,&s->manager,8)||!pointer(s->manager)||
       !rd(s->manager,&vt,8)||vt!=MAIN(0x1c39510)||!rd(s->manager+0x5128,&handle,4)||handle!=e->handle||
       !rd(s->manager+0x512c,&s->selected,4))return "enemy kind or action manager";
    gate_inputs(s);return NULL;
}
static void held(unsigned site,const char *why){
    if(gate_count==GATES)return;
    for(unsigned i=0;i<gate_count;i++)if(!strcmp(gates[i],why))return;
    gates[gate_count++]=why;
    rt_log("native enemy attack observe held: site %s first-gate %s; diagnostic only, original continues",
        site?"reserve-result":"request-local",why);
}
static int observe(Cpu *c,unsigned site){
    if(!enabled()||!c||c!=kern_cpu()||!c->thread)return 0;
    if((!site&&c->x[30]!=MAIN(0x3c7890))||(site&&(c->x[30]!=MAIN(0x4dffc)||c->x[0]>1)))return 0;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    if(counts[site]==LIMIT)goto done;
    uint64_t ai=c->x[20],actor=site?0:c->x[0];
    if(!site&&(!pointer(ai)||!rd(ai+8,&ai,8)))goto done;
    Sample a,b;const char *why=sample(c,ai,actor,&a);
    /* Ordinary AI owners are common; only the retained enemy consumes gates. */
    if(why&&(!strcmp(why,"retained enemy identity")||!strcmp(why,"AI owner header")))goto done;
    if(!why)why=sample(c,ai,actor,&b);
    if(!why&&memcmp(&a,&b,sizeof a))why="enemy attack sample changed";
    if(why){held(site,why);goto done;}
    counts[site]++;
    rt_log("native enemy attack observe: ms %llu site %s trace %u actor %llx id %llx handle %08x ai %llx type-ai %u script %u reserve %u,%u,%u,%u tag %u context-mode %u request-index %d native-session-kind2 %u previous-reserve %u flags %08x target %08x kind-state %u selected %u strong %llu weak %llu gate-valid %02x gate-route %llx,%llx,%llx,%llx,%llx,%llx,%llx,%llx; diagnostic only, original continues",
        (unsigned long long)plat_now_ms(),site?"reserve-result":"request-local",counts[site],
        (unsigned long long)a.enemy.actor,(unsigned long long)a.enemy.id,a.enemy.handle,(unsigned long long)ai,
        u32(a.ai+0xc),u32(a.ai+0x10),u32(a.ai+0x14),u32(a.ai+0x18),u32(a.ai+0x1c),u32(a.ai+0x20),a.reserve_tag,
        u32(a.ai+0x50),site?-1:(int32_t)c->x[19],site?(unsigned)c->x[0]:UINT32_MAX,site?(unsigned)c->x[24]:UINT32_MAX,
        a.flags,a.target,a.state,a.selected,(unsigned long long)a.strong,(unsigned long long)a.weak,a.gate_valid,
        (unsigned long long)a.gate_route[0],(unsigned long long)a.gate_route[1],(unsigned long long)a.gate_route[2],
        (unsigned long long)a.gate_route[3],(unsigned long long)a.gate_route[4],(unsigned long long)a.gate_route[5],
        (unsigned long long)a.gate_route[6],(unsigned long long)a.gate_route[7]);
done:atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
}
int xcx_native_enemy_attack_request_observe(Cpu *c){return observe(c,0);}
int xcx_native_enemy_attack_reserve_observe(Cpu *c){return observe(c,1);}
