#include "coop_native_enemy_damage_owner.h"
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
/* EXPERIMENT (native_admission = relaxed). V74: after a revive the guest's
   native target was cleared, so the host's next enemy hit failed the
   recipient branch below on every retransmission and stalled the stream. In
   relaxed mode the recipient's battle flags, active/party index and current
   target are not required, and a human at zero HP (downed) is still a valid
   identity; the original damage job ignores a depleted target itself. */
static int relaxed(void){return (config("XCX_NATIVE_ADMISSION","relaxed")||config("XCX_NATIVE_ADMISSION","passthrough"));}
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
static int actor(uint64_t p,uint32_t h,int enemy,int remote,XcxNativeEnemyDamageActor *s){
    uint8_t type;uint32_t self;uint64_t vt;
    s->actor=p;s->handle=h;
    if(!ptr(p)||resolve(h)!=p||!rd(p+0x130,&self,4)||self!=h||
       !rd(p+0xb4,&type,1)||type!=(enemy?5:2)||!rd(p+0xd0,&s->flags,4)||
       !!(s->flags&0x40)!=remote||(s->flags&0x10000)||!rd(p+0x138,&s->current_target,4)||
       !rd(p+0xd6,&s->cleanup,1)||(s->cleanup&6)||
       !rd(p+0x1d8,&s->component,8)||!header(s->component,MAIN(0x1c33958),h,p,0,NULL)||
       !rd(s->component+0x60,&s->enabled,1)||s->enabled>(unsigned)1||(!enemy&&!s->enabled)||
       !rd(s->component+0x20,&s->gate,1)||s->gate||
       !rd(p+0x1e0,&s->kind,8)||!header(s->kind,enemy?MAIN(0x1c2fe18):MAIN(0x1c300f8),h,p,0,NULL)||
       !rd(p+0x1f8,&s->movement,8)||!header(s->movement,enemy?MAIN(0x1c2edf0):MAIN(0x1c2e6b0),h,p,0,NULL)||
       !rd(s->movement+0x20,&s->action,8)||!ptr(s->action)||!rd(s->action,&vt,8)||
       vt!=(enemy?MAIN(0x1c343c0):MAIN(0x1c34c18))||!rd(s->action+0x20,&s->active,1)||
       !rd(p+0x200,&s->battle,8)||!header(s->battle,enemy?MAIN(0x1c31748):MAIN(0x1c32150),h,p,enemy,&s->battle_actor)||
       !rd(s->battle+0x250,&s->hp,4)||!rd(s->battle+0x254,&s->max_hp,4)||
       s->hp<0||(s->hp==0&&(enemy||!relaxed()))||s->max_hp<=0||s->hp>s->max_hp)return 0;
    return enemy||rd(p+0x28e,&s->party_index,2);
}
static int once(Cpu *c,const XcxNativeCombatContext *ctx,const XcxNativeCombatFrame *f,
    XcxNativeEnemyDamageOwnerSample *s,const char **why){
    memset(s,0,sizeof *s);XcxLocalBackendStatus status={0};const char *binding_why=NULL;
    if(!c||c!=kern_cpu()||!c->thread||!xcx_native_player_flow_combat_inspect(c,&s->players,&binding_why))
        return held(why,binding_why?binding_why:"enemy damage player owner Cpu");
    unsigned role=s->players.role;s->recipient=role==2;s->fresh=!ctx->retained_queue;
    if(ctx->sender_peer!=1||ctx->local_peer!=role||
       !((role==1&&ctx->phase==XCX_NATIVE_COMBAT_SEND)||
         (role==2&&(ctx->phase==XCX_NATIVE_COMBAT_RECEIVE||ctx->phase==XCX_NATIVE_COMBAT_PRE_DISPATCH)))||
       !config("XCX_NATIVE_SESSION",role==1?"host":"guest"))return held(why,"enemy damage direction/phase");
    if(!(role==1?xcx_native_enemies_combat_binding(c,&s->enemy):xcx_native_enemy_receive_combat_binding(c,&s->enemy))||
       !s->enemy.ready||s->enemy.controller!=s->players.controller||s->enemy.session!=s->players.session||
       (s->enemy.id>>48)!=1||s->enemy.max_hp!=xcx_native_enemy_spec_max_hp()||s->enemy.hp<xcx_native_enemy_hp_floor()||s->enemy.hp>s->enemy.max_hp)
        return held(why,"enemy damage retained living binding");
    uint64_t target_id=role==1?s->players.remote_id:s->players.local_id;
    uint64_t target_actor=role==1?s->players.remote_actor:s->players.local_actor;
    uint32_t target_handle=role==1?s->players.remote_handle:s->players.local_handle;
    if(f->source_id!=s->enemy.id||f->target_id!=target_id||(target_id>>48)!=2||
       f->source_id==f->target_id||s->enemy.actor==target_actor||s->enemy.handle==target_handle)
        return held(why,"enemy damage exact directed owners");
    if(!xcx_local_backend_status(&status)||status.faulted||status.retired||status.owner_thread!=plat_thread_id()||
       status.control.close_requested||status.control.detached||status.control.provider.local_peer!=role||
       status.control.provider.remote_peer!=3-role||!ptr(status.backend.object)||!ptr(status.backend.control)||
       !ptr(status.peer.object)||!ptr(status.peer.control)||!rd(status.peer.object+0x40,&s->child,8)||
       !rd(status.peer.object+0x48,&s->child_control,8)||!ptr(s->child)||!ptr(s->child_control)||
       s->child==s->child_control||s->child!=ctx->child||s->child_control!=ctx->child_control)
        return held(why,"enemy damage backend child owner");
    s->backend=status.backend.object;s->backend_control=status.backend.control;s->peer=status.peer.object;
    s->peer_control=status.peer.control;s->owner=status.owner_thread;
    if(!actor(s->enemy.actor,s->enemy.handle,1,s->recipient,&s->source)||
       s->source.battle!=s->enemy.battle||s->source.hp!=s->enemy.hp||s->source.max_hp!=s->enemy.max_hp)
        return held(why,"enemy damage native source routes");
    if(!actor(target_actor,target_handle,0,!s->recipient,&s->target))
        return held(why,"enemy damage native human routes");
    if(s->source.component==s->target.component||s->source.kind==s->target.kind||
       s->source.movement==s->target.movement||s->source.action==s->target.action||s->source.battle==s->target.battle)
        return held(why,"enemy damage source/target alias");
    if(!rd(s->target.battle+0x258,&s->counter,8))return held(why,"enemy damage human HP counter");
    /* The target is alive (actor() requires HP>0). A lethal hit is the
       original game's defeat route for this player: the guest's own native
       damage job takes it to zero and runs its local defeat, exactly as the
       host's local defeat already does. Earlier builds refused it here, so a
       guest could never die (V63 manual). The recipient budget below still
       admits a lethal hit only as the single outstanding native hit. */
    if(s->recipient){
        if(!relaxed()&&(!(s->target.flags&8)||(s->target.flags&0x400000)||s->target.active!=1||s->target.party_index||
           s->target.current_target!=s->enemy.handle))
            return held(why,"enemy damage recipient human branch");
        /* Original7372c skips a null238; source publication never executes it. */
        if(!rd(target_actor+0x238,&s->notification,8)||(s->notification&&
           (!header(s->notification,MAIN(0x1c33bb0),target_handle,target_actor,0,NULL)||
            !rd(s->notification+0x20,&s->notification_rows,8)||!rd(s->notification+0x28,&s->notification_count,4)||
            !rd(s->notification+0x2c,&s->notification_capacity,4)||!rd(s->notification+0x30,&s->notification_allocated,4))))
            return held(why,"enemy damage human callback identity");
        if(!rd(MAIN(0x1df5950),&s->party_ready,1)||!(s->party_ready&1)||
           !rd(MAIN(0x1df58d0)+0xc,&s->party_handle,4)||s->party_handle!=target_handle||
           !rd(MAIN(0x1df58d0)+0x15,&s->party_active,1)||!s->party_active||
           !rd(MAIN(0x1df58d0)+0x16,&s->party_foot,1)||s->party_foot!=1)
            return held(why,"enemy damage recipient foot master");
        if(!rd(s->target.action+0x1c8,&s->movement_tag_count,8)||s->movement_tag_count>16||
           !rd(s->target.action+0x148,s->movement_tags,sizeof s->movement_tags))
            return held(why,"enemy damage recipient movement tags");
    }
    return 1;
}
int xcx_native_enemy_damage_owner_sample(Cpu *c,const XcxNativeCombatContext *ctx,
    const XcxNativeCombatFrame *f,XcxNativeEnemyDamageOwnerSample *out,const char **why){
    if(why)*why="enemy damage owner prerequisites unavailable";
    if(!out)return 0;memset(out,0,sizeof *out);
    if(!config("XCX_NATIVE_ENEMY_DAMAGE","living")||!config("XCX_NATIVE_ENEMY_ACTIONS","reserved")||
       !config("XCX_NATIVE_ACTIONS","basic")||!config("XCX_NATIVE_COMBAT","living")||!config("XCX_COOP_MODE","off"))
        return held(why,"enemy damage disabled");
    if(!ctx||!f||ctx->retained_queue>1||(ctx->retained_queue&&ctx->phase!=XCX_NATIVE_COMBAT_SEND))
        return held(why,"enemy damage context");
    if(f->amount<=0||(f->control!=0x01000001u&&f->control!=0x01000005u))return held(why,"enemy damage native controls/amount");
    for(unsigned i=0;i<3;i++)if((f->float_bits[i]&0x7f800000u)==0x7f800000u)return held(why,"enemy damage finite native values");
    XcxNativeEnemyDamageOwnerSample a,b;
    if(!once(c,ctx,f,&a,why)||!once(c,ctx,f,&b,why))return 0;
    if(memcmp(&a,&b,sizeof a))return held(why,"enemy damage owner snapshot changed");
    *out=a;if(why)*why=NULL;return 1;
}
