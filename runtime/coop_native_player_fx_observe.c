#include "coop_native_player_fx_observe.h"
#include "coop_native_combat_runtime.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
enum { SITES=5, LIMIT=16, GATES=4 };
static atomic_flag busy=ATOMIC_FLAG_INIT;
static unsigned counts[2][SITES],gates[2][SITES],activation[2];
static const char *names[SITES]={"activate","descriptor","transform","projectile","effect"};
static const uint64_t callers[SITES]={MAIN(0x9c16c),MAIN(0xa23d4),MAIN(0xa2438),MAIN(0xa0ef4),MAIN(0xa2610)};
static int ptr(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static int enabled(void){
    const char *a=cfg_get("XCX_NATIVE_ACTIONS"),*b=cfg_get("XCX_NATIVE_COMBAT"),
        *c=cfg_get("XCX_COOP_MODE"),*d=cfg_get("XCX_NATIVE_SESSION");
    return a && !strcmp(a,"basic") && b && !strcmp(b,"living") && c && !strcmp(c,"off") &&
        d && (!strcmp(d,"host") || !strcmp(d,"guest"));
}
static uint64_t resolve(uint32_t handle){
    uint8_t ready;uint32_t generation;uint64_t actor;
    if(!(handle&0x7ffffu) || !rd(MAIN(0x1df58c0),&ready,1) || !(ready&1))return 0;
    uint64_t slot=MAIN(0x1dc1868)+(uint64_t)((handle>>19)&0xfff)*24;
    if(handle&0x80000000u)slot+=0x1a028;
    return rd(slot+0x20,&generation,4) && generation==(handle&0x7ffffu) &&
        rd(slot+0x10,&actor,8) && ptr(actor)?actor:0;
}
typedef struct Identity {
    uint64_t actor,id,kind,weapon,weapon_kind,fx,controller,session;
    uint32_t handle,weapon_handle,parent,role,local,slot;
} Identity;
static int identity(const XcxNativePlayerCombatBinding *p,uint64_t fx,Identity *s){
    memset(s,0,sizeof *s);uint64_t vt,owner;uint32_t self,handles[2];uint8_t type;
    if(!ptr(fx) || !rd(fx+8,&s->weapon,8) || !ptr(s->weapon) ||
       !rd(s->weapon+0x134,&s->parent,4))return 0;
    if(s->parent==p->local_handle)s->local=1;
    else if(s->parent!=p->remote_handle)return 0;
    s->actor=s->local?p->local_actor:p->remote_actor;s->handle=s->parent;
    s->id=s->local?p->local_id:p->remote_id;s->controller=p->controller;s->session=p->session;s->role=p->role;s->fx=fx;
    if(!s->id || resolve(s->handle)!=s->actor || !rd(s->actor+0xb4,&type,1) || type!=2 ||
       !rd(s->actor+0x130,&self,4) || self!=s->handle ||
       !rd(s->actor+0x1e0,&s->kind,8) || !ptr(s->kind) ||
       !rd(s->kind,&vt,8) || vt!=MAIN(0x1c300f8) ||
       !rd(s->kind+8,&self,4) || self!=s->handle || !rd(s->kind+16,&owner,8) || owner!=s->actor ||
       !rd(s->actor+0x180,handles,sizeof handles))return 0;
    unsigned matches=0;
    for(unsigned i=0;i<2;i++)if(resolve(handles[i])==s->weapon){s->weapon_handle=handles[i];s->slot=i;matches++;}
    if(matches!=1 || !rd(s->weapon,&vt,8) || vt!=MAIN(0x1c33200) ||
       !rd(s->weapon+0xb4,&type,1) || type!=7 || !rd(s->weapon+0x130,&self,4) || self!=s->weapon_handle ||
       !rd(s->weapon+0x1e0,&s->weapon_kind,8) || !ptr(s->weapon_kind) || fx!=s->weapon_kind+0x10f0 ||
       !rd(s->weapon_kind+8,&self,4) || self!=s->weapon_handle || !rd(s->weapon_kind+16,&owner,8) || owner!=s->weapon ||
       !rd(fx+0xff8,&owner,8) || owner!=MAIN(0xa2350))return 0;
    return 1;
}
typedef struct Raw {
    uint32_t valid,flags,model_index,mode;uint16_t descriptor;uint8_t route;
    uint64_t pending,points,alternate,active_callback,effect0,effect1,model,component,component_vt,manager;
    unsigned char descriptor_bytes[0x154];
} Raw;
static void raw_sample(uint64_t fx,const Identity *s,unsigned site,Cpu *c,Raw *r){
    memset(r,0,sizeof *r);
#define READ(bit,address,field) do{if(rd((address),&r->field,sizeof r->field))r->valid|=1u<<(bit);}while(0)
    READ(0,s->actor+0xd0,flags);READ(1,s->kind+0x139c,mode);
    READ(2,fx+0x2c,descriptor);READ(3,fx+0xf80,pending);READ(4,fx+0xff8,active_callback);
    READ(5,fx+0x2e8,points);READ(6,fx+0x320,alternate);READ(7,fx+0x328,model_index);READ(8,fx+0x335,route);
    READ(9,fx+0x110,effect0);READ(10,fx+0x118,effect1);READ(11,s->weapon+0x1f0,model);
    READ(12,s->actor+0x230,component);
    if((r->valid&(1u<<12)) && ptr(r->component))READ(13,r->component,component_vt);
    READ(14,MAIN(0x1dbf4c8),manager);
    /* Original9c190 returns a normalized boolean. Read the populated output
       only on success, rather than interpreting an uninitialized stack span. */
    if(site==1 && (uint32_t)c->x[0]==1 && c->sp<=RT_ADDRESS_LIMIT-0x148)
        READ(15,c->sp+0x148,descriptor_bytes);
#undef READ
}
static int observe(Cpu *c,unsigned site){
    if(!enabled() || !c || c!=kern_cpu() || !c->thread || c->x[30]!=callers[site])return 0;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    uint64_t fx=site?c->x[19]:c->x[0],weapon;uint32_t parent,party0,party1;
    /* Cheap rejection only. Current native binding and generation still own
       every emitted observation; this never admits an action or retains FX. */
    if(!ptr(fx) || !rd(fx+8,&weapon,8) || !ptr(weapon) || !rd(weapon+0x134,&parent,4) ||
       !rd(MAIN(0x1df58dc),&party0,4) || !rd(MAIN(0x1df58f0),&party1,4) ||
       (parent!=party0 && parent!=party1))goto done;
    XcxNativePlayerCombatBinding p={0},again={0};const char *why=NULL;Identity first,second;
    if(!xcx_native_player_flow_combat_inspect(c,&p,&why) || (p.role!=1 && p.role!=2) ||
       strcmp(cfg_get("XCX_NATIVE_SESSION"),p.role==1?"host":"guest"))goto done;
    unsigned local=parent==p.local_handle,which=local?0:1;
    if(parent!=p.local_handle && parent!=p.remote_handle)goto done;
    if(counts[which][site]==LIMIT)goto done;
    if(!identity(&p,fx,&first))why="owned weapon/FX identity";
    else {
        Raw r;raw_sample(fx,&first,site,c,&r);
        if(!xcx_native_player_flow_combat_inspect(c,&again,&why) || !identity(&again,fx,&second) ||
           memcmp(&first,&second,sizeof first))why="owned weapon/FX identity changed";
        else {
            unsigned n=++counts[which][site];if(!site)activation[which]++;
            char descriptor[0x2a9];static const char hex[]="0123456789abcdef";unsigned bytes=(r.valid&(1u<<15))?sizeof r.descriptor_bytes:0;
            for(unsigned i=0;i<bytes;i++){descriptor[2*i]=hex[r.descriptor_bytes[i]>>4];descriptor[2*i+1]=hex[r.descriptor_bytes[i]&15];}descriptor[bytes*2]=0;
            rt_log("native player FX observe: ms %llu site %s sample %u activation %u role %u source %s actor %llx id %llx handle %08x weapon %llx weapon-handle %08x slot %u fx %llx result %llx valid %08x flags %08x mode %u descriptor %u pending %llu points %llu alternate %llu model-index %u route %u model %llx component %llx component-vt %llx manager %llx effect0 %llx effect1 %llx descriptor-bytes %s; read-only native callback boundary, no rendered-effect claim",
                (unsigned long long)plat_now_ms(),names[site],n,activation[which],p.role,local?"local":"remote",
                (unsigned long long)first.actor,(unsigned long long)first.id,first.handle,(unsigned long long)first.weapon,first.weapon_handle,first.slot,
                (unsigned long long)fx,(unsigned long long)(site?c->x[0]:0),r.valid,r.flags,r.mode,r.descriptor,
                (unsigned long long)r.pending,(unsigned long long)r.points,(unsigned long long)r.alternate,r.model_index,r.route,
                (unsigned long long)r.model,(unsigned long long)r.component,(unsigned long long)r.component_vt,(unsigned long long)r.manager,
                (unsigned long long)r.effect0,(unsigned long long)r.effect1,descriptor);
            goto done;
        }
    }
    if(gates[which][site]<GATES){gates[which][site]++;rt_log("native player FX observe held: ms %llu site %s source %s reason %s; diagnostic unavailable, original continues",
        (unsigned long long)plat_now_ms(),names[site],local?"local":"remote",why?why:"unknown");}
done:atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
}
int xcx_native_player_fx_activate_observe(Cpu *c){return observe(c,0);}
int xcx_native_player_fx_descriptor_observe(Cpu *c){return observe(c,1);}
int xcx_native_player_fx_transform_observe(Cpu *c){return observe(c,2);}
int xcx_native_player_fx_projectile_observe(Cpu *c){return observe(c,3);}
int xcx_native_player_fx_effect_observe(Cpu *c){return observe(c,4);}
