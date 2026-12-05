#include "coop_native_combat_counter_owner.h"
#include "coop_native_enemy_floor.h"
#include "coop_local_backend.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include "coop_native_enemy_spec.h"
#include <string.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
static int ptr(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static int held(const char **why,const char *s){if(why)*why=s;return 0;}
static int config(const char *key,const char *value){const char *p=cfg_get(key);return p&&!strcmp(p,value);}
static uint64_t resolve(uint32_t h){
    uint8_t ready;uint32_t generation;uint64_t actor;
    if(!(h&0x7ffffu)||!rd(MAIN(0x1df58c0),&ready,1)||!(ready&1))return 0;
    uint64_t at=MAIN(0x1dc1868)+(uint64_t)((h>>19)&0xfff)*24+(h&0x80000000u?0x1a028:0);
    return rd(at+0x20,&generation,4)&&generation==(h&0x7ffffu)&&rd(at+0x10,&actor,8)&&ptr(actor)?actor:0;
}
static int header(uint64_t p,uint64_t vt,uint32_t h,uint64_t actor,int cached_null,uint64_t *cached){
    unsigned char bytes[24];
    if(!ptr(p)||!rd(p,bytes,sizeof bytes)||u64(bytes)!=vt||u32(bytes+8)!=h)return 0;
    uint64_t owner=u64(bytes+16);if(owner!=actor&&!(cached_null&&!owner))return 0;
    if(cached)*cached=owner;return 1;
}
static int subject(uint64_t p,uint32_t h,uint64_t id,int enemy,int remote,XcxNativeCombatCounterActor *s){
    uint8_t type;uint32_t self;
    s->actor=p;s->handle=h;s->id=id;
    if(!ptr(p)||resolve(h)!=p||!rd(p+0x130,&self,4)||self!=h||
       !rd(p+0xb4,&type,1)||type!=(enemy?5:2)||!rd(p+0xd0,&s->flags,4)||
       !!(s->flags&0x40)!=remote||(s->flags&0x10000)||
       !rd(p+0xd6,&s->cleanup,1)||(s->cleanup&6)||
       !rd(p+0x1d8,&s->component,8)||!header(s->component,MAIN(0x1c33958),h,p,0,NULL)||
       !rd(s->component+0x60,&s->enabled,1)||s->enabled>1||(!enemy&&!s->enabled)||
       !rd(s->component+0x20,&s->gate,1)||s->gate||
       !rd(p+0x200,&s->battle,8)||!header(s->battle,enemy?MAIN(0x1c31748):MAIN(0x1c32150),h,p,enemy,&s->battle_actor)||
       !rd(s->battle+0x250,&s->hp,4)||!rd(s->battle+0x254,&s->max_hp,4)||
       s->hp<=0||s->max_hp<=0||s->hp>s->max_hp||
       !rd(p+0x2c0,&s->counter,4)||!rd(p+0x2c4,&s->changed,4))return 0;
    return 1;
}
static int once(Cpu *c,const XcxNativeCombatContext *ctx,const XcxNativeCombatCounterFrame *f,
    XcxNativeCombatCounterOwnerSample *s,const char **why){
    memset(s,0,sizeof *s);XcxLocalBackendStatus status={0};const char *binding_why=NULL;
    if(!c||c!=kern_cpu()||!c->thread||!xcx_native_player_flow_combat_inspect(c,&s->players,&binding_why))
        return held(why,binding_why?binding_why:"counter player owner Cpu");
    unsigned role=s->players.role;s->recipient=role==2;s->fresh=!ctx->retained_queue;
    if(ctx->sender_peer!=1||ctx->local_peer!=role||
       !((role==1&&ctx->phase==XCX_NATIVE_COMBAT_SEND)||
         (role==2&&(ctx->phase==XCX_NATIVE_COMBAT_RECEIVE||ctx->phase==XCX_NATIVE_COMBAT_PRE_DISPATCH)))||
       !config("XCX_NATIVE_SESSION",role==1?"host":"guest"))return held(why,"counter direction/phase");
    if(!s->players.local_id||!s->players.remote_id||
       (s->players.local_id>>48)!=role||(s->players.remote_id>>48)!=3-role||
       !(role==1?xcx_native_enemies_combat_binding(c,&s->enemy):xcx_native_enemy_receive_combat_binding(c,&s->enemy))||
       !s->enemy.ready||s->enemy.controller!=s->players.controller||s->enemy.session!=s->players.session||
       (s->enemy.id>>48)!=1||s->enemy.max_hp!=xcx_native_enemy_spec_max_hp()||s->enemy.hp<xcx_native_enemy_hp_floor()||s->enemy.hp>s->enemy.max_hp)
        return held(why,"counter retained living bindings");
    if(!xcx_local_backend_status(&status)||status.faulted||status.retired||status.owner_thread!=plat_thread_id()||
       status.control.close_requested||status.control.detached||status.control.provider.local_peer!=role||
       status.control.provider.remote_peer!=3-role||!ptr(status.backend.object)||!ptr(status.backend.control)||
       !ptr(status.peer.object)||!ptr(status.peer.control)||!rd(status.peer.object+0x40,&s->child,8)||
       !rd(status.peer.object+0x48,&s->child_control,8)||!ptr(s->child)||!ptr(s->child_control)||
       s->child==s->child_control||s->child!=ctx->child||s->child_control!=ctx->child_control)
        return held(why,"counter backend child owner");
    s->backend=status.backend.object;s->backend_control=status.backend.control;s->peer=status.peer.object;
    s->peer_control=status.peer.control;s->owner=status.owner_thread;
    unsigned local=role-1,remote=2-role;
    if(!subject(s->players.local_actor,s->players.local_handle,s->players.local_id,0,0,&s->actors[local])||
       !subject(s->players.remote_actor,s->players.remote_handle,s->players.remote_id,0,1,&s->actors[remote])||
       !subject(s->enemy.actor,s->enemy.handle,s->enemy.id,1,s->recipient,&s->actors[2]))
        return held(why,"counter native actor routes");
    if(s->actors[2].battle!=s->enemy.battle||s->actors[2].hp!=s->enemy.hp||s->actors[2].max_hp!=s->enemy.max_hp)
        return held(why,"counter enemy binding values");
    for(unsigned i=0;i<3;i++)for(unsigned j=0;j<i;j++)
        if(s->actors[i].id==s->actors[j].id||s->actors[i].actor==s->actors[j].actor||
           s->actors[i].handle==s->actors[j].handle||s->actors[i].component==s->actors[j].component||
           s->actors[i].battle==s->actors[j].battle)return held(why,"counter subject alias");
    for(unsigned i=0;i<f->count;i++){
        unsigned j=0;while(j<3&&f->events[i].actor_id!=s->actors[j].id)j++;
        if(j==3)return held(why,"counter exact event owner");
    }
    return 1;
}
int xcx_native_combat_counter_owner_sample(Cpu *c,const XcxNativeCombatContext *ctx,
    const XcxNativeCombatCounterFrame *f,XcxNativeCombatCounterOwnerSample *out,const char **why){
    if(why)*why="counter owner prerequisites unavailable";
    if(!out)return 0;memset(out,0,sizeof *out);
    if(!config("XCX_NATIVE_ENEMY_ACTIONS","reserved")||!config("XCX_NATIVE_ACTIONS","basic")||
       !config("XCX_NATIVE_COMBAT","living")||!config("XCX_COOP_MODE","off"))return held(why,"counter disabled");
    if(!ctx||!f||ctx->retained_queue>1||(ctx->retained_queue&&ctx->phase!=XCX_NATIVE_COMBAT_SEND)||
       !f->count||f->count>XCX_NATIVE_ACTION_BUNDLE_RECORDS)return held(why,"counter context/frame");
    for(unsigned i=0;i<f->count;i++){
        const XcxNativeCombatCounterEvent *e=&f->events[i];uint32_t flags=e->classification&~15u;
        if(!e->actor_id||e->size!=24||!((e->delta==1&&!flags)||(e->delta==-1&&(flags==0x10||flags==0x20))))
            return held(why,"counter native record shape");
    }
    XcxNativeCombatCounterOwnerSample a,b;
    if(!once(c,ctx,f,&a,why)||!once(c,ctx,f,&b,why))return 0;
    if(memcmp(&a,&b,sizeof a))return held(why,"counter owner snapshot changed");
    *out=a;if(why)*why=NULL;return 1;
}
