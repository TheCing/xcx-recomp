#include "coop_local_backend.h"
#include "coop_native_clock_guard.h"
#include "host.h"
#include "dispatch.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define SHARED_RELEASE (MOD_SDK_BASE+UINT64_C(0x5b7970))
#define WEAK_LOCK MAIN(0x1732d30)
#define WEAK_RELEASE MAIN(0x17329c0)
enum { BACKEND_BYTES=0x400, RECORD_BYTES=0x100, CONTROL_BYTES=0x20 };
typedef struct NativeControl {
    uint64_t vtable;
    int64_t strong, weak;
    uint64_t reserved;
} NativeControl;
_Static_assert(sizeof(NativeControl)==CONTROL_BYTES,"native shared control layout");
typedef struct Pending {
    uint64_t source_ms;
    size_t size;
    unsigned used;
    unsigned char bytes[XCX_LOCAL_PACKET_CAPACITY];
} Pending;
static struct {
    XcxLocalProvider *provider;
    XcxLocalControl *control;
    Cpu *cpu;
    void *guest_thread;
    uint64_t owner, local_id, remote_id;
    XcxLocalBackendPair backend, peer, host;
    XcxLocalBackendPair context;
    XcxLocalSend send;
    void *send_context;
    XcxLocalBackendAdmit admit;
    void *admit_context;
    XcxLocalBackendDispatch dispatch;
    void *dispatch_context;
    uint64_t now_ms, request_sequence;
    unsigned request_seen;
    XcxNativeClockTicket response;
    Pending pending[XCX_LOCAL_QUEUE_CAPACITY];
    uint64_t *vtables;
    unsigned char *receive_bytes;
    size_t replace_size;unsigned in_before;
    XcxLocalBackendPair *scratch_pair;
    atomic_uint initialized, faulted, retired, disposed, deleted, failure_logged, close_logged;
    atomic_uint record_disposed[2], record_deleted[2];
    atomic_uint_fast64_t callbacks, packets, rejected;
    atomic_flag busy;
} backend = {.busy=ATOMIC_FLAG_INIT};
static uint64_t backend_vt, control_vt;

static uint64_t address(const void *p) { return (uint64_t)(uintptr_t)p; }
static unsigned char *object(XcxLocalBackendPair p) { return (unsigned char *)(uintptr_t)p.object; }
static NativeControl *control(XcxLocalBackendPair p) { return (NativeControl *)(uintptr_t)p.control; }
static uint64_t load64(const void *p) { uint64_t v; memcpy(&v,p,8); return v; }
static void store64(void *p,uint64_t v) { memcpy(p,&v,8); }
static int readable(uint64_t a,void *p,size_t n) {
    return a>=0x10000 && a<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-a && plat_mem_read(a,p,n);
}
static int owner(Cpu *c) {
    return atomic_load_explicit(&backend.initialized,memory_order_acquire) &&
        !atomic_load_explicit(&backend.retired,memory_order_acquire) && c &&
        c==backend.cpu && kern_cpu()==c && c->thread==backend.guest_thread &&
        plat_thread_id()==backend.owner;
}
static int healthy(Cpu *c) { return owner(c) && !atomic_load_explicit(&backend.faulted,memory_order_acquire); }
static void failure_context(const char *stage,unsigned site,unsigned event,uint64_t detail) {
    if (atomic_exchange_explicit(&backend.failure_logged,1,memory_order_acq_rel)) return;
    Cpu *c=kern_cpu();
    rt_log("local backend: first failure stage=%s site=%u event=%u detail=%llu pc=%llx lr=%llx x0=%llx tid=%u callbacks=%llu packets=%llu",
        stage,site,event,(unsigned long long)detail,(unsigned long long)(c?c->pc:0),
        (unsigned long long)(c?c->x[30]:0),(unsigned long long)(c?c->x[0]:0),plat_thread_id(),
        (unsigned long long)atomic_load_explicit(&backend.callbacks,memory_order_relaxed),
        (unsigned long long)atomic_load_explicit(&backend.packets,memory_order_relaxed));
}
static void fail_at(const char *stage,unsigned site) {
    failure_context(stage,site,0,0);
    atomic_store_explicit(&backend.faulted,1,memory_order_release);
    if (backend.control) (void)xcx_local_control_request_close(backend.control);
}
#define fail() fail_at(__func__,__LINE__)
static int emit_refused(const char *stage,unsigned event,uint64_t detail) {
    /* Preserve the existing provider failure/close policy; record its first
       refusal before the outer pump reduces it to a generic uncertainty. */
    failure_context(stage,0,event,detail);return 0;
}
static void reject(void) { atomic_fetch_add_explicit(&backend.rejected,1,memory_order_relaxed); }
static int enter(Cpu *c) {
    return healthy(c) && !atomic_flag_test_and_set_explicit(&backend.busy,memory_order_acquire);
}
static void leave(void) { atomic_flag_clear_explicit(&backend.busy,memory_order_release); }
static int snapshot(XcxLocalSnapshot *s) {
    return xcx_local_snapshot(backend.provider,backend.owner,s)==XCX_LOCAL_OK;
}
/* rt_call restores return routing; the surrounding hook/ABI caller retains
   all other Cpu/FP state. No fabricated stack or native completion is used. */
static uint64_t native(Cpu *c,uint64_t fn,unsigned n,uint64_t a,uint64_t b,uint64_t d,uint64_t e) {
    Cpu saved=*c;
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
    uint64_t result=rt_call(c,fn,(int)n,a,b,d,e);
    *c=saved;rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);rt_fpcr_sync(c);
    return result;
}
static int dispatch_bracket(Cpu *c,uint64_t peer,const void *bytes,size_t size,unsigned phase,int success) {
    if (!backend.dispatch) return 1;
    Cpu saved=*c;
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
    int result=backend.dispatch(backend.dispatch_context,c,peer,bytes,size,phase,success);
    int unchanged=!memcmp(c,&saved,sizeof saved);
    *c=saved;rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);rt_fpcr_sync(c);
    return result==1 && unchanged;
}
static int pair_matches(uint64_t pointer,XcxLocalBackendPair p) {
    XcxLocalBackendPair q;
    return readable(pointer,&q,sizeof q) && q.object==p.object && q.control==p.control;
}
static int receiver(Cpu *c) {
    return c && c->x[0]==backend.backend.object &&
        atomic_load_explicit(&backend.initialized,memory_order_acquire) &&
        !atomic_load_explicit(&backend.disposed,memory_order_acquire) &&
        !atomic_load_explicit(&backend.deleted,memory_order_acquire);
}
static int children_empty(XcxLocalBackendPair p) {
    for (unsigned off=0x30;off<0x60;off+=8) if (load64(object(p)+off)) return 0;
    return 1;
}
static XcxNativeClockTicket ticket(uint32_t event,const unsigned char *p,uint64_t created) {
    XcxNativeClockTicket t={event,0,backend.remote_id,backend.peer.object,backend.peer.control,
        load64(p+40),load64(p+48),created};
    return t;
}
static int clock_shape(const void *p,size_t n,uint64_t now) {
    if (!p || (n!=56 && n!=64)) return 0;
    uint16_t event;memcpy(&event,p,2);
    XcxNativeClockTicket t=ticket(event,p,now);
    XcxNativeClockDelivery d={backend.remote_id,backend.peer.object,backend.peer.control,now,now};
    return xcx_coop_native_clock_guard(1,p,n,&t,&d);
}
static int frame(const void *p,size_t n,uint16_t *event) {
    uint16_t length;
    if (!p || n<8 || n>XCX_LOCAL_PACKET_CAPACITY) return 0;
    memcpy(event,p,2);memcpy(&length,(const unsigned char *)p+2,2);
    return length==n;
}
static int admission(const unsigned char *p,size_t n,uint64_t source,uint64_t now,int consume) {
    uint16_t event;
    if (!frame(p,n,&event) || source>now || now-source>XCX_LOCAL_MAX_AGE_MS) return 0;
    if (event==0x44c || event==0x44d) {
        if (!clock_shape(p,n,now) || (event==0x44c ? backend.local_id!=1 : backend.local_id!=2)) return 0;
        XcxNativeClockTicket t=event==0x44c ? ticket(event,p,source) : backend.response;
        XcxNativeClockDelivery d={backend.remote_id,backend.peer.object,backend.peer.control,source,now};
        if (event==0x44c && backend.request_seen && t.sequence<=backend.request_sequence) return 0;
        if (!xcx_coop_native_clock_guard(1,p,n,&t,&d)) return 0;
        if (consume) {
            if (event==0x44c) { backend.request_seen=1;backend.request_sequence=t.sequence; }
            else backend.response=t;
        }
        return 1;
    }
    return backend.admit && backend.admit(backend.admit_context,backend.remote_id,p,n,source,now)==1;
}

static void abi_close(Cpu *c) {
    if (receiver(c) && !atomic_exchange_explicit(&backend.close_logged,1,memory_order_acq_rel)) {
        XcxLocalControlSnapshot s={0};uint64_t returns[6]={0},fp=c->x[29];
        (void)xcx_local_control_snapshot(backend.control,&s);
        for (unsigned i=0;i<6;i++) {
            uint64_t frame[2];
            if ((fp&7) || fp<c->sp || fp-c->sp>65536-16 || !readable(fp,frame,sizeof frame)) break;
            returns[i]=frame[1];
            if (frame[0]<=fp) break;
            fp=frame[0];
        }
        rt_log("local backend: first native close lr=%llx pc=%llx tid=%u state=%u operation=%u requested=%u callbacks=%llu frames=%llx,%llx,%llx,%llx,%llx,%llx",
            (unsigned long long)c->x[30],(unsigned long long)c->pc,plat_thread_id(),s.provider.state,s.operation,s.close_requested,
            (unsigned long long)atomic_load_explicit(&backend.callbacks,memory_order_relaxed),
            (unsigned long long)returns[0],(unsigned long long)returns[1],(unsigned long long)returns[2],
            (unsigned long long)returns[3],(unsigned long long)returns[4],(unsigned long long)returns[5]);
    }
    c->x[0]=receiver(c) ? (uint64_t)(xcx_local_control_request_close(backend.control)==1) : 0;
}
static void abi_done(Cpu *c) {
    XcxLocalControlSnapshot s;
    c->x[0]=receiver(c) && xcx_local_control_snapshot(backend.control,&s)==1 && s.provider.done &&
        !s.provider.in_callback && !atomic_load_explicit(&backend.faulted,memory_order_acquire);
}
static void abi_state(Cpu *c) {
    XcxLocalControlSnapshot s;
    c->x[0]=receiver(c) && xcx_local_control_snapshot(backend.control,&s)==1 ? s.provider.state : 3;
}
static void abi_install(Cpu *c) {
    if (!receiver(c) || !healthy(c) || !c->x[1] ||
        xcx_local_install_listener(backend.provider,backend.owner,c->x[1])!=1) { fail();c->x[0]=0;return; }
    (void)xcx_local_control_service(backend.control,backend.owner);c->x[0]=1;
}
static void abi_enumerate(Cpu *c) {
    XcxLocalSnapshot s;uint64_t vt,fn;
    if (!receiver(c) || !healthy(c) || !snapshot(&s)) { c->x[0]=0;return; }
    if (s.state!=2 || (s.staged && !s.peer_admitted) || object(backend.peer)[8]!=2) { c->x[0]=0;return; }
    uint64_t callable=c->x[1];
    if (!readable(callable,&vt,8) || !readable(vt+0x10,&fn,8) || !rt_dispatch_lookup(fn)) { fail();c->x[0]=0;return; }
    if (native(c,WEAK_LOCK,1,backend.peer.control,0,0,0)!=backend.peer.control) { fail();c->x[0]=0;return; }
    /* The callback receives a temporary owning pair, as in original c01890. */
    XcxLocalBackendPair *p=mem_kernel_alloc(sizeof *p,8);*p=backend.peer;
    (void)native(c,fn,2,callable,address(p),0,0);
    if (p->object==backend.peer.object && p->control==backend.peer.control)
        (void)native(c,SHARED_RELEASE,1,p->control,0,0,0);
    else if (p->object || p->control) { fail();c->x[0]=0;return; }
    /* A zeroed pair means the native callback moved that temporary owner. */
    mem_kernel_free(p,sizeof *p);c->x[0]=1;
}
static void abi_capacity(Cpu *c) {
    XcxLocalSnapshot s;
    c->x[0]=receiver(c) && healthy(c) && pair_matches(c->x[1],backend.peer) &&
        snapshot(&s) && s.state==2 && !s.faulted && (!s.staged || s.peer_admitted) ? XCX_LOCAL_PACKET_CAPACITY : 0;
}
static unsigned send_budget=1;
void xcx_local_backend_set_send_budget(unsigned packets) {
    send_budget=packets && packets<=XCX_LOCAL_SEND_BUDGET_ORIGINAL ? packets : 1;
}
static void abi_send_budget(Cpu *c) {
    XcxLocalSnapshot s;
    /* bb0350 passes this count to baea80, which loops: after each packet it
       builds another one while the count allows and records, fragments or
       messages are left (0xbaf3a0..0xbaf400). Acknowledgements are written
       once, so only the first packet of a pass carries them; a fragment of
       the largest size (capacity - 72) fits only a later packet of the same
       pass. With the count fixed at 1 (the default here) such a fragment
       waited for a pass with nothing to acknowledge (V231/V232: the guest's
       Skell record beside the acknowledgements of 47 shared enemies). */
    c->x[0]=receiver(c) && healthy(c) && backend.send && pair_matches(c->x[1],backend.peer) &&
        snapshot(&s) && s.state==2 && !s.faulted && (!s.staged || s.peer_admitted) ? send_budget : 0;
}
static void abi_send(Cpu *c) {
    XcxLocalSnapshot s;uint64_t count;
    if (!receiver(c) || !healthy(c) || !pair_matches(c->x[1],backend.peer) ||
        !snapshot(&s) || s.state!=2 || s.faulted || (s.staged && !s.peer_admitted) || !backend.send ||
        !readable(c->x[2],&count,8) || !count || count>16) { reject();c->x[0]=0;return; }
    unsigned char bytes[XCX_LOCAL_PACKET_CAPACITY];size_t size=0;
    uint64_t descriptor=c->x[2];
    for (uint64_t i=0;i<count;i++) {
        uint64_t span[2];
        if (!readable(descriptor+8+16*i,span,sizeof span) || span[1]<span[0] ||
            span[1]-span[0]>sizeof bytes-size || (span[1]!=span[0] &&
            !readable(span[0],bytes+size,(size_t)(span[1]-span[0])))) { reject();c->x[0]=0;return; }
        size+=(size_t)(span[1]-span[0]);
    }
    /* Native bea218 may concatenate complete outer records. Validate every
       boundary before the first send; transport still receives one unchanged
       original frame per call. Clocks may never share a batch. */
    struct { size_t offset,size;uint16_t event; } frames[8];
    unsigned frame_count=0,clocks=0;size_t offset=0;
    while (offset<size) {
        uint16_t length,event;
        if (frame_count==8 || size-offset<8) { reject();c->x[0]=0;return; }
        memcpy(&length,bytes+offset+2,2);
        if (length>size-offset || !frame(bytes+offset,length,&event)) { reject();c->x[0]=0;return; }
        frames[frame_count].offset=offset;frames[frame_count].size=length;
        frames[frame_count++].event=event;offset+=length;
        if (event==0x44c || event==0x44d) ++clocks;
    }
    if (!frame_count || (clocks && frame_count!=1)) { reject();c->x[0]=0;return; }
    uint16_t event=frames[0].event;
    uint64_t now=kern_now_ns()/1000000;
    if (event==0x44c || event==0x44d) {
        if (!clock_shape(bytes,size,now) || (event==0x44c ? backend.local_id!=2 : backend.local_id!=1)) {
            reject();c->x[0]=0;return;
        }
        if (event==0x44c) {
            if (backend.response.event && !backend.response.used && now>=backend.response.created_ms &&
                now-backend.response.created_ms<=xcx_coop_native_clock_guard_window_ms()) { reject();c->x[0]=0;return; }
            backend.response=ticket(0x44d,bytes,now);
        }
    }
    for (unsigned i=0;i<frame_count;i++) {
        int result=xcx_local_send(backend.provider,backend.owner,backend.remote_id,
            bytes+frames[i].offset,frames[i].size,backend.send,backend.send_context);
        if (result!=1) {
            if (event==0x44c) backend.response.used=1;
            /* Returning false after partial delivery can make the native
               producer retry the whole batch. Quarantine instead of replay. */
            if (i) fail();
            c->x[0]=0;return;
        }
    }
    c->x[0]=1;
}
static void abi_unsupported(Cpu *c) { fail();c->x[0]=0; }

static int record_index(uint64_t pointer) {
    if (pointer==backend.peer.control) return 0;
    if (backend.host.control!=backend.peer.control && pointer==backend.host.control) return 1;
    return -1;
}
static void abi_dispose(Cpu *c) {
    if (!owner(c)) { fail();c->x[0]=0;return; }
    int index=record_index(c->x[0]);
    if (index>=0) {
        XcxLocalBackendPair p=index ? backend.host : backend.peer;
        if (__atomic_load_n(&control(p)->strong,__ATOMIC_ACQUIRE)!=-1 || !children_empty(p) ||
            !atomic_load_explicit(&backend.deleted,memory_order_acquire) ||
            atomic_exchange_explicit(&backend.record_disposed[index],1,memory_order_acq_rel)) { fail();c->x[0]=0;return; }
        c->x[0]=1;return;
    }
    if (c->x[0]!=backend.backend.control || __atomic_load_n(&control(backend.backend)->strong,__ATOMIC_ACQUIRE)!=-1 ||
        atomic_exchange_explicit(&backend.disposed,1,memory_order_acq_rel)) { fail();c->x[0]=0;return; }
    uint64_t cached=load64(object(backend.backend)+0x2e8);
    if (cached!=backend.host.control || load64(object(backend.backend)+0x2e0)!=backend.host.object) { fail();c->x[0]=0;return; }
    store64(object(backend.backend)+0x2e0,0);store64(object(backend.backend)+0x2e8,0);
    (void)native(c,WEAK_RELEASE,1,cached,0,0,0);
    XcxLocalBackendPair context;
    memcpy(&context,object(backend.backend)+0x278,sizeof context);
    if (context.object!=backend.context.object || context.control!=backend.context.control) {
        fail();c->x[0]=0;return;
    }
    if (context.control) {
        memset(object(backend.backend)+0x278,0,sizeof context);
        backend.context=(XcxLocalBackendPair){0};
        (void)native(c,SHARED_RELEASE,1,context.control,0,0,0);
    }
    c->x[0]=1;
}
static void abi_delete(Cpu *c) {
    if (!owner(c)) { fail();c->x[0]=0;return; }
    int index=record_index(c->x[0]);
    XcxLocalBackendPair p=index>=0 ? (index ? backend.host : backend.peer) : backend.backend;
    if (c->x[0]!=p.control || __atomic_load_n(&control(p)->strong,__ATOMIC_ACQUIRE)!=-1) { fail();c->x[0]=0;return; }
    int64_t weak=__atomic_load_n(&control(p)->weak,__ATOMIC_ACQUIRE);
    atomic_uint *disposed=index>=0 ? &backend.record_disposed[index] : &backend.disposed;
    atomic_uint *deleted=index>=0 ? &backend.record_deleted[index] : &backend.deleted;
    if ((weak!=0 && weak!=-1) || !atomic_load_explicit(disposed,memory_order_acquire) ||
        atomic_exchange_explicit(deleted,1,memory_order_acq_rel)) { fail();c->x[0]=0;return; }
    mem_kernel_free((void *)(uintptr_t)p.control,CONTROL_BYTES+(index>=0 ? RECORD_BYTES : BACKEND_BYTES));c->x[0]=1;
}

int xcx_local_backend_register(int enabled) {
    if (!enabled) return 0;
    if (backend_vt) return 1;
    backend.vtables=mem_kernel_alloc(17*8,8);
    backend_vt=address(backend.vtables);control_vt=address(backend.vtables+12);
    uint64_t unsupported=hostfn_register("local backend unsupported",abi_unsupported);
    for (unsigned i=0;i<12;i++) backend.vtables[i]=unsupported;
    backend.vtables[2]=hostfn_register("local backend close",abi_close);
    backend.vtables[3]=hostfn_register("local backend done",abi_done);
    backend.vtables[4]=hostfn_register("local backend state",abi_state);
    backend.vtables[5]=MAIN(0xbf7a48);
    backend.vtables[6]=hostfn_register("local backend listener",abi_install);
    backend.vtables[7]=hostfn_register("local backend enumerate",abi_enumerate);
    backend.vtables[8]=MAIN(0xc019f0);
    backend.vtables[9]=hostfn_register("local backend send",abi_send);
    backend.vtables[10]=hostfn_register("local backend capacity",abi_capacity);
    backend.vtables[11]=hostfn_register("local backend send budget",abi_send_budget);
    backend.vtables[14]=hostfn_register("local backend dispose",abi_dispose);
    backend.vtables[16]=hostfn_register("local backend final weak delete",abi_delete);
    return 1;
}
static XcxLocalBackendPair allocate(unsigned bytes) {
    NativeControl *p=mem_kernel_alloc(CONTROL_BYTES+bytes,8);p->vtable=control_vt;
    return (XcxLocalBackendPair){address(p)+CONTROL_BYTES,address(p)};
}
int xcx_local_backend_create(int enabled,Cpu *c,XcxLocalProvider *provider,XcxLocalControl *handle,XcxLocalBackendPair *out) {
    if (!enabled || !c || kern_cpu()!=c || !c->thread || !provider || !handle || !out || !backend_vt ||
        atomic_load_explicit(&backend.initialized,memory_order_acquire)) return 0;
    uint64_t thread=plat_thread_id();XcxLocalSnapshot s;XcxLocalControlSnapshot cached;
    if (!thread || xcx_local_snapshot(provider,thread,&s)!=1 || s.state!=1 || s.listener ||
        !((s.local_peer==1 && s.remote_peer==2)||(s.local_peer==2 && s.remote_peer==1)) ||
        xcx_local_control_snapshot(handle,&cached)!=1 || cached.detached || cached.close_requested ||
        cached.provider.local_peer!=s.local_peer || cached.provider.remote_peer!=s.remote_peer) return 0;
    const uint64_t required[]={MAIN(0xbf7a48),MAIN(0xc019f0),WEAK_LOCK,WEAK_RELEASE,SHARED_RELEASE,
        MAIN(0xc07b80),MAIN(0xc07ac0),MAIN(0xc078f0),MAIN(0xc07b20),MAIN(0xc07bd0),MAIN(0xba6020)};
    for (unsigned i=0;i<sizeof required/sizeof required[0];i++) if (!rt_dispatch_lookup(required[i])) return 0;
    if (xcx_local_control_retain(handle)!=1) return 0;
    backend.provider=provider;backend.control=handle;backend.cpu=c;backend.guest_thread=c->thread;
    backend.owner=thread;backend.local_id=s.local_peer;backend.remote_id=s.remote_peer;
    backend.backend=allocate(BACKEND_BYTES);backend.peer=allocate(RECORD_BYTES);
    backend.host=s.local_peer==1 ? allocate(RECORD_BYTES) : backend.peer;
    store64(object(backend.backend),backend_vt);
    uint32_t local=(uint32_t)s.local_peer;memcpy(object(backend.backend)+0x210,&local,4);
    store64(object(backend.peer),s.remote_peer);object(backend.peer)[8]=2;
    store64(object(backend.host),1);object(backend.host)[8]=2;
    store64(object(backend.backend)+0x2e0,backend.host.object);
    store64(object(backend.backend)+0x2e8,backend.host.control);
    control(backend.host)->weak=1; /* One replacement-owned cached weak pair. */
    control(backend.backend)->strong=1; /* Caller plus explicit runtime pin. */
    backend.receive_bytes=mem_kernel_alloc(XCX_LOCAL_PACKET_CAPACITY,16);
    backend.scratch_pair=mem_kernel_alloc(sizeof *backend.scratch_pair,8);*backend.scratch_pair=backend.peer;
    *out=backend.backend;
    atomic_store_explicit(&backend.initialized,1,memory_order_release);
    return 1;
}
int xcx_local_backend_configure(Cpu *c,XcxLocalSend send,void *send_context,XcxLocalBackendAdmit admit,void *admit_context) {
    if (!enter(c)) return 0;
    XcxLocalSnapshot s;int ok=send && snapshot(&s) && s.state==1;
    if (ok) { backend.send=send;backend.send_context=send_context;backend.admit=admit;backend.admit_context=admit_context; }
    leave();return ok;
}
int xcx_local_backend_configure_dispatch(Cpu *c,XcxLocalBackendDispatch dispatch,void *context) {
    if (!enter(c)) return 0;
    XcxLocalSnapshot s;int ok=snapshot(&s) && s.state==1;
    if (ok) { backend.dispatch=dispatch;backend.dispatch_context=context; }
    leave();return ok;
}
int xcx_local_backend_install_context(Cpu *c,XcxLocalBackendPair *owned) {
    if (!owned || !enter(c)) return 0;
    XcxLocalSnapshot s;NativeControl ctl;uint64_t marker;
    int ok=!backend.context.object && !backend.context.control && snapshot(&s) &&
        s.state==1 && !s.listener && owned->object && owned->control &&
        readable(owned->object,&marker,sizeof marker) &&
        readable(owned->control,&ctl,sizeof ctl) && ctl.strong>=0 && ctl.weak>=0 &&
        readable(ctl.vtable+0x10,&marker,sizeof marker) && rt_dispatch_lookup(marker);
    if (ok) {
        backend.context=*owned;
        memcpy(object(backend.backend)+0x278,owned,sizeof *owned);
        *owned=(XcxLocalBackendPair){0};
    }
    leave();return ok;
}
int xcx_local_backend_connect(Cpu *c) {
    if (!enter(c)) return 0;
    int result=backend.send ? xcx_local_connect(backend.provider,backend.owner) : 0;
    (void)xcx_local_control_service(backend.control,backend.owner);leave();return result;
}
int xcx_local_backend_stage_start(Cpu *c) {
    if (!enter(c)) return 0;
    int result=xcx_local_stage_start(backend.provider,backend.owner);
    (void)xcx_local_control_service(backend.control,backend.owner);leave();return result;
}
int xcx_local_backend_admit_peer(Cpu *c) {
    if (!enter(c)) return 0;
    int result=xcx_local_admit_peer(backend.provider,backend.owner);
    (void)xcx_local_control_service(backend.control,backend.owner);leave();return result;
}
int xcx_local_backend_receive(Cpu *c,uint64_t peer,uint64_t sequence,uint64_t source,uint64_t now,const void *bytes,size_t size) {
    if (!enter(c)) return 0;
    int result=0;Pending *slot=NULL;
    if (peer==backend.remote_id && bytes && size<=XCX_LOCAL_PACKET_CAPACITY && admission(bytes,size,source,now,0)) {
        for (unsigned i=0;i<XCX_LOCAL_QUEUE_CAPACITY;i++) {
            Pending *p=&backend.pending[i];
            if (!p->used || p->source_ms>now || now-p->source_ms>XCX_LOCAL_MAX_AGE_MS) { slot=p;break; }
        }
        if (slot && (result=xcx_local_receive(backend.provider,backend.owner,peer,sequence,source,now,bytes,size))==1) {
            slot->source_ms=source;slot->size=size;memcpy(slot->bytes,bytes,size);slot->used=1;
        }
    }
    if (result!=1) reject();leave();return result;
}
static int emit(void *context,uint64_t listener,unsigned event,uint64_t peer,const void *bytes,size_t size) {
    Cpu *c=context;
    if (!healthy(c) || peer!=backend.remote_id || !listener) return emit_refused("emit owner/peer/listener",event,peer);
    XcxLocalSnapshot s;if (!snapshot(&s) || s.listener!=listener) return emit_refused("emit listener snapshot",event,listener);
    if (event==XCX_LOCAL_READY) (void)native(c,MAIN(0xc07b80),1,listener,0,0,0);
    else if (event==XCX_LOCAL_PEER) {
        (void)native(c,MAIN(0xc07ac0),3,listener,address(backend.scratch_pair),1,0);
        for (unsigned off=0x30;off<0x60;off+=8) if (!load64(object(backend.peer)+off)) return emit_refused("peer child absent",event,off);
    } else if (event==XCX_LOCAL_PEER_REMOVED) {
        object(backend.peer)[8]=3;
        (void)native(c,MAIN(0xc07b20),3,listener,address(backend.scratch_pair),3,0);
        uint64_t raw=load64(object(backend.peer)+0x38);int64_t strong;
        if (raw) {
            if (!readable(raw+8,&strong,8) || strong!=-1) return emit_refused("removed child still owned",event,raw);
            (void)native(c,MAIN(0xba6020),2,address(backend.scratch_pair),2,0,0);
        }
        if (!children_empty(backend.peer)) return emit_refused("removed children retained",event,0);
    } else if (event==XCX_LOCAL_CLOSED) {
        if (!children_empty(backend.peer)) return emit_refused("closed children retained",event,0);
        (void)native(c,MAIN(0xc07bd0),1,listener,0,0,0);
        memset(backend.pending,0,sizeof backend.pending);backend.response.used=1;
    } else if (event==XCX_LOCAL_DATA) {
        Pending *p=NULL;
        for (unsigned i=0;i<XCX_LOCAL_QUEUE_CAPACITY;i++) if (backend.pending[i].used &&
            backend.pending[i].size==size && !memcmp(backend.pending[i].bytes,bytes,size)) { p=&backend.pending[i];break; }
        if (!p) return emit_refused("data pending tuple absent",event,size);
        p->used=0;
        /* Consume the exact request/response tuple before any native callback. */
        uint64_t now=kern_now_ns()/1000000;
        if (now<backend.now_ms || !admission(bytes,size,p->source_ms,now,1)) { reject();return 1; }
        memcpy(backend.receive_bytes,bytes,size);
        backend.replace_size=0;backend.in_before=1;
        int before=dispatch_bracket(c,peer,backend.receive_bytes,size,XCX_LOCAL_BACKEND_DISPATCH_BEFORE,0);
        backend.in_before=0;
        /* The BEFORE owner may substitute the carrier's roster-only view when
           only its property section failed PRE (see dispatch_replace). */
        if (before && backend.replace_size) size=backend.replace_size;
        if (!before) {
            reject();return emit_refused("data dispatch before refused",event,size);
        }
        uint64_t consumed=native(c,MAIN(0xc078f0),4,listener,address(backend.scratch_pair),
            address(backend.receive_bytes),address(backend.receive_bytes)+size);
        int dispatched=dispatch_bracket(c,peer,backend.receive_bytes,size,
            XCX_LOCAL_BACKEND_DISPATCH_AFTER,consumed==size);
        if (!dispatched) { reject();return emit_refused("data dispatch after refused",event,consumed); }
        if (consumed!=size) return emit_refused("native data consumed size",event,consumed);
        atomic_fetch_add_explicit(&backend.packets,1,memory_order_relaxed);
    } else return emit_refused("unknown provider event",event,0);
    atomic_fetch_add_explicit(&backend.callbacks,1,memory_order_relaxed);
    return !atomic_load_explicit(&backend.faulted,memory_order_acquire);
}
int xcx_local_backend_dispatch_replace(const void *bytes,size_t size) {
    if (!backend.in_before || !bytes || !size || size>XCX_LOCAL_PACKET_CAPACITY) return 0;
    memcpy(backend.receive_bytes,bytes,size);backend.replace_size=size;return 1;
}
int xcx_local_backend_pump(Cpu *c,uint64_t now) {
    if (!enter(c)) return 0;
    if (now<backend.now_ms) { fail();leave();return 0; }
    backend.now_ms=now;
    int result=xcx_local_control_service(backend.control,backend.owner);
    if (result==1) result=xcx_local_pump(backend.provider,backend.owner,now,emit,c);
    if (result<0) fail();
    (void)xcx_local_control_service(backend.control,backend.owner);leave();return result;
}
int xcx_local_backend_status(XcxLocalBackendStatus *out) {
    if (!out || !atomic_load_explicit(&backend.initialized,memory_order_acquire)) return 0;
    memset(out,0,sizeof *out);
    if (xcx_local_control_snapshot(backend.control,&out->control)!=1) return 0;
    out->backend=backend.backend;out->peer=backend.peer;out->host=backend.host;out->owner_thread=backend.owner;
    out->callbacks=atomic_load_explicit(&backend.callbacks,memory_order_relaxed);
    out->packets=atomic_load_explicit(&backend.packets,memory_order_relaxed);
    out->rejected=atomic_load_explicit(&backend.rejected,memory_order_relaxed);
    out->faulted=atomic_load_explicit(&backend.faulted,memory_order_acquire);
    out->retired=atomic_load_explicit(&backend.retired,memory_order_acquire);return 1;
}
int xcx_local_backend_request_close(void) {
    return atomic_load_explicit(&backend.initialized,memory_order_acquire) ? xcx_local_control_request_close(backend.control) : 0;
}
int xcx_local_backend_retire(Cpu *c,int released) {
    if (!released || !enter(c)) return 0;
    XcxLocalSnapshot s;int ok=snapshot(&s) && s.done && s.state==4 && !s.in_callback && !s.listener &&
        __atomic_load_n(&control(backend.backend)->strong,__ATOMIC_ACQUIRE)==0 &&
        __atomic_load_n(&control(backend.backend)->weak,__ATOMIC_ACQUIRE)==0 &&
        __atomic_load_n(&control(backend.peer)->strong,__ATOMIC_ACQUIRE)==0 && children_empty(backend.peer) &&
        __atomic_load_n(&control(backend.host)->strong,__ATOMIC_ACQUIRE)==0 && children_empty(backend.host) &&
        __atomic_load_n(&control(backend.host)->weak,__ATOMIC_ACQUIRE)==1 &&
        (backend.peer.control==backend.host.control || __atomic_load_n(&control(backend.peer)->weak,__ATOMIC_ACQUIRE)==0);
    {   /* V442 readout: the terms the retirement waits for. */
        static long long logged=-1;
        long long key=(long long)(s.done|s.state<<1|s.in_callback<<5|(s.listener!=0)<<6)|
            (long long)__atomic_load_n(&control(backend.backend)->strong,__ATOMIC_ACQUIRE)<<8|(long long)__atomic_load_n(&control(backend.backend)->weak,__ATOMIC_ACQUIRE)<<16|
            (long long)__atomic_load_n(&control(backend.peer)->strong,__ATOMIC_ACQUIRE)<<24|(long long)__atomic_load_n(&control(backend.host)->strong,__ATOMIC_ACQUIRE)<<32|
            (long long)__atomic_load_n(&control(backend.host)->weak,__ATOMIC_ACQUIRE)<<40|(long long)children_empty(backend.peer)<<48|(long long)children_empty(backend.host)<<49;
        if (key!=logged) { logged=key;
            rt_log("local backend retire: ok %d done %d state %d in-callback %d listener %d; backend strong %lld weak %lld; peer strong %lld children-empty %d; host strong %lld weak %lld children-empty %d",
                ok,(int)s.done,(int)s.state,(int)s.in_callback,s.listener!=0,
                (long long)__atomic_load_n(&control(backend.backend)->strong,__ATOMIC_ACQUIRE),(long long)__atomic_load_n(&control(backend.backend)->weak,__ATOMIC_ACQUIRE),
                (long long)__atomic_load_n(&control(backend.peer)->strong,__ATOMIC_ACQUIRE),children_empty(backend.peer),
                (long long)__atomic_load_n(&control(backend.host)->strong,__ATOMIC_ACQUIRE),(long long)__atomic_load_n(&control(backend.host)->weak,__ATOMIC_ACQUIRE),children_empty(backend.host)); }
    }
    if (!ok) { leave();return 0; }
    (void)native(c,SHARED_RELEASE,1,backend.backend.control,0,0,0);
    if (!atomic_load_explicit(&backend.deleted,memory_order_acquire) || atomic_load_explicit(&backend.faulted,memory_order_acquire)) { fail();leave();return 0; }
    (void)native(c,SHARED_RELEASE,1,backend.peer.control,0,0,0);
    if (backend.host.control!=backend.peer.control) (void)native(c,SHARED_RELEASE,1,backend.host.control,0,0,0);
    if (!atomic_load_explicit(&backend.record_deleted[0],memory_order_acquire) ||
        (backend.host.control!=backend.peer.control && !atomic_load_explicit(&backend.record_deleted[1],memory_order_acquire)) ||
        atomic_load_explicit(&backend.faulted,memory_order_acquire) || xcx_local_control_detach(backend.control,backend.owner,1)!=1) {
        fail();leave();return 0;
    }
    /* Keep our small C control reference for safe cached status after detach. */
    mem_kernel_free(backend.receive_bytes,XCX_LOCAL_PACKET_CAPACITY);
    mem_kernel_free(backend.scratch_pair,sizeof *backend.scratch_pair);
    atomic_store_explicit(&backend.retired,1,memory_order_release);leave();return 1;
}
