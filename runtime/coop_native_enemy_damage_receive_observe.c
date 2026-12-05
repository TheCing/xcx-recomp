#include "coop_native_enemy_damage_receive_observe.h"
#include "coop_native_combat_runtime.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
enum { TRACES=64,GATES=4,TICK_ATTEMPTS=2048,TICK_MS=100 };
typedef struct Sample {
    XcxNativePlayerCombatBinding players;
    XcxNativeEnemyCombatBinding enemy;
    uint64_t battle,counter;
    uint32_t source_flags,target_flags;
    int32_t hp,max_hp;
} Sample;
static atomic_flag busy=ATOMIC_FLAG_INIT;
static unsigned jobs,hp_logs,gates,attempts,observed,stopped;
static const char *gate_names[GATES];
static Sample retained;
static uint64_t last_ms;
static int enabled(void){
    const char *a=cfg_get("XCX_NATIVE_ENEMY_DAMAGE"),*b=cfg_get("XCX_NATIVE_COMBAT"),
        *c=cfg_get("XCX_NATIVE_SESSION"),*d=cfg_get("XCX_COOP_MODE");
    return a&&!strcmp(a,"living")&&b&&!strcmp(b,"living")&&c&&!strcmp(c,"guest")&&d&&!strcmp(d,"off");
}
static int ptr(uint64_t p){return p>=0x10000&&p<RT_ADDRESS_LIMIT-0x10000&&!(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000&&p<RT_ADDRESS_LIMIT&&n<=RT_ADDRESS_LIMIT-p&&plat_mem_read(p,v,n);}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static uint64_t resolve(uint32_t h){
    uint8_t ready;uint32_t generation;uint64_t p;
    if(!(h&0x7ffffu)||!rd(MAIN(0x1df58c0),&ready,1)||!(ready&1))return 0;
    uint64_t at=MAIN(0x1dc1868)+(uint64_t)((h>>19)&0xfff)*24+(h&0x80000000u?0x1a028:0);
    return rd(at+0x20,&generation,4)&&generation==(h&0x7ffffu)&&rd(at+0x10,&p,8)&&ptr(p)?p:0;
}
static int same_identity(const Sample *a,const Sample *b){
    return !memcmp(&a->players,&b->players,sizeof a->players)&&a->enemy.controller==b->enemy.controller&&
        a->enemy.session==b->enemy.session&&a->enemy.id==b->enemy.id&&a->enemy.object==b->enemy.object&&
        a->enemy.control==b->enemy.control&&a->enemy.actor==b->enemy.actor&&a->enemy.battle==b->enemy.battle&&
        a->enemy.handle==b->enemy.handle&&a->battle==b->battle&&a->max_hp==b->max_hp;
}
static const char *sample(Cpu *c,Sample *s){
    memset(s,0,sizeof *s);uint32_t h;uint8_t type;unsigned char header[24];
    if(!c||c!=kern_cpu()||!c->thread||!xcx_native_player_flow_combat_inspect(c,&s->players,NULL)||
       s->players.role!=2||!xcx_native_enemy_receive_combat_binding(c,&s->enemy)||!s->enemy.ready||
       s->enemy.controller!=s->players.controller||s->enemy.session!=s->players.session||
       (s->enemy.id>>48)!=1||(s->players.local_id>>48)!=2)return "current guest/enemy binding";
    uint64_t source=s->enemy.actor,target=s->players.local_actor;
    if(!ptr(source)||resolve(s->enemy.handle)!=source||!rd(source+0x130,&h,4)||h!=s->enemy.handle||
       !rd(source+0xb4,&type,1)||type!=5||!rd(source+0xd0,&s->source_flags,4)||
       !(s->source_flags&0x40)||(s->source_flags&0x10000))return "current remote enemy generation/role";
    if(!ptr(target)||source==target||resolve(s->players.local_handle)!=target||
       !rd(target+0x130,&h,4)||h!=s->players.local_handle||!rd(target+0xb4,&type,1)||type!=2||
       !rd(target+0xd0,&s->target_flags,4)||(s->target_flags&0x10040))return "current local human generation/role";
    if(!rd(target+0x200,&s->battle,8)||!ptr(s->battle)||!rd(s->battle,header,sizeof header)||
       u64(header)!=MAIN(0x1c32150)||u32(header+8)!=s->players.local_handle||u64(header+16)!=target||
       !rd(s->battle+0x250,&s->hp,4)||!rd(s->battle+0x254,&s->max_hp,4)||
       !rd(s->battle+0x258,&s->counter,8)||s->hp<0||s->max_hp<=0||s->hp>s->max_hp)
        return "current human battle/HP";
    return NULL;
}
static void held(const char *why){
    if(gates==GATES)return;
    for(unsigned i=0;i<gates;i++)if(!strcmp(gate_names[i],why))return;
    gate_names[gates++]=why;
    rt_log("native enemy received damage observe held: ms %llu first-gate %s; read-only diagnostic, original continues",
        (unsigned long long)plat_now_ms(),why);
}
void rt_native_enemy_damage_observe_job(uint64_t manager,uint64_t job,uint64_t sp,uint64_t fp){
    if(!enabled()||jobs==TRACES||stopped)return;
    Cpu *c=kern_cpu();
    if(!c||!c->thread||c->x[0]!=manager||c->x[1]!=job)return;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return;
    uint64_t caller,again_caller,current,vt;unsigned char raw[0x50],again[0x50];Sample a,b;
    if(!ptr(sp)||(sp&15)||fp!=sp+0x60||!rd(sp+0x68,&caller,8)||caller!=MAIN(0x4415d8)||
       !ptr(job)||!rd(job,raw,sizeof raw)||u64(raw)!=MAIN(0x1c26080)||
       !u32(raw+0x30)||u32(raw+0x30)>INT32_MAX||
       (u32(raw+0x34)!=0x01000001u&&u32(raw+0x34)!=0x01000005u))goto done;
    const char *why=sample(c,&a);
    if(why){held(why);goto done;}
    if(u32(raw+0x10)!=a.players.local_handle||u32(raw+0x14)!=a.enemy.handle)goto done;
    if(!ptr(manager)||!rd(MAIN(0x1f8fb30),&current,8)||current!=manager||
       !rd(manager,&vt,8)||vt!=MAIN(0x1c25ee8)){held("native queue manager");goto done;}
    for(unsigned i=0;i<3;i++)if((u32(raw+0x20+4*i)&0x7f800000u)==0x7f800000u)goto done;
    why=sample(c,&b);
    if(why||memcmp(&a,&b,sizeof a)||!rd(job,again,sizeof again)||memcmp(raw,again,sizeof raw)||
       !rd(sp+0x68,&again_caller,8)||caller!=again_caller||
       !rd(MAIN(0x1f8fb30),&current,8)||current!=manager){held(why?why:"received job snapshot changed");goto done;}
    if(observed&&!same_identity(&retained,&a)){held("retained observation identity changed");stopped=1;goto done;}
    if(!observed){retained=a;observed=1;last_ms=plat_now_ms();}
    jobs++;
    rt_log("native enemy received damage job: ms %llu trace %u caller %llx manager %llx job %llx source-id %llx target-id %llx source-handle %08x target-handle %08x amount %d control %08x position-bits %08x,%08x,%08x hp-before %d max-hp %d counter %llu; before original enqueue, no damage receipt",
        (unsigned long long)plat_now_ms(),jobs,(unsigned long long)caller,(unsigned long long)manager,
        (unsigned long long)job,(unsigned long long)a.enemy.id,(unsigned long long)a.players.local_id,
        a.enemy.handle,a.players.local_handle,(int32_t)u32(raw+0x30),u32(raw+0x34),
        u32(raw+0x20),u32(raw+0x24),u32(raw+0x28),a.hp,a.max_hp,(unsigned long long)a.counter);
done:atomic_flag_clear_explicit(&busy,memory_order_release);
}
void rt_native_enemy_damage_observe_tick(Cpu *c){
    if(!enabled()||!observed||stopped||hp_logs==TRACES||attempts==TICK_ATTEMPTS||!c||c!=kern_cpu()||!c->thread)return;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return;
    uint64_t now=plat_now_ms();Sample a,b;
    if(now<last_ms){held("observation clock rollback");stopped=1;goto done;}
    if(now-last_ms<TICK_MS)goto done;
    last_ms=now;attempts++;
    const char *why=sample(c,&a);
    if(!why)why=sample(c,&b);
    if(why||memcmp(&a,&b,sizeof a)){held(why?why:"later HP snapshot changed");goto done;}
    if(!same_identity(&retained,&a)){held("later HP identity changed");stopped=1;goto done;}
    if(a.hp==retained.hp&&a.counter==retained.counter)goto done;
    hp_logs++;
    rt_log("native enemy received damage later HP: ms %llu trace %u observed-jobs %u source-id %llx target-id %llx target-handle %08x hp-previous %d hp-now %d max-hp %d counter-previous %llu counter-now %llu; coherent current native state after enqueue observations, no single-job attribution",
        (unsigned long long)now,hp_logs,jobs,(unsigned long long)a.enemy.id,(unsigned long long)a.players.local_id,
        a.players.local_handle,retained.hp,a.hp,a.max_hp,(unsigned long long)retained.counter,(unsigned long long)a.counter);
    retained=a;
done:atomic_flag_clear_explicit(&busy,memory_order_release);
}
