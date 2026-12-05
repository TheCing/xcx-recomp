#include "coop_local_subscription.h"
#include "coop_local_gsm.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define SHARED_RELEASE (MOD_SDK_BASE+UINT64_C(0x5b7970))
typedef struct Pair { uint64_t object,control; } Pair;
typedef struct CancelOwner {
    uint64_t control_vtable;
    int64_t strong,weak;
    uint64_t reserved,object_vtable,magic;
} CancelOwner;
typedef struct Scratch {
    uint64_t callbacks[2][3];
    Pair cancel,result,message;
    unsigned char delivery[0x60];
} Scratch;
static struct {
    Cpu *cpu;void *thread;
    uint64_t owner,topic,allocator,context,topic_pair[2],subscriber,subscriber_control;
    uint64_t deliveries,*vtables;
    CancelOwner *cancel;
    Scratch *scratch;
    unsigned cloned,subscribed,bound,ready_queued,initial_queued,releasing;
    atomic_uint configured,canceled,faulted,retired,disposed,deleted;
    atomic_flag busy;
} subscription={.busy=ATOMIC_FLAG_INIT};
static const uint64_t MAGIC=UINT64_C(0x5843585355425331);
_Static_assert(sizeof(CancelOwner)==0x30,"native cancel control/object layout");

static uint64_t address(const void *p) { return (uint64_t)(uintptr_t)p; }
static int pointer(uint64_t p) { return p>=0x10000 && p<RT_ADDRESS_LIMIT && !(p&7); }
static int read_at(uint64_t a,void *out,size_t n) {
    return a>=0x10000 && a<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-a && plat_mem_read(a,out,n);
}
static uint64_t field(uint64_t a,unsigned off) {
    uint64_t v=0;if (pointer(a)) (void)read_at(a+off,&v,8);return v;
}
static void fail(void) {
    atomic_store_explicit(&subscription.faulted,1,memory_order_release);
    atomic_store_explicit(&subscription.canceled,1,memory_order_release);
}
static int owner(Cpu *c) {
    return atomic_load_explicit(&subscription.configured,memory_order_acquire) && c &&
        c==subscription.cpu && kern_cpu()==c && c->thread==subscription.thread &&
        plat_thread_id()==subscription.owner && !atomic_load_explicit(&subscription.retired,memory_order_acquire);
}
static int enter(Cpu *c) {
    if (!owner(c)) return 0;
    if (atomic_flag_test_and_set_explicit(&subscription.busy,memory_order_acquire)) { fail();return 0; }
    return 1;
}
static void leave(void) { atomic_flag_clear_explicit(&subscription.busy,memory_order_release); }
static uint64_t native(Cpu *c,uint64_t fn,unsigned n,uint64_t a,uint64_t b,uint64_t d,uint64_t e) {
    Cpu saved=*c;uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
    uint64_t result=rt_call(c,fn,(int)n,a,b,d,e);
    *c=saved;rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);rt_fpcr_sync(c);return result;
}
static int active(void) {
    return !atomic_load_explicit(&subscription.canceled,memory_order_acquire) &&
        !atomic_load_explicit(&subscription.faulted,memory_order_acquire);
}
static void empty_future(Cpu *c) {
    unsigned char bytes[40];
    if (!pointer(c->x[8]) || !read_at(c->x[8],bytes,sizeof bytes) ||
        !rt_dispatch_lookup(MAIN(0x1046a40))) return;
    uint64_t out=c->x[8];
    memset((void *)(uintptr_t)out,0,sizeof bytes);
    /* Zero cancel and result pairs are native-supported. Aliasing the empty
       result at out+18 is harmless: the constructor moves and restores zeros. */
    (void)native(c,MAIN(0x1046a40),4,out,out,0,out+0x18);
}
static int binding(void) {
    uint64_t pair[2];int64_t strong;
    return subscription.bound && read_at(subscription.subscriber_control+8,&strong,8) && strong>=0 &&
        subscription.topic==subscription.subscriber+0xd0 &&
        read_at(subscription.topic,pair,sizeof pair) && !memcmp(pair,subscription.topic_pair,sizeof pair) &&
        field(subscription.subscriber,0xc8)==subscription.context;
}
/* Native cancellation can arrive during foreign teardown. This callback only
   posts an atomic cancellation and never touches the subscriber or provider.
   Its caller's genuine weak lock keeps this cancel object alive. */
static void cancel_abi(Cpu *c) {
    CancelOwner *p=subscription.cancel;
    if (!p || atomic_load_explicit(&subscription.deleted,memory_order_acquire) ||
        c->x[0]!=address(p)+0x20 || c->x[1]!=1 || p->magic!=MAGIC ||
        p->object_vtable!=address(subscription.vtables) ||
        __atomic_load_n(&p->strong,__ATOMIC_ACQUIRE)<0) { fail();c->x[0]=0;return; }
    atomic_store_explicit(&subscription.canceled,1,memory_order_release);c->x[0]=0;
}
static int final_control(Cpu *c) {
    CancelOwner *p=subscription.cancel;
    return owner(c) && subscription.releasing && p && c->x[0]==address(p) &&
        !atomic_load_explicit(&subscription.deleted,memory_order_acquire) && p->magic==MAGIC &&
        p->control_vtable==address(subscription.vtables+1) &&
        __atomic_load_n(&p->strong,__ATOMIC_ACQUIRE)==-1;
}
static void dispose_abi(Cpu *c) {
    if (!final_control(c) || atomic_exchange_explicit(&subscription.disposed,1,memory_order_acq_rel)) fail();
    c->x[0]=0;
}
static void delete_abi(Cpu *c) {
    if (!final_control(c) || !atomic_load_explicit(&subscription.disposed,memory_order_acquire)) { fail();c->x[0]=0;return; }
    int64_t weak=__atomic_load_n(&subscription.cancel->weak,__ATOMIC_ACQUIRE);
    if ((weak!=0 && weak!=-1) || atomic_exchange_explicit(&subscription.deleted,1,memory_order_acq_rel)) { fail();c->x[0]=0;return; }
    mem_kernel_free(subscription.cancel,sizeof *subscription.cancel);c->x[0]=0;
}
int xcx_local_subscription_register(int enabled) {
    if (!enabled) return 0;
    if (!subscription.vtables) {
        subscription.vtables=mem_kernel_alloc(6*8,8);
        subscription.vtables[0]=hostfn_register("local GSM subscription cancel",cancel_abi);
        subscription.vtables[3]=hostfn_register("local GSM subscription dispose",dispose_abi);
        subscription.vtables[5]=hostfn_register("local GSM subscription final weak delete",delete_abi);
    }
    return 1;
}
int xcx_local_subscription_configure(Cpu *c,uint64_t topic,uint64_t allocator,uint64_t context) {
    if (!subscription.vtables || !c || kern_cpu()!=c || !c->thread || !pointer(topic) ||
        !pointer(allocator) || !pointer(context) || topic<0x100d0) return 0;
    if (atomic_load_explicit(&subscription.configured,memory_order_acquire))
        return owner(c) && subscription.topic==topic && subscription.allocator==allocator && subscription.context==context;
    uint64_t pair[2];uint32_t tid=plat_thread_id();
    if (!tid || !read_at(topic,pair,16) || !pointer(pair[0]) || !pointer(pair[1]) ||
        field(topic-0xd0,0xc8)!=context) return 0;
    const uint32_t functions[]={0x1046a40,0x1046bc0,0x1732d30,0x101ddc4,
        0x4da1d0,0x4dc42c,0x4da248,0x4dc508,0x4da318,0x4dc5d8};
    for (unsigned i=0;i<sizeof functions/sizeof functions[0];i++)
        if (!rt_dispatch_lookup(MAIN(0)+functions[i])) return 0;
    if (!rt_dispatch_lookup(SHARED_RELEASE)) return 0;
    subscription.cpu=c;subscription.thread=c->thread;subscription.owner=tid;
    subscription.topic=topic;subscription.allocator=allocator;subscription.context=context;
    memcpy(subscription.topic_pair,pair,16);subscription.subscriber=topic-0xd0;
    subscription.cancel=mem_kernel_alloc(sizeof *subscription.cancel,8);
    subscription.cancel->control_vtable=address(subscription.vtables+1);
    subscription.cancel->object_vtable=address(subscription.vtables);subscription.cancel->magic=MAGIC;
    subscription.scratch=mem_kernel_alloc(sizeof *subscription.scratch,16);
    subscription.scratch->cancel=(Pair){address(subscription.cancel)+0x20,address(subscription.cancel)};
    atomic_store_explicit(&subscription.configured,1,memory_order_release);return 1;
}
int xcx_local_subscription_override(Cpu *c) {
    if (!c) return 0;
    unsigned configured=atomic_load_explicit(&subscription.configured,memory_order_acquire);
    int exact=configured && c->x[0]==subscription.topic;
    if (!exact && !xcx_local_gsm_owns_topic(c,c->x[0])) return 0;
    if (!exact) {
        xcx_local_gsm_fault();empty_future(c);return 1;
    }
    /* The intercepted service is exclusive to this local topic. Failures are
       handled locally, never sent into the absent Nintendo service graph. */
    unsigned char original[40];
    int shape=c->x[30]==MAIN(0x4d9a08) && c->x[8]==c->sp+8 &&
        c->x[1]==c->sp+0x60 && c->x[2]==c->sp+0x30 && read_at(c->x[8],original,sizeof original);
    if (!enter(c)) {
        fail();xcx_local_gsm_fault();
        if (shape) empty_future(c);
        return 1;
    }
    uint64_t first[5],second[5],after[5];
    int ok=active() && !subscription.subscribed && shape && read_at(c->x[1],first,sizeof first) &&
        read_at(c->x[2],second,sizeof second) && first[0]==MAIN(0x1c5b418) && second[0]==MAIN(0x1c5b6e8) &&
        first[1]==subscription.allocator && second[1]==subscription.allocator &&
        first[2]==subscription.subscriber && second[2]==subscription.subscriber &&
        first[4]==c->x[1] && second[4]==c->x[2] && field(subscription.subscriber,0xc8)==subscription.context;
    if (ok) {
        (void)native(c,MAIN(0x4da1d0),2,c->x[1],address(subscription.scratch->callbacks[0]),0,0);
        subscription.cloned=1;
        (void)native(c,MAIN(0x4dc42c),2,c->x[2],address(subscription.scratch->callbacks[1]),0,0);
        subscription.cloned=2;
        ok=subscription.scratch->callbacks[0][0]==MAIN(0x1c5b470) &&
            subscription.scratch->callbacks[1][0]==MAIN(0x1c5b740) &&
            subscription.scratch->callbacks[0][1]==subscription.allocator &&
            subscription.scratch->callbacks[1][1]==subscription.allocator &&
            subscription.scratch->callbacks[0][2]==subscription.subscriber &&
            subscription.scratch->callbacks[1][2]==subscription.subscriber &&
            read_at(c->x[1],after,sizeof after) && !memcmp(after,first,sizeof first) &&
            read_at(c->x[2],after,sizeof after) && !memcmp(after,second,sizeof second);
    }
    if (ok) {
        (void)native(c,MAIN(0x1046a40),4,c->x[8],address(&subscription.scratch->cancel),1,address(&subscription.scratch->result));
        subscription.subscribed=1;
    } else {
        fail();xcx_local_gsm_fault();
        /* The genuine caller's output is a stack future; an empty future has
           no callbacks, no weak owner and cannot report completion. */
        if (shape) empty_future(c);
    }
    leave();return 1;
}
int xcx_local_subscription_bind_owner(Cpu *c,uint64_t subscriber,uint64_t control) {
    if (!enter(c)) return 0;
    int ok=active() && subscription.subscribed && subscriber==subscription.subscriber && pointer(control);
    if (ok && subscription.bound) ok=control==subscription.subscriber_control && binding();
    else if (ok) {
        ok=field(subscriber,0xc8)==subscription.context && native(c,MAIN(0x1732d30),1,control,0,0,0)==control;
        if (ok) { subscription.subscriber_control=control;subscription.bound=1;ok=binding(); }
    }
    if (!ok) fail();leave();return ok;
}
static int invoke_callback(Cpu *c,unsigned which,uint64_t result) {
    uint64_t *callback=subscription.scratch->callbacks[which],count=0,after=0;
    const uint64_t expected_vt=MAIN(0)+(which?0x1c5b740:0x1c5b470);
    const uint64_t expected_fn=MAIN(0)+(which?0x4dc5d8:0x4da318);
    if (callback[0]!=expected_vt || field(callback[0],0x40)!=expected_fn ||
        !read_at(subscription.subscriber+0xb8,&count,8) || count>=1024) return 0;
    (void)native(c,expected_fn,2,address(callback),result,0,0);
    return read_at(subscription.subscriber+0xb8,&after,8) && after==count+1;
}
int xcx_local_subscription_ready(Cpu *c) {
    if (!enter(c)) return 0;
    uint32_t phase=0;int ok=active() && binding() && subscription.initial_queued;
    if (ok && !subscription.ready_queued) {
        ok=read_at(subscription.subscriber+0x140,&phase,4) && phase==1;
        if (ok) { subscription.ready_queued=1;ok=invoke_callback(c,1,0); }
    }
    if (!ok) fail();leave();return ok;
}
static int receive(Cpu *c,uint64_t message,uint64_t control,int initial) {
    if (!enter(c)) return 0;
    uint32_t phase=0;int pinned=0,ok=active() && binding() && pointer(message) && pointer(control) &&
        read_at(subscription.subscriber+0x140,&phase,4) &&
        (initial ? phase==1 && !subscription.ready_queued && !subscription.initial_queued : phase==2 && subscription.ready_queued);
    if (ok) ok=pinned=native(c,MAIN(0x1732d30),1,control,0,0,0)==control;
    if (ok) {
        subscription.scratch->message=(Pair){message,control};
        ok=(native(c,MAIN(0x101ddc4),1,address(&subscription.scratch->message),0,0,0)&1)!=0;
        if (ok) {
            if (initial) subscription.initial_queued=1;
            memset(subscription.scratch->delivery,0,sizeof subscription.scratch->delivery);
            memcpy(subscription.scratch->delivery+0x50,&subscription.scratch->message,16);
            ok=invoke_callback(c,0,address(subscription.scratch->delivery));
            if (ok) subscription.deliveries++;else fail();
        }
    }
    if (pinned) (void)native(c,SHARED_RELEASE,1,control,0,0,0);
    leave();return ok;
}
int xcx_local_subscription_initial(Cpu *c,uint64_t message,uint64_t control) { return receive(c,message,control,1); }
int xcx_local_subscription_receive(Cpu *c,uint64_t message,uint64_t control) { return receive(c,message,control,0); }
int xcx_local_subscription_cancel(Cpu *c) {
    if (!enter(c)) return 0;
    atomic_store_explicit(&subscription.canceled,1,memory_order_release);
    int ok=1;
    if (subscription.bound) {
        Pair future;
        ok=read_at(subscription.subscriber+0x148,&future,sizeof future);
        if (ok && (future.object || future.control)) {
            ok=future.object==subscription.scratch->cancel.object && future.control==subscription.scratch->cancel.control;
            if (ok) {
                (void)native(c,MAIN(0x1046bc0),1,subscription.subscriber+0x148,0,0,0);
                ok=read_at(subscription.subscriber+0x148,&future,sizeof future) && !future.object && !future.control;
            }
        }
    }
    if (!ok) fail();leave();return ok;
}
int xcx_local_subscription_status(XcxLocalSubscriptionStatus *out) {
    if (!out) return 0;
    if (atomic_load_explicit(&subscription.configured,memory_order_acquire) &&
        plat_thread_id()!=subscription.owner) return 0;
    *out=(XcxLocalSubscriptionStatus){subscription.topic,subscription.subscriber,subscription.subscriber_control,
        subscription.context,subscription.owner,subscription.deliveries,
        atomic_load_explicit(&subscription.configured,memory_order_acquire),subscription.subscribed,
        subscription.bound,subscription.ready_queued,atomic_load_explicit(&subscription.canceled,memory_order_acquire),
        atomic_load_explicit(&subscription.faulted,memory_order_acquire),atomic_load_explicit(&subscription.retired,memory_order_acquire),subscription.initial_queued};
    return 1;
}
int xcx_local_subscription_retire(Cpu *c,int native_queue_drained) {
    if (!enter(c)) return 0;
    int ok=native_queue_drained && !atomic_load_explicit(&subscription.faulted,memory_order_acquire) &&
        atomic_load_explicit(&subscription.canceled,memory_order_acquire) &&
        __atomic_load_n(&subscription.cancel->weak,__ATOMIC_ACQUIRE)==0 &&
        __atomic_load_n(&subscription.cancel->strong,__ATOMIC_ACQUIRE)==0;
    if (ok && subscription.bound) {
        uint64_t counts[2];uint8_t flag=1;int64_t strong=-1;
        ok=read_at(subscription.subscriber+0x78,&counts[0],8) &&
            read_at(subscription.subscriber+0xb8,&counts[1],8) &&
            read_at(subscription.subscriber+0x40,&flag,1) && !counts[0] && !counts[1] && !flag &&
            read_at(subscription.subscriber_control+8,&strong,8) && strong==0;
    }
    if (ok) {
        for (unsigned i=0;i<subscription.cloned;i++) {
            uint64_t vt=subscription.scratch->callbacks[i][0],fn=field(vt,0x10);
            if (vt!=MAIN(0)+(i?0x1c5b740:0x1c5b470) || fn!=MAIN(0)+(i?0x4dc508:0x4da248)) { ok=0;fail();break; }
            (void)native(c,fn,1,address(subscription.scratch->callbacks[i]),0,0,0);
        }
    }
    if (ok) {
        if (subscription.bound) {
            subscription.bound=0;
            (void)native(c,SHARED_RELEASE,1,subscription.subscriber_control,0,0,0);
        }
        subscription.releasing=1;
        (void)native(c,SHARED_RELEASE,1,address(subscription.cancel),0,0,0);
        subscription.releasing=0;
        ok=atomic_load_explicit(&subscription.deleted,memory_order_acquire) &&
            !atomic_load_explicit(&subscription.faulted,memory_order_acquire);
        if (ok) {
            mem_kernel_free(subscription.scratch,sizeof *subscription.scratch);
            atomic_store_explicit(&subscription.retired,1,memory_order_release);
        }
    }
    leave();return ok;
}
