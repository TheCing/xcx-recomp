#include "coop_native_player_binding.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define SDK(x) (MOD_SDK_BASE+UINT64_C(x))
#define ADD_WEAK SDK(0x5b7950)
#define RELEASE_WEAK SDK(0x5b79f0)

static int pointer(uint64_t p) { return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x2000 && !(p&7); }
static int get(XcxNativePlayerRead r,uint64_t p,void *out,size_t n) {
    return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && r(p,out,n);
}
static int eq(XcxNativePlayerRead r,uint64_t p,uint64_t want) {
    uint64_t v;return get(r,p,&v,8) && v==want;
}
/* V219 diagnostic: the group of read-only checks being evaluated; after a
   GUARD result it names the group that refused. The marker terms below are
   always 0 and change no check and no order. */
static const char *guard_reason="none";
const char *xcx_native_player_binding_guard(void){return guard_reason;}
static int boundary(Cpu *c,const XcxNativePlayerBinding *b,XcxNativePlayerRead r) {
    uint64_t frame[2],next[2],again[2];
    if (!c || !c->thread || !b->guest_tls || c->tpidr!=b->guest_tls || c->x[19]!=b->actor ||
        !pointer(c->sp) || (c->sp&15) || c->x[29]!=c->sp+8) return 0;
    if (!get(r,c->x[29],frame,16) || !get(r,c->x[29],again,16) || memcmp(frame,again,16) ||
        frame[1]!=MAIN(0x1f15c4) || frame[0]<=c->x[29] || frame[0]-c->sp>65520 ||
        !get(r,frame[0],next,16) || !get(r,frame[0],again,16) || memcmp(next,again,16) ||
        next[1]!=MAIN(0x1f497c)) return 0;
    return 1;
}
typedef struct Snapshot {
    uint64_t pair[2],model,kind1,movement;
    int64_t strong,weak;
    uint32_t flags;
    uint8_t cleanup,component_gate,component_seen,component_enabled;
} Snapshot;
static int snapshot(const XcxNativePlayerBinding *b,XcxNativePlayerRead r,
                    XcxNativePlayerResolve resolve,int attaching,Snapshot *out) {
    Snapshot s={0};uint32_t self,owner;uint8_t type,role,ready;uint16_t slot;int8_t object_slot;
    if ((guard_reason="binding arguments",0) ||
        !pointer(b->actor) || (b->component && !pointer(b->component)) || !pointer(b->object) || !pointer(b->control) ||
        b->object!=b->control+0x20 || !b->native_id || !b->local_peer || b->character_slot<0 || b->character_slot>3 ||
        (guard_reason="actor identity",0) ||
        !(b->handle&0x7ffffu) || resolve(b->handle)!=b->actor ||
        !eq(r,b->actor,MAIN(0x1c33200)) || !eq(r,b->actor+0x1d8,b->component) ||
        !get(r,b->actor+0xb4,&type,1) || type!=(b->skell?4:2) || !get(r,b->actor+0x130,&self,4) || self!=b->handle ||
        !get(r,b->actor+0x28e,&slot,2) || slot!=(unsigned)b->character_slot ||
        (guard_reason="actor flags",0) ||
        !get(r,b->actor+0xd0,&s.flags,4) || (s.flags&((1u<<6)|(1u<<16))) || (!b->skell && !b->riding && !b->follower && !(s.flags&(1u<<5))) ||
        (guard_reason="actor cleanup state",0) ||
        !get(r,b->actor+0xd6,&s.cleanup,1) || (s.cleanup&6) ||
        (guard_reason="actor model, kind or movement part",0) ||
        !get(r,b->actor+0x1f0,&s.model,8) || !pointer(s.model) ||
        !get(r,b->actor+0x1e0,&s.kind1,8) || !pointer(s.kind1) ||
        !get(r,b->actor+0x1f8,&s.movement,8) || !pointer(s.movement) ||
        (guard_reason="holder read",0) ||
        !get(r,b->actor+0x1c8,s.pair,16) ||
        (guard_reason="object control block",0) ||
        !eq(r,b->control,b->skell?b->control_vtable:MAIN(0x1c563a0)) || (b->skell && !b->control_vtable) ||
        !get(r,b->control+8,&s.strong,8) || s.strong<0 || s.strong>0x100000 ||
        !get(r,b->control+0x10,&s.weak,8) || s.weak<0 || s.weak>0x100000 ||
        (guard_reason="object identity",0) ||
        !eq(r,b->object,b->skell?MAIN(0x1c553c8):MAIN(0x1c55b88)) || !eq(r,b->object+8,b->object) || !eq(r,b->object+0x10,b->control) ||
        !eq(r,b->object+0x20,b->native_id) || !eq(r,b->object+0x28,b->local_peer) ||
        (guard_reason="object local or ready state",0) ||
        !get(r,b->object+0x30,&role,1) || role!=1 || !get(r,b->object+0x48,&ready,1) || ready!=1 ||
        (guard_reason="object party slot",0) ||
        !get(r,b->object+0x1d8,&object_slot,1) || object_slot!=b->character_slot ||
        (guard_reason="actor identity",0) ||
        resolve(b->handle)!=b->actor) return 0;
    guard_reason="network component";
    if (b->component && (!eq(r,b->component,MAIN(0x1c33958)) || !eq(r,MAIN(0x1c33990),MAIN(0x1feaf0)) ||
        !get(r,b->component+8,&owner,4) || owner!=b->handle || !eq(r,b->component+0x10,b->actor) ||
        !get(r,b->component+0x20,&s.component_gate,1) || s.component_gate ||
        !get(r,b->component+0x21,&s.component_seen,1) || (attaching && s.component_seen) ||
        !get(r,b->component+0x60,&s.component_enabled,1) || s.component_enabled!=1)) return 0;
    guard_reason=attaching?"holder not empty":"holder does not hold the object";
    if (attaching ? (s.pair[0] || s.pair[1]) : (s.pair[0]!=b->object || s.pair[1]!=b->control)) return 0;
    *out=s;return 1;
}
static uint64_t call(Cpu *c,uint64_t fn,int n,uint64_t a,uint64_t b,uint64_t d,uint64_t e,uint64_t sp,uint64_t x8) {
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    if(sp)c->sp=sp;if(x8)c->x[8]=x8;
    uint64_t result=rt_call(c,fn,n,a,b,d,e);*c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return result;
}
static void weak(Cpu*c,uint64_t fn,uint64_t control){(void)call(c,fn,1,control,0,0,0,0,0);}
static int component_calls(void) {
    static const uint32_t entries[]={0x352374,0x13e17f0,0x1fe93c,0x1ed56c,0x1feadc,0x1ed5c4,0x1feab8,0x1fe9a0,0x13de530};
    for(unsigned i=0;i<sizeof entries/sizeof entries[0];++i)
        if(!rt_dispatch_lookup(MOD_MAIN_BASE+entries[i]))return 0;
    return 1;
}
static uint64_t create_component(Cpu*c,const XcxNativePlayerBinding*b,XcxNativePlayerRead r,
                                 XcxNativePlayerResolve resolve,const Snapshot *expected) {
    unsigned char saved[64];uint64_t scratch=c->sp-64,sp=c->sp-128;
    if(c->sp<0x10100 || !get(r,scratch,saved,sizeof saved))return 0;
    (void)call(c,MAIN(0x352374),1,0,0,0,0,sp,scratch);
    uint64_t component=call(c,MAIN(0x13e17f0),4,0x70,scratch,0,0,sp,0);
    if(pointer(component)) {
        ST32(scratch+16,b->handle);
        (void)call(c,MAIN(0x1fe93c),2,component,scratch+16,0,0,sp,0);
        Snapshot again;
        if(snapshot(b,r,resolve,1,&again) && !memcmp(expected,&again,sizeof again) && boundary(c,b,r)) {
            (void)call(c,MAIN(0x1ed56c),3,b->actor,0,component,0,sp,0);
            (void)call(c,MAIN(0x1feadc),1,component,0,0,0,sp,0);
        }
    }
    memcpy((void*)(uintptr_t)scratch,saved,sizeof saved);return component;
}
static int enter(XcxNativePlayerBindingState *s) {
    unsigned zero=0;return atomic_compare_exchange_strong(&s->busy,&zero,1);
}
int xcx_native_player_binding_attach(int enabled,XcxNativePlayerBindingState *s,Cpu *c,
    uint64_t actor,const XcxNativePlayerBinding *b,XcxNativePlayerRead r,XcxNativePlayerResolve resolve) {
    if (!enabled) return XCX_NATIVE_PLAYER_BINDING_DISABLED;
    if (!s || !c || !b || !r || !resolve) return XCX_NATIVE_PLAYER_BINDING_ARGUMENT;
    if (!enter(s)) return XCX_NATIVE_PLAYER_BINDING_BUSY;
    int result=XCX_NATIVE_PLAYER_BINDING_GUARD;Snapshot before,again;
    if (s->attempted) { result=XCX_NATIVE_PLAYER_BINDING_USED;goto done; }
    s->attempted=1;
    uint32_t heap_busy;uint8_t heap_ready;
    /* The same read-only checks as before V219, in the same order; each now
       names itself (snapshot() names its own groups). */
    guard_reason="update actor";
    if (actor!=b->actor) goto done;
    guard_reason="call path";
    if (!boundary(c,b,r)) goto done;
    if (!snapshot(b,r,resolve,1,&before)) goto done;
    guard_reason="component calls or heap";
    if (!rt_dispatch_lookup(ADD_WEAK) || !rt_dispatch_lookup(RELEASE_WEAK) ||
        (!b->component && (!component_calls() || !get(r,MAIN(0x478ce60),&heap_busy,4) || heap_busy ||
            !get(r,MAIN(0x278ce44),&heap_ready,1) || !heap_ready))) goto done;
    if (!snapshot(b,r,resolve,1,&again)) goto done;
    guard_reason="state changed between two reads";
    if (memcmp(&before,&again,sizeof before)) goto done;
    guard_reason="call path";
    if (!boundary(c,b,r)) goto done;
    guard_reason="none";
    s->binding=*b;s->owner_thread=plat_thread_id();s->phase=3;
    if(!b->component) {
        s->created_component=1;
        s->binding.component=create_component(c,b,r,resolve,&before);b=&s->binding;
        before.component_enabled=1;
        if(!b->component || !snapshot(b,r,resolve,1,&again) || memcmp(&before,&again,sizeof before) || !boundary(c,b,r)) {
            result=XCX_NATIVE_PLAYER_BINDING_UNCERTAIN;goto done;
        }
    }
    /* Native empty-holder assignment has two temporary retains and one release.
       One SDK retain has the same net ownership, without a redundant temporary. */
    weak(c,ADD_WEAK,b->control);
    if (!snapshot(b,r,resolve,1,&again) || again.weak!=before.weak+1) {
        result=XCX_NATIVE_PLAYER_BINDING_UNCERTAIN;goto done;
    }
    again.weak=before.weak;
    if (memcmp(&before,&again,sizeof before) || !boundary(c,b,r)) {
        result=XCX_NATIVE_PLAYER_BINDING_UNCERTAIN;goto done;
    }
    ST64(b->actor+0x1c8,b->object);ST64(b->actor+0x1d0,b->control);
    before.pair[0]=b->object;before.pair[1]=b->control;before.weak++;
    if (!snapshot(b,r,resolve,0,&again) || memcmp(&before,&again,sizeof before)) {
        result=XCX_NATIVE_PLAYER_BINDING_UNCERTAIN;goto done;
    }
    s->phase=1;result=XCX_NATIVE_PLAYER_BINDING_CONFIRMED;guard_reason="none";
done: atomic_store(&s->busy,0);return result;
}
int xcx_native_player_binding_detach(int enabled,XcxNativePlayerBindingState *s,Cpu *c,
    uint64_t actor,XcxNativePlayerRead r,XcxNativePlayerResolve resolve) {
    if (!enabled) return XCX_NATIVE_PLAYER_BINDING_DISABLED;
    if (!s || !c || !r || !resolve) return XCX_NATIVE_PLAYER_BINDING_ARGUMENT;
    if (!enter(s)) return XCX_NATIVE_PLAYER_BINDING_BUSY;
    int result=XCX_NATIVE_PLAYER_BINDING_GUARD;Snapshot before,again;
    const XcxNativePlayerBinding *b=&s->binding;
    if (s->phase!=1) { result=XCX_NATIVE_PLAYER_BINDING_USED;goto done; }
    uint64_t world,world_context,controller;
    if (s->owner_thread!=plat_thread_id() || actor!=b->actor || !boundary(c,b,r) ||
        !snapshot(b,r,resolve,0,&before) || !rt_dispatch_lookup(RELEASE_WEAK) ||
        (s->created_component && (!component_calls() || !get(r,MAIN(0x1e0cc48),&world,8) || !pointer(world) ||
            !get(r,world+0x78,&world_context,8) || !pointer(world_context) ||
            !get(r,world_context+0xcf0,&controller,8) || !pointer(controller))) ||
        !snapshot(b,r,resolve,0,&again) || memcmp(&before,&again,sizeof before)) goto done;
    s->phase=3;
    if(s->created_component)(void)call(c,MAIN(0x1ed5c4),2,b->actor,0,0,0,0,0);
    else {
        ST64(b->actor+0x1c8,0);ST64(b->actor+0x1d0,0);
        weak(c,RELEASE_WEAK,b->control);
    }
    uint64_t pair[2];int64_t count;
    if (!get(r,b->actor+0x1c8,pair,16) || pair[0] || pair[1] ||
        !get(r,b->control+0x10,&count,8) || count!=before.weak-1 || resolve(b->handle)!=b->actor ||
        (s->created_component && !eq(r,b->actor+0x1d8,0))) {
        result=XCX_NATIVE_PLAYER_BINDING_UNCERTAIN;goto done;
    }
    s->phase=2;result=XCX_NATIVE_PLAYER_BINDING_CONFIRMED;
done: atomic_store(&s->busy,0);return result;
}
