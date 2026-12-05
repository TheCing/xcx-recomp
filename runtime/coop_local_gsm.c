#include "coop_local_gsm.h"
#include "coop_local_subscription.h"
#include "coop_local_provider.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define SHARED_RELEASE (MOD_SDK_BASE+UINT64_C(0x5b7970))
#define WEAK_LOCK MAIN(0x1732d30)
enum { CONTEXT_BYTES=0x260, ROOM_BYTES=0x30, IMPL_BYTES=0x10, OP_LIMIT=32 };
typedef struct NativeControl { uint64_t vt; int64_t strong,weak; uint64_t reserved; } NativeControl;
typedef struct Owned {
    XcxLocalGsmPair pair;
    size_t bytes;
    atomic_uint disposed,deleted;
} Owned;
typedef struct Publication {
    NativeControl control;
    uint64_t vt,magic;
    atomic_uint status,disposed,deleted;
} Publication;
_Static_assert(offsetof(Publication,vt)==0x20,"native operation object offset");
static struct {
    Cpu *cpu;
    void *thread;
    uint64_t owner,allocator,local,peer,subscriber,last_ms,transport_sequence,incoming_sequence,next_sequence;
    atomic_uint_fast64_t topic;
    uint64_t *holder,*vtables;
    Owned objects[3];
    Publication *operations[OP_LIMIT],*failure,*pending;
    atomic_uint operation_count;
    XcxLocalGsmWire publication;
    XcxLocalGsmWire incoming;
    uint64_t incoming_source;
    unsigned incoming_pending;
    XcxLocalGsmSend send;
    void *send_context;
    atomic_uint initialized,closed,faulted,retired,bound,subscription_retired;
    atomic_uint_fast64_t published,received,acknowledged,rejected;
    atomic_flag busy;
} gsm={.busy=ATOMIC_FLAG_INIT};
static uint64_t control_vt,operation_vt;
static const uint64_t OP_MAGIC=UINT64_C(0x5847534d4f503031);

static uint64_t address(const void *p) { return (uint64_t)(uintptr_t)p; }
static uint64_t load64(const void *p) { uint64_t v;memcpy(&v,p,8);return v; }
static void store64(void *p,uint64_t v) { memcpy(p,&v,8); }
static unsigned char *object(unsigned i) { return (unsigned char *)(uintptr_t)gsm.objects[i].pair.object; }
static NativeControl *control(unsigned i) { return (NativeControl *)(uintptr_t)gsm.objects[i].pair.control; }
static int readable(uint64_t p,void *out,size_t n) {
    return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,out,n);
}
static int owner(Cpu *c) {
    return atomic_load_explicit(&gsm.initialized,memory_order_acquire) &&
        !atomic_load_explicit(&gsm.retired,memory_order_acquire) && c &&
        c==gsm.cpu && kern_cpu()==c && c->thread==gsm.thread && plat_thread_id()==gsm.owner;
}
static int healthy(Cpu *c) { return owner(c) && !atomic_load(&gsm.closed) && !atomic_load(&gsm.faulted); }
static void reject(void) { atomic_fetch_add(&gsm.rejected,1); }
static void fail_at(const char *site,unsigned line) {
    unsigned prior=atomic_exchange(&gsm.faulted,1);
    atomic_store(&gsm.closed,1);
    if (!prior) rt_log("local GSM: failed at %s:%u topic=%llx bound=%u thread=%u",
        site,line,(unsigned long long)atomic_load(&gsm.topic),atomic_load(&gsm.bound),plat_thread_id());
}
#define fail() fail_at(__func__,__LINE__)
static uint64_t native(Cpu *c,uint64_t fn,unsigned n,uint64_t a,uint64_t b,uint64_t d,uint64_t e,uint64_t out) {
    Cpu saved=*c;uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
    c->x[8]=out;
    uint64_t result=rt_call(c,fn,(int)n,a,b,d,e);
    *c=saved;rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);rt_fpcr_sync(c);return result;
}
/* V434: 1 when the other game runs on another computer. A message's
   original_ms is then a time of the other computer's clock: it is still
   carried and echoed exactly (the acknowledgement must match the
   publication), but it is not compared with this computer's clock. */
static int remote_clock;
void xcx_local_gsm_remote_clock(int enabled) { remote_clock=enabled!=0; }
static int now_valid(uint64_t now) {
    if (!now || (gsm.last_ms && now<gsm.last_ms)) {
        if (!atomic_load(&gsm.faulted)) rt_log("local GSM: clock refused now=%llu previous=%llu",
            (unsigned long long)now,(unsigned long long)gsm.last_ms);
        fail();return 0;
    }
    gsm.last_ms=now;return 1;
}
static int topic_matches(uint64_t p) {
    XcxLocalGsmPair pair;unsigned char name[8];
    return readable(p,&pair,sizeof pair) &&
        pair.object==gsm.objects[2].pair.object && pair.control==gsm.objects[2].pair.control &&
        /* Original 101edd4 joins namespace __gs and leaf m with '/'. */
        readable(p+0x50,name,sizeof name) && name[0]==12 && !memcmp(name+1,"__gs/m",7);
}
static int owns_topic(uint64_t p) {
    XcxLocalGsmPair pair;
    uint64_t known=atomic_load_explicit(&gsm.topic,memory_order_acquire);
    return (known && p==known) || (readable(p,&pair,sizeof pair) &&
        (pair.object==gsm.objects[2].pair.object || pair.control==gsm.objects[2].pair.control));
}
int xcx_local_gsm_owns_topic(Cpu *c,uint64_t p) {
    (void)c;return atomic_load_explicit(&gsm.initialized,memory_order_acquire) && owns_topic(p);
}
void xcx_local_gsm_fault(void) { if (atomic_load(&gsm.initialized)) fail(); }
static int owned_index(uint64_t p) {
    for (unsigned i=0;i<3;i++) if (p==gsm.objects[i].pair.control) return (int)i;
    return -1;
}
static Publication *operation_for(uint64_t p,int is_control) {
    if (!atomic_load_explicit(&gsm.initialized,memory_order_acquire)) return NULL;
    Publication *op=gsm.failure;
    if (op && p==address(op)+(is_control?0:0x20)) return op;
    unsigned count=atomic_load_explicit(&gsm.operation_count,memory_order_acquire);
    for (unsigned i=0;i<count;i++) {
        op=gsm.operations[i];
        if (op && p==address(op)+(is_control?0:0x20)) return op;
    }
    return NULL;
}
static void operation_status(Cpu *c) {
    Publication *p=operation_for(c->x[0],0);
    c->x[0]=p && !atomic_load_explicit(&p->deleted,memory_order_acquire) &&
        !atomic_load_explicit(&p->disposed,memory_order_acquire) && p->magic==OP_MAGIC &&
        __atomic_load_n(&p->control.strong,__ATOMIC_ACQUIRE)>=0 ? atomic_load(&p->status) : 2;
}
static void dispose(Cpu *c) {
    int i=owned_index(c->x[0]);
    if (i>=0) {
        Owned *o=&gsm.objects[i];
        if (!owner(c) || atomic_load(&o->deleted) || control(i)->strong!=-1 ||
            atomic_exchange(&o->disposed,1)) { fail();c->x[0]=0;return; }
        /* Ordinary shared destruction releases the actual child owner. */
        if (i<2) (void)native(c,SHARED_RELEASE,1,gsm.objects[i+1].pair.control,0,0,0,0);
        c->x[0]=1;return;
    }
    Publication *p=operation_for(c->x[0],1);
    if (!p || atomic_load(&p->deleted) || p->control.strong!=-1 ||
        atomic_exchange(&p->disposed,1)) { fail();c->x[0]=0;return; }
    c->x[0]=1;
}
static void delete_control(Cpu *c) {
    int i=owned_index(c->x[0]);
    if (i>=0) {
        Owned *o=&gsm.objects[i];
        if (!atomic_load(&o->disposed) || atomic_load(&o->deleted) ||
            control(i)->strong!=-1 || (control(i)->weak!=0 && control(i)->weak!=-1)) {
            fail();c->x[0]=0;return;
        }
        atomic_store(&o->deleted,1);
        mem_kernel_free((void *)(uintptr_t)o->pair.object,o->bytes);
        mem_kernel_free((void *)(uintptr_t)o->pair.control,sizeof(NativeControl));
        c->x[0]=1;return;
    }
    Publication *p=operation_for(c->x[0],1);
    if (!p || !atomic_load(&p->disposed) || p->control.strong!=-1 ||
        (p->control.weak!=0 && p->control.weak!=-1) || atomic_exchange(&p->deleted,1)) {
        fail();c->x[0]=0;return;
    }
    /* Slots are bounded and never reused. Keep this tiny tombstone so foreign
       status calls can fail safely; native references still retire normally. */
    c->x[0]=1;
}
static Publication *new_operation(unsigned status,unsigned pin) {
    unsigned count=atomic_load_explicit(&gsm.operation_count,memory_order_relaxed);
    if (count==OP_LIMIT) return NULL;
    Publication *p=mem_kernel_alloc(sizeof *p,8);
    p->control.vt=control_vt;p->control.strong=pin;
    p->vt=operation_vt;p->magic=OP_MAGIC;atomic_store(&p->status,status);
    gsm.operations[count]=p;
    atomic_store_explicit(&gsm.operation_count,count+1,memory_order_release);return p;
}
static void finish(Cpu *c,unsigned status) {
    Publication *p=gsm.pending;if (!p) return;
    gsm.pending=NULL;atomic_store_explicit(&p->status,status,memory_order_release);
    (void)native(c,SHARED_RELEASE,1,address(p),0,0,0,0);
}
static int return_operation(Cpu *c,Publication *p,uint64_t out) {
    (void)c;
    XcxLocalGsmPair probe;
    if (!p || !readable(out,&probe,sizeof probe)) { fail();return 0; }
    XcxLocalGsmPair pair={address(p)+0x20,address(p)};
    memcpy((void *)(uintptr_t)out,&pair,sizeof pair);return 1;
}
static Publication *failed_operation(Cpu *c) {
    (void)c;
    int64_t strong=__atomic_load_n(&gsm.failure->control.strong,__ATOMIC_ACQUIRE);
    do {
        if (strong<0 || strong==INT64_MAX) { fail();return NULL; }
    } while (!__atomic_compare_exchange_n(&gsm.failure->control.strong,&strong,strong+1,1,
                                         __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE));
    return gsm.failure;
}
int xcx_local_gsm_register(int enabled) {
    if (!enabled) return 0;
    if (!gsm.vtables) {
        gsm.vtables=mem_kernel_alloc(10*sizeof(uint64_t),8);
        gsm.vtables[2]=hostfn_register("local GSM shared dispose",dispose);
        gsm.vtables[4]=hostfn_register("local GSM shared delete",delete_control);
        gsm.vtables[5+4]=hostfn_register("local GSM publication status",operation_status);
        control_vt=address(gsm.vtables);operation_vt=address(gsm.vtables+5);
    }
    return xcx_local_subscription_register(enabled);
}
int xcx_local_gsm_create(int enabled,Cpu *c,uint64_t allocator,uint64_t local,uint64_t peer,
    XcxLocalGsmSend send,void *send_context,XcxLocalGsmPair *out) {
    uint64_t vt,fn;
    if (!enabled || !c || c!=kern_cpu() || !c->thread || !out || !send || !gsm.vtables ||
        atomic_load(&gsm.initialized) || !((local==1 && peer==2)||(local==2 && peer==1)) ||
        !readable(allocator,&vt,8) || !readable(vt+0x10,&fn,8) || !rt_dispatch_lookup(fn)) return 0;
    gsm.cpu=c;gsm.thread=c->thread;gsm.owner=plat_thread_id();gsm.allocator=allocator;
    gsm.local=local;gsm.peer=peer;gsm.send=send;gsm.send_context=send_context;
    const size_t sizes[3]={CONTEXT_BYTES,ROOM_BYTES,IMPL_BYTES};
    for (unsigned i=0;i<3;i++) {
        NativeControl *ctl=mem_kernel_alloc(sizeof *ctl,8);
        void *obj=mem_kernel_alloc(sizes[i],8);ctl->vt=control_vt;
        gsm.objects[i].pair=(XcxLocalGsmPair){address(obj),address(ctl)};gsm.objects[i].bytes=sizes[i];
    }
    /* Context's external backend owner plus runtime pin; the child references
       are genuine provider-owned shared objects, not fabricated SDK services. */
    control(0)->strong=1;
    gsm.holder=mem_kernel_alloc(8,8);*gsm.holder=allocator;
    store64(object(0),address(gsm.holder));
    memcpy(object(0)+0x1f8,&gsm.objects[1].pair,sizeof(XcxLocalGsmPair));
    uint64_t sentinel=gsm.objects[0].pair.object+0x248;
    store64(object(0)+0x250,sentinel);store64(object(0)+0x258,sentinel);
    memcpy(object(1)+0x10,&gsm.objects[2].pair,sizeof(XcxLocalGsmPair));
    gsm.failure=mem_kernel_alloc(sizeof *gsm.failure,8);
    gsm.failure->control.vt=control_vt;gsm.failure->vt=operation_vt;gsm.failure->magic=OP_MAGIC;
    atomic_store(&gsm.failure->status,2);
    atomic_store_explicit(&gsm.initialized,1,memory_order_release);
    *out=gsm.objects[0].pair;return 1;
}
int rt_coop_local_gsm_allocator(Cpu *c) {
    if (!atomic_load(&gsm.initialized) || !c || !owns_topic(c->x[0])) return 0;
    if (!healthy(c) || (c->x[30]!=MAIN(0x4d99bc) && c->x[30]!=MAIN(0x4d99dc)) ||
        !topic_matches(c->x[0]) || (gsm.topic && gsm.topic!=c->x[0])) {
        /* Owned unsupported topics may not enter the real SDK service graph.
           Return the valid allocator so native cleanup remains possible; the
           subscription/publish boundary still fails closed and closes us. */
        if (!atomic_load(&gsm.faulted)) rt_log("local GSM: allocator refused topic=%llx caller=%llx owner=%u closed=%u",
            (unsigned long long)c->x[0],(unsigned long long)c->x[30],owner(c),atomic_load(&gsm.closed));
        fail();c->x[0]=gsm.allocator;return 1;
    }
    if (!gsm.topic) {
        gsm.topic=c->x[0];
        if (!xcx_local_subscription_configure(c,gsm.topic,gsm.allocator,gsm.objects[0].pair.object)) {
            fail();c->x[0]=0;return 1;
        }
    }
    c->x[0]=gsm.allocator;return 1;
}

static int struct_count(uint64_t p,uint64_t wanted) {
    uint64_t vt,table,count;
    return readable(p,&vt,8) && vt==MAIN(0x1cad5e8) &&
        readable(p+0x20,&table,8) && readable(table,&count,8) && count==wanted;
}
static void string_cleanup(Cpu *c,unsigned char *s) {
    if (!(s[0]&1)) return;
    uint64_t allocator=load64(s+0x18),vt,fn;
    if (!readable(allocator,&vt,8) || !readable(vt+0x18,&fn,8) || !rt_dispatch_lookup(fn)) { fail();return; }
    (void)native(c,fn,4,allocator,load64(s+0x10),load64(s)&~UINT64_C(1),1,0);
}
static int parse_publication(Cpu *c,uint64_t properties,XcxLocalGsmWire *out) {
    uint64_t before[2],after[2];
    if (!readable(properties,before,sizeof before) || !struct_count(before[0],7)) return 0;
    unsigned char *scratch=mem_kernel_alloc(0x30,8);
    uint64_t cp=native(c,MAIN(0xca4f14),2,properties,MAIN(0x17cfc8a),0,0,0);
    uint64_t ip=native(c,MAIN(0xca4f14),2,properties,MAIN(0x1781948),0,0,0);
    uint64_t ebf=native(c,MAIN(0xca4f14),2,properties,MAIN(0x17e08b5),0,0,0);
    uint64_t minimum=native(c,MAIN(0xca5028),2,properties,MAIN(0x17b749f),0,0,0);
    uint64_t maximum=native(c,MAIN(0xca5028),2,properties,MAIN(0x179dc40),0,0,0);
    (void)native(c,MAIN(0xca5254),2,properties,MAIN(0x17bb96a),0,0,address(scratch));
    (void)native(c,MAIN(0xca5718),2,properties,MAIN(0x176c9b6),0,0,address(scratch+0x20));
    uint64_t password_size=(scratch[0]&1) ? load64(scratch+8) : scratch[0]>>1;
    /* Native serialization turns a null default variant into a real empty
       nested Struct. Pointer-null alone would reject legitimate defaults. */
    int ok=cp<=1 && ip<=1 && ebf<=1 && !minimum && !maximum && !password_size &&
        struct_count(load64(scratch+0x20),0) && readable(properties,after,sizeof after) &&
        !memcmp(before,after,sizeof before);
    string_cleanup(c,scratch);
    (void)native(c,MAIN(0xca3aac),1,address(scratch+0x20),0,0,0,0);
    mem_kernel_free(scratch,0x30);
    if (ok && !atomic_load(&gsm.faulted)) { out->cp=(uint32_t)cp;out->ip=(uint32_t)ip;out->ebf=(uint32_t)ebf;return 1; }
    return 0;
}
static int deliver(Cpu *c,const XcxLocalGsmWire *value) {
    if (value->cp>1 || value->ip>1 || value->ebf>1) return 0;
    /* Native state48, property-map16, protobuf38 and returned envelope pair
       are distinct owned values. Never copy a process pointer to the wire. */
    unsigned char *scratch=mem_kernel_alloc(0xc0,8);
    uint64_t state=address(scratch),map=state+0x48,proto=state+0x58,out=state+0x90;
    uint64_t topic=state+0xa0;memcpy(scratch+0xa0,"docs/__gs/m",12);
    (void)native(c,MAIN(0x101ec00),1,state,0,0,0,0);
    scratch[1]=(unsigned char)value->cp;scratch[2]=(unsigned char)value->ip;scratch[0x28]=(unsigned char)value->ebf;
    (void)native(c,MAIN(0x101ed18),1,state,0,0,0,map);
    (void)native(c,MAIN(0x107acb4),2,proto,0,0,0,0);
    (void)native(c,MAIN(0x1016274),2,proto,topic,0,0,0);
    int ok=struct_count(load64(scratch+0x48),7) && !load64(scratch+0x58+0x18);
    if (ok) {
        /* Transfer the actual formatter-owned Struct into the actual native
           protobuf's empty ownership field, then use the original builder. */
        store64(scratch+0x58+0x18,load64(scratch+0x48));store64(scratch+0x48,0);
        (void)native(c,MAIN(0x101dd54),3,out,proto,gsm.allocator,0,0);
        XcxLocalGsmPair envelope;memcpy(&envelope,scratch+0x90,sizeof envelope);
        ok=envelope.object && envelope.control && (native(c,MAIN(0x101ddc4),1,out,0,0,0,0)&1);
        if (ok) ok=atomic_load(&gsm.bound) ? xcx_local_subscription_receive(c,envelope.object,envelope.control) :
                                           xcx_local_subscription_initial(c,envelope.object,envelope.control);
        if (envelope.control) (void)native(c,SHARED_RELEASE,1,envelope.control,0,0,0,0);
    }
    (void)native(c,MAIN(0x107ad1c),1,proto,0,0,0,0);
    (void)native(c,MAIN(0x10161ac),1,map,0,0,0,0);
    string_cleanup(c,scratch+8);
    (void)native(c,MAIN(0xca3aac),1,state+0x40,0,0,0,0);
    mem_kernel_free(scratch,0xc0);return ok && !atomic_load(&gsm.faulted);
}
static int deliver_and_ack(Cpu *c,const XcxLocalGsmWire *input) {
    if (!deliver(c,input)) return 0;
    atomic_fetch_add(&gsm.received,1);
    XcxLocalGsmWire value=*input;value.kind=XCX_LOCAL_GSM_ACK;
    uint8_t ack[XCX_LOCAL_GSM_WIRE_SIZE];
    if (!xcx_local_gsm_wire_encode(&value,ack) || gsm.send(gsm.send_context,gsm.peer,ack,sizeof ack)!=1) {
        fail();return 0;
    }
    return 1;
}

int rt_coop_local_gsm_publish(Cpu *c) {
    if (!atomic_load(&gsm.initialized) || !c || c->x[0]!=gsm.objects[0].pair.object) return 0;
    uint64_t out=c->x[8];XcxLocalGsmWire value={0};
    if (!healthy(c) || c->x[30]!=MAIN(0x4e17c4) || c->x[1]!=gsm.topic || !topic_matches(c->x[1]) ||
        !atomic_load(&gsm.bound) || gsm.pending || !parse_publication(c,c->x[2],&value)) {
        reject();fail();return_operation(c,failed_operation(c),out);return 1;
    }
    uint64_t now=kern_now_ns()/1000000;
    if (!now_valid(now) || gsm.next_sequence==UINT64_MAX) {
        return_operation(c,failed_operation(c),out);return 1;
    }
    value.kind=XCX_LOCAL_GSM_DATA;value.sequence=++gsm.next_sequence;value.original_ms=now;
    uint8_t bytes[XCX_LOCAL_GSM_WIRE_SIZE];Publication *p=new_operation(0,1);
    if (!p || !xcx_local_gsm_wire_encode(&value,bytes)) {
        fail();return_operation(c,failed_operation(c),out);return 1;
    }
    gsm.pending=p;gsm.publication=value;
    if (!return_operation(c,p,out)) { finish(c,2);return 1; }
    if (gsm.send(gsm.send_context,gsm.peer,bytes,sizeof bytes)!=1) {
        finish(c,2);fail();return 1;
    }
    atomic_fetch_add(&gsm.published,1);return 1;
}

int xcx_local_gsm_pump(Cpu *c,uint64_t controller,uint64_t now) {
    if (!owner(c) || atomic_flag_test_and_set_explicit(&gsm.busy,memory_order_acquire)) return 0;
    int ok=0;
    if (!healthy(c) || !now_valid(now)) goto done;
    if (gsm.pending && (now<gsm.publication.original_ms || now-gsm.publication.original_ms>XCX_LOCAL_MAX_AGE_MS)) {
        finish(c,2);fail();goto done;
    }
    if (gsm.topic && !atomic_load(&gsm.bound)) {
        XcxLocalGsmPair subscriber;
        if (!readable(controller+0x28,&subscriber,sizeof subscriber) || !subscriber.object ||
            subscriber.object+0xd0!=gsm.topic || !subscriber.control ||
            !xcx_local_subscription_bind_owner(c,subscriber.object,subscriber.control)) goto done;
        gsm.subscriber=subscriber.object;
        XcxLocalGsmWire initial={0};
        /* Fresh local-room policy: a real installed registry starts with the
           native constructor's empty/default seven-field value. */
        if (!deliver(c,&initial) || !xcx_local_subscription_ready(c)) { fail();goto done; }
        atomic_store(&gsm.bound,1);
        rt_log("local GSM: installed fresh default topic; native default message and ready callbacks queued");
    }
    if (gsm.incoming_pending) {
        uint32_t phase;
        if (now<gsm.incoming_source || now-gsm.incoming_source>XCX_LOCAL_MAX_AGE_MS ||
            (!remote_clock && (now<gsm.incoming.original_ms || now-gsm.incoming.original_ms>XCX_LOCAL_MAX_AGE_MS)) ||
            !readable(gsm.subscriber+0x140,&phase,4) || (phase!=1 && phase!=2)) {
            fail();goto done;
        }
        if (phase==2) {
            if (!deliver_and_ack(c,&gsm.incoming)) { fail();goto done; }
            gsm.incoming_pending=0;
        }
    }
    ok=1;
done:
    atomic_flag_clear_explicit(&gsm.busy,memory_order_release);return ok;
}
int xcx_local_gsm_receive(Cpu *c,uint64_t peer,uint64_t sequence,uint64_t source,
    uint64_t now,const void *bytes,size_t size) {
    if (!healthy(c) || atomic_flag_test_and_set_explicit(&gsm.busy,memory_order_acquire)) return 0;
    int ok=0;XcxLocalGsmWire value;
    if (!now_valid(now) || peer!=gsm.peer || !sequence || sequence<=gsm.transport_sequence ||
        !source || source>now || now-source>XCX_LOCAL_MAX_AGE_MS || !atomic_load(&gsm.bound) ||
        !xcx_local_gsm_wire_decode(bytes,size,&value) ||
        (!(remote_clock && value.kind!=XCX_LOCAL_GSM_ACK) &&
         (value.original_ms>source || now-value.original_ms>XCX_LOCAL_MAX_AGE_MS))) goto rejected;
    gsm.transport_sequence=sequence;
    if (value.kind==XCX_LOCAL_GSM_ACK) {
        if (!gsm.pending || !xcx_local_gsm_wire_same(&gsm.publication,&value)) goto rejected;
        finish(c,1);atomic_fetch_add(&gsm.acknowledged,1);ok=1;goto done;
    }
    if (value.sequence<=gsm.incoming_sequence) goto rejected;
    if (gsm.incoming_pending) { fail();goto rejected; }
    uint32_t phase;
    if (!readable(gsm.subscriber+0x140,&phase,4) || (phase!=1 && phase!=2)) goto rejected;
    /* Reserve the sequence while ordinary queued READY remains pending. This
       bounded hold neither restamps the message nor acknowledges delivery. */
    gsm.incoming_sequence=value.sequence;
    if (phase==1) {
        gsm.incoming=value;gsm.incoming_source=source;gsm.incoming_pending=1;ok=1;goto done;
    }
    if (!deliver_and_ack(c,&value)) { fail();goto done; }
    ok=1;goto done;
rejected:
    reject();
done:
    atomic_flag_clear_explicit(&gsm.busy,memory_order_release);return ok;
}
int xcx_local_gsm_close(Cpu *c) {
    if (!owner(c) || atomic_flag_test_and_set_explicit(&gsm.busy,memory_order_acquire)) return 0;
    atomic_store(&gsm.closed,1);finish(c,2);gsm.incoming_pending=0;
    int result=!gsm.topic || atomic_load(&gsm.subscription_retired) || xcx_local_subscription_cancel(c);
    if (result && gsm.subscriber && !atomic_load(&gsm.subscription_retired)) {
        /* Let the ordinary controller tick drain already queued callables in
           its normal order. No count, readiness flag or callback is forced. */
        uint64_t first,second;unsigned char work;
        result=readable(gsm.subscriber+0x78,&first,8) && readable(gsm.subscriber+0xb8,&second,8) &&
            readable(gsm.subscriber+0x40,&work,1) && !first && !second && !work;
        if (result) (void)native(c,MAIN(0x4d9af0),1,gsm.subscriber,0,0,0,0);
    }
    atomic_flag_clear_explicit(&gsm.busy,memory_order_release);return result;
}
int xcx_local_gsm_status(XcxLocalGsmStatus *out) {
    if (!out || !atomic_load_explicit(&gsm.initialized,memory_order_acquire) ||
        plat_thread_id()!=gsm.owner) return 0;
    memset(out,0,sizeof *out);out->context=gsm.objects[0].pair;
    unsigned subscription_retired=atomic_load(&gsm.subscription_retired);
    out->topic=subscription_retired ? 0 : atomic_load(&gsm.topic);
    out->subscriber=subscription_retired ? 0 : gsm.subscriber;
    out->initialized=1;out->bound=subscription_retired ? 0 : atomic_load(&gsm.bound);out->closed=atomic_load(&gsm.closed);
    out->faulted=atomic_load(&gsm.faulted);out->retired=atomic_load(&gsm.retired);
    if (out->closed && (!gsm.subscriber || out->retired || atomic_load(&gsm.subscription_retired))) out->quiescent=1;
    else if (out->closed && gsm.subscriber) {
        uint64_t count[2],context;unsigned char work;
        out->quiescent=readable(gsm.subscriber+0x78,&count[0],8) &&
            readable(gsm.subscriber+0xb8,&count[1],8) && readable(gsm.subscriber+0xc8,&context,8) &&
            readable(gsm.subscriber+0x40,&work,1) && !count[0] && !count[1] && !work && !context;
    }
    out->pending=gsm.pending!=NULL;out->incoming=gsm.incoming_pending;
    out->published=atomic_load(&gsm.published);out->received=atomic_load(&gsm.received);
    out->acknowledged=atomic_load(&gsm.acknowledged);out->rejected=atomic_load(&gsm.rejected);return 1;
}
int xcx_local_gsm_retire(Cpu *c,int released) {
    if (!released || !owner(c) || !atomic_load(&gsm.closed) ||
        atomic_flag_test_and_set_explicit(&gsm.busy,memory_order_acquire)) return 0;
    int ok=0;
    if (gsm.pending) goto done;
    if (gsm.topic && !atomic_load(&gsm.subscription_retired)) {
        if (!xcx_local_subscription_retire(c,1)) goto done;
        atomic_store(&gsm.subscription_retired,1);
    }
    for (unsigned i=0;i<3;i++) {
        if (atomic_load(&gsm.objects[i].deleted) || control(i)->strong!=0 || control(i)->weak!=0) goto done;
    }
    if (load64(object(0)+0x250)!=gsm.objects[0].pair.object+0x248 ||
        load64(object(0)+0x258)!=gsm.objects[0].pair.object+0x248 ||
        gsm.failure->control.strong!=0 || gsm.failure->control.weak!=0) goto done;
    unsigned count=atomic_load_explicit(&gsm.operation_count,memory_order_acquire);
    for (unsigned i=0;i<count;i++) if (!atomic_load(&gsm.operations[i]->deleted)) goto done;
    (void)native(c,SHARED_RELEASE,1,gsm.objects[0].pair.control,0,0,0,0);
    for (unsigned i=0;i<3;i++) if (!atomic_load(&gsm.objects[i].deleted)) goto done;
    (void)native(c,SHARED_RELEASE,1,address(gsm.failure),0,0,0,0);
    if (!atomic_load(&gsm.failure->deleted)) goto done;
    mem_kernel_free(gsm.holder,8);atomic_store_explicit(&gsm.retired,1,memory_order_release);ok=1;
done:
    atomic_flag_clear_explicit(&gsm.busy,memory_order_release);return ok;
}
