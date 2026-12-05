#include "coop_native_enemy_damage_observe.h"
#include "coop_native_enemy_action_observe.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
enum { TRACES=16, GATES=4 };
static atomic_flag busy=ATOMIC_FLAG_INIT;
static unsigned traces,gate_count;
static const char *gates[GATES];
static int pointer(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static int enabled(void){
    const char *a=cfg_get("XCX_NATIVE_ACTIONS"),*b=cfg_get("XCX_NATIVE_COMBAT"),
        *c=cfg_get("XCX_COOP_MODE"),*d=cfg_get("XCX_NATIVE_SESSION");
    return a && !strcmp(a,"basic") && b && !strcmp(b,"living") &&
        c && !strcmp(c,"off") && d && !strcmp(d,"host");
}
typedef struct Sample {
    XcxNativePlayerCombatBinding players;
    XcxNativeEnemyCombatBinding enemy;
    uint64_t pool,battle;
    uint32_t source_flags,target_flags;
    int32_t hp,max_hp;
    unsigned char battle_header[24];
} Sample;
static const char *sample(Cpu *c,uint64_t source,uint64_t target,uint64_t pool,Sample *s){
    memset(s,0,sizeof *s);
    if(!xcx_native_player_flow_combat_inspect(c,&s->players,NULL) || s->players.role!=1 ||
       s->players.remote_id!=target || (target>>48)!=2 ||
       !xcx_native_enemies_publication_target(c,source,&s->enemy,NULL) || s->enemy.ready ||
       s->enemy.id!=source || (source>>48)!=1 ||
       s->enemy.controller!=s->players.controller || s->enemy.session!=s->players.session)
        return "owned identity";
    const XcxNativePlayerCombatBinding *p=&s->players;
    const XcxNativeEnemyCombatBinding *e=&s->enemy;
    uint64_t global,vt,owner;uint32_t handle;uint8_t type;
    if(!pointer(pool) || !pointer(p->controller) || !pointer(p->session) ||
       !rd(MAIN(0x1dfc980),&global,8) || global!=pool ||
       !rd(pool,&vt,8) || vt!=MAIN(0x1c565f0) ||
       !rd(pool+0x10,&owner,8) || owner!=p->controller ||
       !rd(p->controller,&vt,8) || vt!=MAIN(0x1c56bc0) ||
       !rd(p->controller+0x18,&owner,8) || owner!=p->session)return "publisher pool/controller";
    s->pool=pool;
    if(!pointer(e->actor) || !rd(e->actor+0x130,&handle,4) || handle!=e->handle ||
       !rd(e->actor+0xb4,&type,1) || type!=5 ||
       !rd(e->actor+0xd0,&s->source_flags,4) || (s->source_flags&0x10040))return "source enemy role/generation";
    if(!pointer(p->remote_actor) || !rd(p->remote_actor+0x130,&handle,4) || handle!=p->remote_handle ||
       !rd(p->remote_actor+0xb4,&type,1) || type!=2 ||
       !rd(p->remote_actor+0xd0,&s->target_flags,4) || !(s->target_flags&0x40) ||
       (s->target_flags&0x10000))return "target player role/generation";
    if(!rd(p->remote_actor+0x200,&s->battle,8) || !pointer(s->battle) ||
       !rd(s->battle,s->battle_header,sizeof s->battle_header) ||
       u64(s->battle_header)!=MAIN(0x1c32150) || u32(s->battle_header+8)!=p->remote_handle ||
       u64(s->battle_header+16)!=p->remote_actor || !rd(s->battle+0x250,&s->hp,4) ||
       !rd(s->battle+0x254,&s->max_hp,4) || s->hp<0 || s->max_hp<=0 || s->hp>s->max_hp)
        return "target battle ownership";
    return NULL;
}
static void held(const char *why,uint64_t source,uint64_t target){
    if(gate_count==GATES)return;
    for(unsigned i=0;i<gate_count;i++)if(!strcmp(gates[i],why))return;
    gates[gate_count++]=why;
    rt_log("native enemy directed damage observe held: ms %llu source-id %llx target-id %llx first-gate %s; diagnostic only, original continues",
        (unsigned long long)plat_now_ms(),(unsigned long long)source,(unsigned long long)target,why);
}
int xcx_native_enemy_damage_publish_observe(Cpu *c){
    if(!enabled() || !c || c!=kern_cpu() || !c->thread || c->x[1]!=2 || c->x[2]!=2 ||
       c->x[3]!=6 || c->x[5]!=40 || c->x[6] || c->x[30]!=MAIN(0x77848))return 0;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    if(traces==TRACES)goto done;
    unsigned char body[40],again[40];
    if(!rd(c->x[4],body,sizeof body))goto done;
    uint64_t target=u64(body),source=u64(body+8);Sample before,after;
    const char *why=sample(c,source,target,c->x[0],&before);
    /* No arbitrary IDs consume the log budget. The ready=0 enemy getter is
       diagnostic identity only and is never used to authorize this request. */
    if(why && !strcmp(why,"owned identity"))goto done;
    if(!why)why=sample(c,source,target,c->x[0],&after);
    if(!why && memcmp(&before,&after,sizeof before))why="owned publication sample changed";
    if(!why && (!rd(c->x[4],again,sizeof again) || memcmp(body,again,sizeof body)))why="publisher body changed";
    if(why){held(why,source,target);goto done;}
    char hex[81];static const char digits[]="0123456789abcdef";
    for(unsigned i=0;i<sizeof body;i++){hex[2*i]=digits[body[i]>>4];hex[2*i+1]=digits[body[i]&15];}
    hex[80]=0;traces++;
    rt_log("native enemy directed damage observe: ms %llu trace %u peer 2 source-id %llx target-id %llx source-handle %08x target-handle %08x amount %u control %08x target-hp %d target-max-hp %d source-flags %08x target-flags %08x pool %llx controller %llx session %llx caller %llx body %s; coherent pre-publication only, no transport or damage receipt",
        (unsigned long long)plat_now_ms(),traces,(unsigned long long)source,(unsigned long long)target,
        before.enemy.handle,before.players.remote_handle,u32(body+28),u32(body+32),before.hp,before.max_hp,
        before.source_flags,before.target_flags,(unsigned long long)before.pool,
        (unsigned long long)before.players.controller,(unsigned long long)before.players.session,
        (unsigned long long)c->x[30],hex);
done:atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
}
