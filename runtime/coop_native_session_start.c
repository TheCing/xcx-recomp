#include "coop_native_session_start.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define SDK(x) (MOD_SDK_BASE+UINT64_C(x))
typedef XcxLocalOperationPair Pair;
/* Self-authored local-provider configuration, not downloaded game metadata.
   Only SSCN field four is present: the namespace consumed by 45cab0 before
   our full-start replacement. All other optional fields remain absent. */
typedef struct LocalNamespaceConfig {
    uint32_t root_offset;
    char identifier[4];
    uint16_t vtable_size,table_size,fields[4];
    int32_t table_distance;
    uint32_t string_offset,string_length;
    char namespace_name[16];
} LocalNamespaceConfig;
_Static_assert(sizeof(LocalNamespaceConfig)==48,"local SSCN size");
_Static_assert(offsetof(LocalNamespaceConfig,table_distance)==20,"local SSCN root");
static void namespace_config_init(LocalNamespaceConfig *config) {
    *config=(LocalNamespaceConfig){.root_offset=20,.identifier={'S','S','C','N'},
        .vtable_size=12,.table_size=8,.fields={0,0,0,4},.table_distance=12,
        .string_offset=4,.string_length=9,.namespace_name="xcx-local"};
}
typedef struct Scratch {
    Pair result, backend, adapter;
    uint64_t callable[4], search[8], join_parameter;
    char name[24];
    LocalNamespaceConfig config;
} Scratch;
static Scratch *scratch;
static XcxNativeSessionStatus state;
static XcxLocalControl *handle;
static Pair backend_pin, session_pin, operation_pin;
static atomic_uint enabled;
static _Thread_local int armed;
static _Thread_local Cpu *armed_cpu;
static Cpu *owner_cpu;
static void *owner_guest_thread;
static int wanted_host;
static const char *preflight_reason;

static int read_at(uint64_t a,void *out,size_t n) {
    return a>=0x10000 && a<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-a && plat_mem_read(a,out,n);
}
static int pointer(uint64_t p) { return p>=0x10000 && p<RT_ADDRESS_LIMIT && !(p&7); }
static uint64_t field(uint64_t p,unsigned off) {
    uint64_t value=0;
    if (pointer(p)) (void)read_at(p+off,&value,sizeof value);
    return value;
}
static int owner(void) { return state.owner_thread && state.owner_thread==plat_thread_id(); }
static int native(uint64_t p) { return p && rt_dispatch_lookup(p)!=NULL; }
static uint64_t call1(Cpu *c,uint64_t fn,uint64_t a) { return rt_call(c,fn,1,a); }
static uint64_t call2(Cpu *c,uint64_t fn,uint64_t a,uint64_t b) { return rt_call(c,fn,2,a,b); }
static uint64_t call3(Cpu *c,uint64_t fn,uint64_t a,uint64_t b,uint64_t d) { return rt_call(c,fn,3,a,b,d); }
static int pin(Cpu *c,uint64_t control) {
    return pointer(control) && call1(c,MAIN(0x1732d30),control)==control;
}
static void release(Cpu *c,Pair *pair) {
    uint64_t control=pair->control;
    *pair=(Pair){0};
    if (control) (void)call1(c,SDK(0x5b7970),control);
}
static void fail(unsigned stage) {
    state.faulted=stage;
    (void)xcx_local_control_request_close(handle);
    rt_log("coop native session start failed stage=%u session=%llx",stage,(unsigned long long)state.session);
}
static int preflight(void) {
    static const uint32_t functions[]={0x45cab0,0x45d180,0x4dd2ec,0x3bcd08,
        0xc072f0,0xbeb6a8,0xbeb9c0,0xbebc30,0xbb0664,0xbb0c70,0xbb0fc0,
        0xba2dc4,0xba3080,0xc07714,0x160900,0x17322b0,0x17322c0,0x1732d30};
    for (unsigned i=0;i<sizeof functions/sizeof functions[0];i++)
        if (!native(MAIN(0)+functions[i])) return 0;
    if (!native(SDK(0x5b7970)) || !native(SDK(0x5b7950))) return 0;
    uint64_t allocator=MAIN(0x1d81d78),vt=field(allocator,0);
    if (!native(field(vt,0x10))) return 0;
    for (unsigned i=0;i<4;i++) {
        uint64_t control_vt=field(MAIN(0x1d5a2b0)+8*i,0)+0x10;
        if (!native(field(control_vt,0x10)) || !native(field(control_vt,0x20))) return 0;
    }
    return 1;
}
/* 45d034(1) constructs 44348c, which tail-calls the real pool initializer
   455eec before either full-start hook. Before that call, only the exact empty
   offline constructor state may lack capacity. No pool is initialized here. */
static int peer_pool_preflight(uint64_t controller,uint64_t pool,int before_activation) {
    uint32_t counts[2];
    if (!pointer(pool) || field(pool,0x10)!=controller ||
        !read_at(pool+0xe8,counts,sizeof counts)) return 0;
    if (counts[0]) {
        return counts[0]<=UINT32_MAX/32 && counts[1]<32*counts[0] &&
            pointer(field(pool,0xd0)) && pointer(field(pool,0xd8)) && pointer(field(pool,0xe0));
    }
    if (!before_activation || counts[1] || field(field(controller,0x10f0),0)!=MAIN(0x1c56c70)) return 0;
    static const unsigned offsets[]={0x18,0x20,0x30,0x38,0xd0,0xd8,0xe0};
    for (unsigned i=0;i<sizeof offsets/sizeof offsets[0];i++) {
        uint64_t value=0;
        if (!read_at(pool+offsets[i],&value,sizeof value) || value!=(i ? 0 : pool+0x20)) return 0;
    }
    return 1;
}
/* Read-only prerequisites for the original asynchronous outer completion.
   Never equate a queued command with successful activation. */
static int capacity_preflight(uint64_t controller) {
    preflight_reason="controller/world/context binding";
    uint64_t root=field(MAIN(0x1e0cc48),0),scene=field(root,0x78);
    uint64_t environment=field(controller,8),app=field(MAIN(0x1ff39b8),0);
    uint64_t pool=field(MAIN(0x1dfc980),0);
    if (field(controller,0)!=MAIN(0x1c56bc0) || !pointer(root) || !pointer(scene) ||
        field(scene,0xcf0)!=controller || !pointer(field(scene,0xcf8)) ||
        !pointer(environment) || !pointer(app) || !pointer(field(app,0x18)) || !pointer(pool)) return 0;
    uint64_t tasks[2]={field(root,0x30),field(app,0x60)};
    for (unsigned i=0;i<2;i++) {
        preflight_reason=i?"application task vtable/cancel/done":"world task vtable/cancel/done";
        uint8_t flags[2];
        if (field(tasks[i],0)!=MAIN(0x1ca14d8) || !read_at(tasks[i]+8,flags,2) || flags[0] || flags[1]) return 0;
    }
    uint32_t world_count=0,counts[2]={0},listener_mask=0;
    preflight_reason="world command ring capacity/read";
    if (!read_at(environment+0xc98,&world_count,4) || world_count>=64) return 0;
    preflight_reason="controller command pool free/used counts";
    if (!read_at(controller+0x83f4,counts,sizeof counts) || !counts[0] || counts[0]>256 ||
        counts[1]>256 || counts[0]+counts[1]!=256) return 0;
    preflight_reason="native peer pool capacity/read";
    if (!peer_pool_preflight(controller,pool,1)) return 0;
    preflight_reason="registered world kind2 recipient/mask";
    if (field(root,0xf0)!=controller+0x10d0 || !read_at(root+0xf8,&listener_mask,4) || !(listener_mask&2)) return 0;
    preflight_reason="controller command pool sentinels";
    uint16_t head=0,tail=0;
    if (!read_at(controller+0x21e2,&head,2) || !read_at(controller+0x21e4,&tail,2) ||
        head>256 || tail>256 || ((!head || !tail) && (head || tail || counts[1])) ||
        (!counts[1] && (head || tail))) return 0;
    preflight_reason="controller/world final coherence";
    return field(MAIN(0x1e0cc48),0)==root && field(root,0x78)==scene &&
        field(scene,0xcf0)==controller && field(controller,8)==environment;
}
/* This is the original native control-block allocation layout, using its
   actual allocator and control vtable. The original final destructor therefore
   returns memory to the same allocator; kernel allocations are never mixed in. */
static int allocate_native(Cpu *c,unsigned size,unsigned got,Pair *out) {
    uint64_t allocator=MAIN(0x1d81d78),vt=field(allocator,0);
    uint64_t address=call3(c,field(vt,0x10),allocator,(uint64_t)size+0x20,8);
    if (!pointer(address)) return 0;
    uint64_t control_vt=field(MAIN(0)+got,0)+0x10;
    uint64_t header[4]={control_vt,0,0,allocator};
    memcpy((void *)(uintptr_t)address,header,sizeof header);
    *out=(Pair){address+0x20,address};
    return 1;
}
static int publish(uint64_t session,unsigned offset,Pair pair) {
    uint64_t existing[2];
    if (!read_at(session+offset,existing,sizeof existing) || existing[0] || existing[1]) return 0;
    memcpy((void *)(uintptr_t)(session+offset),&pair,sizeof pair);
    return 1;
}
static int construct(Cpu *c,uint64_t session,int host) {
    uint64_t manager=field(session,0x38),context=field(manager,0x18),task=field(session,0x48);
    if (!pointer(context) || !pointer(task) || field(task,0)!=MAIN(0x1ca14d8)) return 0;
    uint8_t flags[2];
    if (!read_at(task+8,flags,2) || flags[0] || flags[1]) return 0;
    for (unsigned off=0x58;off<=0x88;off+=0x10)
        if (field(session,off) || field(session,off+8)) return 0;
    if (field(session,0x108) || field(session,0x110)) return 0;
    state.session_task=task;
    Pair adapter={0};
    if (!allocate_native(c,0x3f0,0x1d5a2b0,&adapter)) return 0;
    scratch->backend=backend_pin;
    (void)call3(c,MAIN(0xc072f0),adapter.object,context,(uint64_t)(uintptr_t)&scratch->backend);
    /* The freshly constructed adapter is transferred to the original session
       owner; all subsequent failures keep the ordinary close/destructor path. */
    if (!publish(session,0x58,adapter)) return 0;
    state.adapter=adapter.object;
    scratch->adapter=adapter;
    (void)call1(c,SDK(0x5b7950),backend_pin.control);
    if (!publish(session,0x108,backend_pin)) return 0;
    static const unsigned sizes[]={0x78,0xe0,0x90};
    static const unsigned constructors[]={0xbeb6a8,0xbb0664,0xba2dc4};
    for (unsigned i=0;i<3;i++) {
        Pair companion={0};
        if (!allocate_native(c,sizes[i],0x1d5a2b8+8*i,&companion)) return 0;
        (void)call2(c,MAIN(0)+constructors[i],companion.object,context);
        if (!publish(session,0x68+0x10*i,companion)) return 0;
        if (i==0) {
            (void)call2(c,MAIN(0xbeb9c0),companion.object,(uint64_t)(uintptr_t)&scratch->adapter);
            (void)call2(c,MAIN(0xbebc30),companion.object,session+0x28);
        } else if (i==1) {
            uint64_t backend_vt=field(backend_pin.object,0),getter=field(backend_vt,0x28);
            if (!native(getter) || call1(c,getter,backend_pin.object)!=state.local_peer) return 0;
            (void)call3(c,MAIN(0xbb0c70),companion.object,state.local_peer,(uint64_t)(uintptr_t)&scratch->adapter);
            (void)call2(c,MAIN(0xbb0fc0),companion.object,session+0x30);
        } else (void)call2(c,MAIN(0xba3080),companion.object,(uint64_t)(uintptr_t)&scratch->adapter);
    }
    /* The task queue copies this actual original callable. Its temporary owns
       a separately acquired strong reference and is destroyed natively. */
    if (!pin(c,operation_pin.control)) return 0;
    uint64_t callable_vt=MAIN(0)+(host?0x1c52890:0x1c52910);
    scratch->callable[0]=callable_vt;
    scratch->callable[1]=operation_pin.object;
    scratch->callable[2]=operation_pin.control;
    scratch->callable[3]=session;
    (void)call1(c,MAIN(0x17322b0),task+0x138);
    (void)call2(c,MAIN(0x160900),task+0x158,(uint64_t)(uintptr_t)scratch->callable);
    /* 160900 consumes/destroys the original temporary and changes its vtable
       to the empty callable. Follow that current vtable as the native caller
       does; using the old typed destructor would release the owner twice. */
    (void)call1(c,field(scratch->callable[0],0),(uint64_t)(uintptr_t)scratch->callable);
    (void)call1(c,MAIN(0x17322c0),task+0x138);
    (void)call2(c,MAIN(0xc07714),adapter.object,session);
    uint64_t count=field(adapter.object,0x60);
    if (count!=4 || field(adapter.object,0x80)!=session) return 0;
    state.constructed=1;
    return 1;
}
int xcx_native_session_start_register(int on) {
    if (!on) return 0;
    XcxLocalOperationFns f;
    if (!xcx_local_operation_register(1,&f)) return 0;
    if (!scratch) scratch=mem_kernel_alloc(sizeof *scratch,16);
    atomic_store_explicit(&enabled,1,memory_order_release);
    return 1;
}
int xcx_native_session_start_override(Cpu *c,int host) {
    if (!atomic_load_explicit(&enabled,memory_order_acquire) || !armed || !c ||
        !owner() || (host!=0)!=wanted_host) return 0;
    Cpu saved=*c;
    uint64_t session=c->x[0],output=c->x[8],pair[2];
    state.override_entered++;
    if (!pointer(output) || !read_at(output,pair,sizeof pair)) { fail(2);return 1; }
    /* Always return an owned failure-capable operation to the ordinary outer
       caller, so failure never becomes a null callable dereference. */
    if (!pin(c,operation_pin.control)) { fail(3);*c=saved;rt_fpcr_sync(c);return 1; }
    memcpy((void *)(uintptr_t)output,&operation_pin,sizeof operation_pin);
    if (state.override_entered!=1 || session!=field(state.controller,0x18) ||
        !pointer(field(state.controller,0x20))) { fail(4);goto done; }
    state.session=session;
    state.session_control=field(state.controller,0x20);
    if (!pin(c,state.session_control)) { fail(5);goto done; }
    session_pin=(Pair){session,state.session_control};
    if (field(field(state.controller,0x10f0),0)!=MAIN(0x1c55fe8) ||
        !peer_pool_preflight(state.controller,field(MAIN(0x1dfc980),0),0)) {
        rt_log("native session: original interface activation did not produce peer pool capacity");
        fail(7);goto done;
    }
    if (!construct(c,session,host)) fail(6);
done:
    *c=saved;rt_fpcr_sync(c);
    return 1;
}
int xcx_native_session_start_config_override(Cpu *c) {
    if (!atomic_load_explicit(&enabled,memory_order_acquire) || !armed || !wanted_host ||
        !c || c!=armed_cpu || !scratch || !state.attempted || state.override_entered ||
        c->x[30]!=MAIN(0x45cbbc) || !owner() || c->x[0]!=field(state.controller,8)) return 0;
    c->x[0]=(uint64_t)(uintptr_t)&scratch->config.table_distance;
    rt_log("native session: local provider SSCN namespace supplied to original host start");
    return 1;
}
int xcx_native_session_start_connection_override(Cpu *c) {
    if (!atomic_load_explicit(&enabled,memory_order_acquire) || !c ||
        !state.constructed || state.native_owners_released || !session_pin.control ||
        c->x[30]!=MAIN(0x3bd080) || c->x[19]!=state.session ||
        c->x[0]!=field(state.session,0x38) || c->x[0]!=field(MAIN(0x1ff39b8),0)) return 0;
    XcxLocalControlSnapshot snapshot={0};int64_t strong=-1;
    /* This application's original monitor describes its Nintendo connection.
       Only our explicitly retained local session uses the replacement
       provider's real connection state. The original close/cancel branch is
       still taken whenever that local connection is closed or uncertain. */
    int connected=c==owner_cpu && kern_cpu()==c && c->thread==owner_guest_thread && owner() &&
        !state.faulted && !state.close_requested &&
        read_at(session_pin.control+8,&strong,8) && strong>=0 &&
        xcx_local_control_snapshot(handle,&snapshot)==XCX_LOCAL_OK &&
        snapshot.provider.state==2 && !snapshot.provider.faulted && !snapshot.provider.done &&
        snapshot.operation!=2 && !snapshot.close_requested && !snapshot.detached;
    c->x[0]=(uint64_t)connected;return 1;
}
int xcx_native_session_start_request(Cpu *c,uint64_t controller,int host,
    XcxLocalControl *control,uint64_t backend,uint64_t backend_control,uint64_t local_peer) {
    if (!atomic_load_explicit(&enabled,memory_order_acquire) || !c || !control || !scratch ||
        state.attempted || !pointer(controller) || !pointer(backend) || !pointer(backend_control) ||
        (local_peer!=1 && local_peer!=2)) return 0;
    if (field(controller,0x18) || field(controller,0x20)) {
        rt_log("native session: start preflight refused: existing controller session");return 0;
    }
    /* READY uses the backend's owned service context directly. Do not enter
       either ordinary wrapper until the local provider has supplied it. */
    uint64_t messaging=field(backend,0x278),messaging_control=field(backend,0x280);
    int64_t messaging_owners=-1;
    if (!pointer(messaging) || !pointer(messaging_control) ||
        !read_at(messaging_control+8,&messaging_owners,8) || messaging_owners<0) {
        rt_log("native session: start preflight refused: provider messaging context absent");return 0;
    }
    if (!preflight()) {
        rt_log("native session: start preflight refused: native dispatch/allocator/control vtable");return 0;
    }
    if (!capacity_preflight(controller)) {
        rt_log("native session: start preflight refused: %s",preflight_reason);return 0;
    }
    Cpu saved=*c;
    state=(XcxNativeSessionStatus){.attempted=1,.controller=controller,
        .backend=backend,.owner_thread=plat_thread_id(),.local_peer=local_peer};
    owner_cpu=c;owner_guest_thread=c->thread;
    handle=control;wanted_host=host!=0;
    if (!pin(c,backend_control)) { fail(1);goto done; }
    backend_pin=(Pair){backend,backend_control};
    if (!xcx_local_operation_create(1,control,&operation_pin)) { fail(1);goto done; }
    state.operation=operation_pin.object;state.operation_control=operation_pin.control;
    memset(scratch,0,sizeof *scratch);
    memcpy(scratch->name,"XCX local",10);
    namespace_config_init(&scratch->config);
    c->x[8]=(uint64_t)(uintptr_t)&scratch->result;
    armed_cpu=c;armed=1;
    if (host) (void)rt_call(c,MAIN(0x45cab0),4,controller,UINT64_C(4),(uint64_t)(uintptr_t)scratch->name,UINT64_C(0));
    else (void)call3(c,MAIN(0x45d180),controller,(uint64_t)(uintptr_t)scratch->search,(uint64_t)(uintptr_t)&scratch->join_parameter);
    armed=0;armed_cpu=NULL;
    /* The outer API returns its own operation owner. This module already holds
       the creation owner, so release only that returned copy. */
    if (scratch->result.control) release(c,&scratch->result);
    if (!state.override_entered || !state.constructed) fail(7);
    release(c,&backend_pin);
done:
    armed=0;*c=saved;rt_fpcr_sync(c);
    return state.constructed && !state.faulted ? 1 : -1;
}
int xcx_native_session_start_close(Cpu *c) {
    if (!c || !state.attempted || !owner() || state.native_owners_released) return 0;
    (void)xcx_local_control_request_close(handle);
    if (state.close_requested) return 1;
    state.close_requested=1;
    Cpu saved=*c;
    if (field(state.controller,0x18)==state.session && state.session)
        (void)call1(c,MAIN(0x4dd2ec),state.controller);
    *c=saved;rt_fpcr_sync(c);return 1;
}
int xcx_native_session_start_status(Cpu *c,XcxNativeSessionStatus *out) {
    if (!c || !out || !state.attempted || !owner()) return 0;
    Cpu saved=*c;
    state.attached=state.session && field(state.controller,0x18)==state.session;
    state.ready=state.attached && call1(c,MAIN(0x3bcd08),state.session)==1;
    uint8_t done=0;
    if (!state.native_owners_released && state.session_task) (void)read_at(state.session_task+9,&done,1);
    state.session_task_done=done;
    (void)read_at(state.controller+0x83f8,&state.controller_pending,4);
    (void)read_at(state.controller+0x92b0,&state.participant_count,4);
    (void)read_at(state.controller+0x92b8,&state.participant_slot,4);
    uint64_t environment=field(state.controller,8);
    (void)read_at(environment+0xc98,&state.world_pending,4);
    *out=state;*c=saved;rt_fpcr_sync(c);return 1;
}
int xcx_native_session_start_retire(Cpu *c) {
    if (!c || !state.attempted || !owner()) return 0;
    if (state.native_owners_released) return 1;
    XcxNativeSessionStatus sample;
    if (!xcx_native_session_start_status(c,&sample) || !state.close_requested || sample.attached ||
        !sample.session_task_done || !session_pin.control || !operation_pin.control) return 0;
    int64_t session_owners=-2,operation_owners=-2;
    int counted=read_at(session_pin.control+8,&session_owners,8) && read_at(operation_pin.control+8,&operation_owners,8);
    {   /* V442 readout: who still holds the original session and operation objects when the close waits here. */
        static int64_t logged[2]={-9,-9};
        if (logged[0]!=session_owners || logged[1]!=operation_owners) {
            logged[0]=session_owners;logged[1]=operation_owners;
            rt_log("native session retire: other owners of the original session object %lld, of the operation %lld (0 and 0 are needed before our own references are released)",
                (long long)session_owners,(long long)operation_owners);
        }
    }
    if (!counted || session_owners!=0 || operation_owners!=0) return 0;
    Cpu saved=*c;
    release(c,&session_pin);
    release(c,&operation_pin);
    release(c,&backend_pin);
    state.native_owners_released=1;
    *c=saved;rt_fpcr_sync(c);return 1;
}
