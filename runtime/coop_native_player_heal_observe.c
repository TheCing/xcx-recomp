#include "coop_native_player_heal_observe.h"
#include "coop_native_combat_runtime.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
enum { LIMIT=16, GATES=4, FRAMES=4, STACK_SPAN=0x4000 };
static atomic_flag busy=ATOMIC_FLAG_INIT;
static unsigned count[2],gates[2];
static int ptr(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static int native_return(uint64_t p){return p>=MAIN(0) && p<MAIN(0x1740000) && !(p&3);}
static unsigned enabled(void){
    const char *a=cfg_get("XCX_NATIVE_ENEMY_DAMAGE"),*b=cfg_get("XCX_NATIVE_COMBAT"),
        *d=cfg_get("XCX_COOP_MODE"),*s=cfg_get("XCX_NATIVE_SESSION");
    if(!a || strcmp(a,"living") || !b || strcmp(b,"living") || !d || strcmp(d,"off") || !s)return 0;
    return !strcmp(s,"host")?1:!strcmp(s,"guest")?2:0;
}
static uint64_t resolve(uint32_t handle){
    uint8_t ready;uint32_t generation;uint64_t actor;
    if(!(handle&0x7ffffu) || !rd(MAIN(0x1df58c0),&ready,1) || !(ready&1))return 0;
    uint64_t slot=MAIN(0x1dc1868)+(uint64_t)((handle>>19)&0xfff)*24+(handle&0x80000000u?0x1a028:0);
    return rd(slot+0x20,&generation,4) && generation==(handle&0x7ffffu) &&
        rd(slot+0x10,&actor,8) && ptr(actor)?actor:0;
}
typedef struct Sample {
    XcxNativePlayerCombatBinding player;
    uint64_t battle,component,battle_counter;
    uint32_t flags;int32_t hp,max_hp;uint8_t protection;
} Sample;
static int sample(Cpu *c,unsigned role,Sample *s){
    memset(s,0,sizeof *s);uint64_t vt,actor;uint32_t self;uint8_t type;
    if(!xcx_native_player_flow_combat_inspect(c,&s->player,NULL) || s->player.role!=role ||
       !s->player.local_id || (s->player.local_id>>48)!=role || !ptr(s->player.local_actor) ||
       resolve(s->player.local_handle)!=s->player.local_actor)return 0;
    actor=s->player.local_actor;
    if(!rd(actor+0x130,&self,4) || self!=s->player.local_handle ||
       !rd(actor+0xb4,&type,1) || type!=2 || !rd(actor+0xd0,&s->flags,4) || (s->flags&0x10040) ||
       !rd(actor+0x1d8,&s->component,8) || !ptr(s->component) ||
       !rd(actor+0x200,&s->battle,8) || s->battle!=c->x[0] || !ptr(s->battle) ||
       !rd(s->battle,&vt,8) || vt!=MAIN(0x1c32150) || !rd(s->battle+8,&self,4) || self!=s->player.local_handle ||
       !rd(s->battle+16,&actor,8) || actor!=s->player.local_actor ||
       !rd(s->battle+0x250,&s->hp,4) || !rd(s->battle+0x254,&s->max_hp,4) ||
       !rd(s->battle+0x258,&s->battle_counter,8) || !rd(s->battle+0x3cbc,&s->protection,1) ||
       s->hp<=0 || s->max_hp<=s->hp || (int32_t)c->x[1]<=s->hp)return 0;
    return 1;
}
typedef struct Raw {
    uint64_t combat_root,combat,frames[FRAMES];
    uint32_t valid,combat_state,relation_count,target,depth,frame_stop;
    uint8_t relation_changed;
} Raw;
static void raw_sample(Cpu *c,const Sample *s,Raw *r){
    memset(r,0,sizeof *r);
    if(rd(s->player.local_actor+0x2c0,&r->relation_count,4))r->valid|=1u;
    if(rd(s->player.local_actor+0x2c4,&r->relation_changed,1))r->valid|=2u;
    if(rd(s->player.local_actor+0x138,&r->target,4))r->valid|=4u;
    /* Exact static GOT/holder route used by original combat singleton. Raw
       state is optional evidence, never an extra eligibility requirement. */
    if(rd(MAIN(0x1d55678),&r->combat_root,8) && r->combat_root==MAIN(0x1e0cc38)){
        r->valid|=8u;
        if(rd(r->combat_root,&r->combat,8) && ptr(r->combat)){
            r->valid|=16u;
            if(rd(r->combat+0x2e8,&r->combat_state,4))r->valid|=32u;
        }
    }
    /* No unwind inference: these are only coherent saved LR values from at
       most four aligned, increasing records within [SP,SP+0x4000). Missing
       frames do not suppress the owned HP observation. */
    uint64_t fp=c->x[29];
    if(!ptr(c->sp) || (c->sp&15)){r->frame_stop=1;return;}
    for(unsigned i=0;i<FRAMES;i++){
        uint64_t pair[2],again[2];
        if((fp&15) || fp<c->sp || fp-c->sp>STACK_SPAN-sizeof pair){r->frame_stop=2;break;}
        if(!rd(fp,pair,sizeof pair) || !rd(fp,again,sizeof again)){r->frame_stop=3;break;}
        if(memcmp(pair,again,sizeof pair)){r->frame_stop=4;break;}
        if(!native_return(pair[1])){r->frame_stop=5;break;}
        r->frames[i]=pair[1];r->depth++;r->valid|=1u<<(8+i);
        if(pair[0]<=fp){r->frame_stop=6;break;}
        fp=pair[0];
    }
}
int xcx_native_player_heal_observe(Cpu *c){
    unsigned role=enabled();
    if(!role || !c || c!=kern_cpu() || !c->thread || (uint32_t)c->x[2]!=2 ||
       (int32_t)c->x[1]<=0 || count[role-1]==LIMIT || !native_return(c->x[30]))return 0;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    uint64_t vt;int32_t hp;Sample a,b;Raw raw;
    /* Cheap filter only. The complete current owner/generation sample below
       must still match this exact argument before any log is emitted. */
    if(!ptr(c->x[0]) || !rd(c->x[0],&vt,8) || vt!=MAIN(0x1c32150) ||
       !rd(c->x[0]+0x250,&hp,4) || (int32_t)c->x[1]<=hp)goto done;
    if(!sample(c,role,&a))goto held;
    raw_sample(c,&a,&raw);
    if(!sample(c,role,&b) || memcmp(&a,&b,sizeof a))goto held;
    count[role-1]++;
    rt_log("native player healing setter: ms %llu trace %u role %u id %llx actor %llx handle %08x battle %llx caller %llx requested %d hp-before %d max-hp %d protection %u hp-counter %llu valid %08x relation-count %u relation-changed %u target %08x combat-root %llx combat %llx combat-state %u frame-depth %u frame-stop %u saved-lr %llx,%llx,%llx,%llx; before original1cc8f4 mode2, no completed-write or healing-cause claim",
        (unsigned long long)plat_now_ms(),count[role-1],role,(unsigned long long)a.player.local_id,
        (unsigned long long)a.player.local_actor,a.player.local_handle,(unsigned long long)a.battle,(unsigned long long)c->x[30],
        (int32_t)c->x[1],a.hp,a.max_hp,a.protection,(unsigned long long)a.battle_counter,raw.valid,
        raw.relation_count,raw.relation_changed,raw.target,(unsigned long long)raw.combat_root,(unsigned long long)raw.combat,raw.combat_state,
        raw.depth,raw.frame_stop,(unsigned long long)raw.frames[0],(unsigned long long)raw.frames[1],(unsigned long long)raw.frames[2],(unsigned long long)raw.frames[3]);
    goto done;
held:
    if(gates[role-1]<GATES){gates[role-1]++;rt_log("native player healing observe held: ms %llu role %u; current local human ownership/HP snapshot unavailable, original continues",(unsigned long long)plat_now_ms(),role);}
done:atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
}
