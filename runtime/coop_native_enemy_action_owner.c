#include "coop_native_enemy_action_owner.h"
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
static uint16_t u16(const unsigned char *p){uint16_t v;memcpy(&v,p,2);return v;}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static int held(const char **why,const char *s){if(why)*why=s;return 0;}
static int overlaps(uint64_t a,size_t an,uint64_t b,size_t bn){return a<b+bn&&b<a+an;}
static int config(const char *key,const char *value){const char *p=cfg_get(key);return p && !strcmp(p,value);}
static uint64_t resolve(uint32_t h){
    uint8_t ready;uint32_t generation;uint64_t actor;
    if(!(h&0x7ffffu)||!rd(MAIN(0x1df58c0),&ready,1)||!(ready&1))return 0;
    uint64_t at=MAIN(0x1dc1868)+(uint64_t)((h>>19)&0xfff)*24+(h&0x80000000u?0x1a028:0);
    return rd(at+0x20,&generation,4)&&generation==(h&0x7ffffu)&&rd(at+0x10,&actor,8)&&ptr(actor)?actor:0;
}
static int header(uint64_t p,uint64_t vt,uint32_t handle,uint64_t actor){
    unsigned char h[24];return ptr(p)&&rd(p,h,sizeof h)&&u64(h)==vt&&u32(h+8)==handle&&u64(h+16)==actor;
}
static int queue(const unsigned char *q,unsigned cap,unsigned stride,unsigned link,
    unsigned free_offset,unsigned free_count,unsigned active_count){
    unsigned active=u32(q+active_count),free=u32(q+free_count),at=q[link+1],last=0,count=0;
    if(active>cap||free>cap||active+free!=cap||free<64||q[link]||q[free_offset])return 0;
    unsigned char seen[129]={0};
    while(at){
        if(at>cap||seen[at]||++count>active)return 0;
        seen[at]=1;const unsigned char *node=q+at*stride;
        if(node[link]!=at||node[link+2]!=last)return 0;
        last=at;at=node[link+1];
    }
    if(count!=active||last!=q[link+2])return 0;
    for(unsigned i=1;i<=free;i++){at=q[free_offset+i];if(!at||at>cap||seen[at])return 0;seen[at]=1;}
    for(unsigned i=1;i<=cap;i++)if(!seen[i])return 0;
    return 1;
}
static int human(uint64_t actor,uint32_t handle,int local,XcxNativeEnemyActionHuman *s){
    uint8_t type;uint32_t self;uint64_t vt;
    s->actor=actor;s->handle=handle;
    if(!ptr(actor)||resolve(handle)!=actor||!rd(actor+0x130,&self,4)||self!=handle||
       !rd(actor+0xb4,&type,1)||type!=2||!rd(actor+0xd0,&s->flags,4)||
       !!(s->flags&0x40)!=!local||(s->flags&(1u<<16))||
       !rd(actor+0x1d8,&s->component,8)||!ptr(s->component)||
       !rd(actor+0x1e0,&s->kind,8)||!header(s->kind,MAIN(0x1c300f8),handle,actor)||
       !rd(s->kind+0x12b8,&s->manager,8)||!ptr(s->manager)||
       !rd(s->manager,&vt,8)||vt!=MAIN(0x1c39580)||!rd(s->manager+0x5128,&self,4)||self!=handle||
       !rd(actor+0x1f8,&s->movement,8)||!header(s->movement,MAIN(0x1c2e6b0),handle,actor)||
       !rd(s->movement+0x20,&s->action,8)||!ptr(s->action)||!rd(s->action,&vt,8)||vt!=MAIN(0x1c34c18)||
       !rd(actor+0x200,&s->battle,8)||!header(s->battle,MAIN(0x1c32150),handle,actor)||
       !rd(s->battle+0x250,&s->hp,4)||!rd(s->battle+0x254,&s->max_hp,4)||s->hp<0||
       (s->hp==0&&!(config("XCX_NATIVE_ADMISSION","relaxed")||config("XCX_NATIVE_ADMISSION","passthrough")))||s->max_hp<=0||s->hp>s->max_hp)return 0;
    /* EXPERIMENT (relaxed): a downed human (HP 0) remains a valid identity;
       enemy actions toward it no longer hold the host's reliable stream. */
    return 1;
}
static int ai_owner(XcxNativeEnemyActionOwnerSample *s){
    if(!rd(MAIN(0x1dfc430),&s->pool_ready,1)||!(s->pool_ready&1)||!rd(MAIN(0x1dfb610),s->pool,sizeof s->pool))return 0;
    const unsigned char *p=s->pool;
    if(u64(p)!=MAIN(0x1c251b8)||u64(p+8)!=MAIN(0x1c25210)||u64(p+16)!=MAIN(0x1c25258))return 0;
    unsigned active=u32(p+0x5a0),free=u32(p+0x59c),at=p[0x21],last=0,count=0,matches=0;
    if(active>82||free>82||active+free!=82||p[0x20])return 0;
    unsigned char seen[83]={0};uint64_t pointers[82]={0};
    while(at){
        if(at>82||seen[at]||count>=active)return 0;
        seen[at]=1;const unsigned char *node=p+0x18+16*at;uint64_t ai=u64(node);
        if(node[8]!=at||node[10]!=last||!ptr(ai))return 0;
        for(unsigned i=0;i<count;i++)if(pointers[i]==ai)return 0;
        pointers[count]=ai;
        if(!rd(ai,s->identities[count],12)||u64(s->identities[count])!=MAIN(0x1c25288))return 0;
        if(u32(s->identities[count]+8)==s->enemy.handle){s->ai=ai;matches++;}
        count++;last=at;at=node[9];
    }
    if(count!=active||last!=p[0x22]||matches!=1)return 0;
    for(unsigned i=0;i<free;i++){at=p[0x549+i];if(!at||at>82||seen[at])return 0;seen[at]=1;}
    for(unsigned i=1;i<=82;i++)if(!seen[i])return 0;
    if(!rd(s->ai,s->ai_bytes,sizeof s->ai_bytes)||u64(s->ai_bytes)!=MAIN(0x1c25288)||
       u32(s->ai_bytes+8)!=s->enemy.handle||u64(s->ai_bytes+0x40)!=MAIN(0x1c25120)||u64(s->ai_bytes+0x48)!=s->ai)return 0;
    /* +12 is the AI definition the host's enemy runs (213 for the default
       Tyrant); the guest's remote copy runs none. Milestone 1: another shared
       enemy runs its own AI, so the host pins the first nonzero value. */
    uint32_t ai_id=u32(s->ai_bytes+12);
    if(s->recipient)return ai_id==0;
    static uint32_t pinned_ai;
    if(xcx_native_enemy_spec_default())return ai_id==213;
    if(!ai_id)return 0;
    if(!pinned_ai)pinned_ai=ai_id;
    return ai_id==pinned_ai;
}
static int frame(const XcxNativeEnemyActionFrame *f,XcxNativeEnemyActionOwnerSample *s,const char **why){
    unsigned engage=0,reserve=0;uint64_t target=0;
    if(!f||!f->count||f->count>8)return held(why,"enemy frame count");
    for(unsigned i=0;i<f->count;i++){
        const XcxNativeEnemyActionEvent *e=&f->events[i];
        if(e->actor_id!=s->enemy.id)return held(why,"enemy frame actor owner");
        if(e->subtype==2){
            if(e->event!=0x14||e->parameter!=1||++engage>1)return held(why,"enemy engagement event");
        }else if(e->subtype==3||e->subtype==0x13){
            if(!e->target_id||(e->target_id!=s->players.local_id&&e->target_id!=s->players.remote_id)||
               (target&&target!=e->target_id))return held(why,"enemy frame target owner");
            target=e->target_id;
            if(e->subtype==0x13){
                if(++reserve>1||e->state!=42||(e->arguments[0]!=1&&e->arguments[0]!=5)||
                   e->arguments[1]!=100||e->arguments[2]||e->tag)return held(why,"enemy supported reservation");
                s->index=e->arguments[0];
            }
        }else return held(why,"enemy unsupported subtype");
    }
    s->has_reserve=reserve;
    if(target){
        unsigned i=target==s->players.local_id?0:1;s->target_id=target;
        s->target_actor=s->humans[i].actor;s->target_handle=s->humans[i].handle;
    }
    return 1;
}
static int once(Cpu *c,const XcxNativeCombatContext *ctx,const XcxNativeEnemyActionFrame *f,
    XcxNativeEnemyActionOwnerSample *s,const char **why){
    memset(s,0,sizeof *s);XcxLocalBackendStatus status={0};const char *binding_why=NULL;
    if(!c||c!=kern_cpu()||!c->thread||!xcx_native_player_flow_combat_inspect(c,&s->players,&binding_why))
        return held(why,binding_why?binding_why:"enemy player owner Cpu");
    unsigned role=s->players.role;s->recipient=role==2;s->fresh=!ctx->retained_queue;
    if(ctx->sender_peer!=1||ctx->local_peer!=role||
       !((role==1&&ctx->phase==XCX_NATIVE_COMBAT_SEND)||(role==2&&(ctx->phase==XCX_NATIVE_COMBAT_RECEIVE||ctx->phase==XCX_NATIVE_COMBAT_PRE_DISPATCH)))||
       !config("XCX_NATIVE_SESSION",role==1?"host":"guest"))return held(why,"enemy direction/phase");
    if(!(role==1?xcx_native_enemies_combat_binding(c,&s->enemy):xcx_native_enemy_receive_combat_binding(c,&s->enemy))||
       !s->enemy.ready||s->enemy.controller!=s->players.controller||s->enemy.session!=s->players.session||
       (s->enemy.id>>48)!=1||s->enemy.max_hp!=xcx_native_enemy_spec_max_hp()||s->enemy.hp<xcx_native_enemy_hp_floor()||s->enemy.hp>s->enemy.max_hp)
        return held(why,"enemy retained living binding");
    if(!xcx_local_backend_status(&status)||status.faulted||status.retired||status.owner_thread!=plat_thread_id()||
       status.control.close_requested||status.control.detached||status.control.provider.local_peer!=role||
       status.control.provider.remote_peer!=3-role||!ptr(status.backend.object)||!ptr(status.backend.control)||
       !ptr(status.peer.object)||!ptr(status.peer.control)||!rd(status.peer.object+0x40,&s->child,8)||
       !rd(status.peer.object+0x48,&s->child_control,8)||s->child!=ctx->child||s->child_control!=ctx->child_control)
        return held(why,"enemy backend child owner");
    s->backend=status.backend.object;s->backend_control=status.backend.control;s->peer=status.peer.object;
    s->peer_control=status.peer.control;s->owner=status.owner_thread;
    if(!human(s->players.local_actor,s->players.local_handle,1,&s->humans[0])||
       !human(s->players.remote_actor,s->players.remote_handle,0,&s->humans[1]))return held(why,"enemy living human target routes");
    if(!frame(f,s,why))return 0;
    uint64_t actor=s->enemy.actor,vt;uint32_t handle=s->enemy.handle,self;uint8_t type,active;
    if(!ptr(actor)||resolve(handle)!=actor||!rd(actor+0x130,&self,4)||self!=handle||
       !rd(actor+0xb4,&type,1)||type!=5||!rd(actor+0xd0,&s->flags,4)||
       !!(s->flags&0x40)!=s->recipient||(s->flags&(1u<<16))||
       !rd(actor+0x138,&s->current_target,4)||
       !rd(actor+0x1d8,&s->component,8)||!ptr(s->component)||
       !rd(actor+0x1e0,&s->kind,8)||!header(s->kind,MAIN(0x1c2fe18),handle,actor)||
       !rd(s->kind+0x34,&s->kind_state,4)||s->kind_state>2||
       !rd(s->kind+0x12b8,&s->manager,8)||!ptr(s->manager)||!rd(s->manager,&vt,8)||vt!=MAIN(0x1c39510)||
       !rd(s->manager+0x5128,&self,4)||self!=handle||
       !rd(actor+0x1f8,&s->movement,8)||!header(s->movement,MAIN(0x1c2edf0),handle,actor)||
       !rd(s->movement+0x20,&s->action,8)||!ptr(s->action)||!rd(s->action,&vt,8)||vt!=MAIN(0x1c343c0)||
       !rd(s->action+0x20,&active,1)||active!=1||!rd(s->action+0x18,&s->resource,8)||!ptr(s->resource))
        return held(why,"enemy native actor/action routes");
    for(unsigned i=0;i<2;i++){
        const XcxNativeEnemyActionHuman *p=&s->humans[i];
        if(actor==p->actor||handle==p->handle||s->component==p->component||s->kind==p->kind||
           s->manager==p->manager||s->movement==p->movement||s->action==p->action||s->enemy.battle==p->battle)
            return held(why,"enemy/player queue alias");
        if(overlaps(s->kind+0x38,XCX_ENEMY_CONTROL_BYTES,p->kind+0x38,XCX_ENEMY_CONTROL_BYTES)||
           overlaps(s->action+0xfa0,XCX_ENEMY_MOVEMENT_BYTES,p->action+0xfa0,XCX_ENEMY_MOVEMENT_BYTES)||
           overlaps(s->kind+0x38,XCX_ENEMY_CONTROL_BYTES,p->action+0xfa0,XCX_ENEMY_MOVEMENT_BYTES)||
           overlaps(s->action+0xfa0,XCX_ENEMY_MOVEMENT_BYTES,p->kind+0x38,XCX_ENEMY_CONTROL_BYTES))
            return held(why,"enemy/player queue overlap");
    }
    if(overlaps(s->kind+0x38,XCX_ENEMY_CONTROL_BYTES,s->action+0xfa0,XCX_ENEMY_MOVEMENT_BYTES))
        return held(why,"enemy native queue overlap");
    if(!ai_owner(s))return held(why,"enemy unique native AI owner");
    if(s->recipient&&s->fresh){
        if(!rd(s->kind+0x38,s->control_queue,sizeof s->control_queue)||
           !queue(s->control_queue,128,32,24,0x1058-0x38,0x10dc-0x38,0x10e0-0x38)||
           !rd(s->action+0xfa0,s->movement_queue,sizeof s->movement_queue)||
           !queue(s->movement_queue,100,44,40,0x20fc-0xfa0,0x2164-0xfa0,0x2168-0xfa0))return held(why,"enemy native queue partition/capacity");
        if(s->has_reserve&&(u32(s->ai_bytes+0x10)||u32(s->ai_bytes+0x14)||u32(s->ai_bytes+0x24)||
           u32(s->ai_bytes+0x50)!=1||u32(s->ai_bytes+0x150)))return held(why,"enemy occupied recipient reservation");
    }
    if(s->has_reserve){
        uint64_t state=s->manager+0x28+0x130*s->index;
        if(!rd(s->manager+8+s->index,&s->enabled,1)||s->enabled!=1||!rd(state+0x10,&s->state_id,4)||
           !rd(s->manager+0x2628+0x158*s->index,s->descriptor,sizeof s->descriptor))return held(why,"enemy requested resource reads");
        if(s->recipient&&s->fresh&&(!rd(state+0x24,&s->readiness,4)||s->readiness>1))
            return held(why,"enemy recipient resource readiness");
        const unsigned char *d=s->descriptor;
        /* Milestone 1 (relaxed): the descriptor ids/selectors are the default
           Tyrant's attack resources; another enemy only needs a consistent,
           nonzero requested state. */
        const char *admission=cfg_get("XCX_NATIVE_ADMISSION");
        if(admission&&(!strcmp(admission,"relaxed")||!strcmp(admission,"passthrough"))&&!xcx_native_enemy_spec_default()){
            if(!u32(d)||s->state_id!=u32(d))return held(why,"enemy requested resource identity/selectors");
        }else if(u32(d)!=(s->index==1?1488u:1492u)||s->state_id!=u32(d)||
           u16(d+0x1a)!=(s->index==1?256u:0u)||u32(d+0x1c)!=(s->index==1?3u:1u)||
           u16(d+0x26)||u16(d+0x74)!=255||u16(d+0x76)||d[0x138]!=1||
           d[0x139]!=(s->index==5)||d[0x13a]||d[0x13b])return held(why,"enemy requested resource identity/selectors");
    }
    return 1;
}
int xcx_native_enemy_action_owner_sample(Cpu *c,const XcxNativeCombatContext *ctx,
    const XcxNativeEnemyActionFrame *f,XcxNativeEnemyActionOwnerSample *out,const char **why){
    if(why)*why="enemy owner prerequisites unavailable";
    if(!out)return 0;
    memset(out,0,sizeof *out);
    if(!config("XCX_NATIVE_ENEMY_ACTIONS","reserved")||!config("XCX_NATIVE_ACTIONS","basic")||
       !config("XCX_NATIVE_COMBAT","living")||!config("XCX_COOP_MODE","off"))return held(why,"enemy actions disabled");
    if(!ctx||ctx->retained_queue>1||(ctx->retained_queue&&ctx->phase!=XCX_NATIVE_COMBAT_SEND))return held(why,"enemy action context");
    XcxNativeEnemyActionOwnerSample a,b;
    if(!once(c,ctx,f,&a,why)||!once(c,ctx,f,&b,why))return 0;
    if(memcmp(&a,&b,sizeof a))return held(why,"enemy owner snapshot changed");
    *out=a;if(why)*why=NULL;return 1;
}
