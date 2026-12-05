#include "coop_session_observe.h"
#include "coop_native_session.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
enum { SLOT_COUNT=64, LOG_LIMIT=512, FRAME_COUNT=10 };
typedef struct Sample {
    uint64_t subject, vtable, root, world, controller, controller_control;
    uint64_t world_task, app_task, session_task, task_context, task_scheduler;
    uint64_t session, session_control, fp, sp, lr, frames[FRAME_COUNT];
    uint32_t task_flags, coherent, frame_count;
} Sample;
typedef struct Slot {
    uint64_t subject, tls, guest_thread, last_log, hits;
    uint32_t kind, thread;
    Sample previous;
} Slot;
static atomic_flag busy=ATOMIC_FLAG_INIT;
static _Atomic uint64_t dropped;
static Slot slots[SLOT_COUNT];
static unsigned logs, overflow;

static int pointer(uint64_t a) { return a>=0x10000 && a<RT_ADDRESS_LIMIT && !(a&7); }
static int read_at(uint64_t a,void *out,size_t n) {
    return a>=0x10000 && a<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-a && plat_mem_read(a,out,n);
}
static uint64_t field(uint64_t a,unsigned offset) {
    uint64_t v=0;
    if(pointer(a) && offset<=RT_ADDRESS_LIMIT-a-8) (void)read_at(a+offset,&v,8);
    return v;
}
static Sample sample(const Cpu *cpu,uint64_t subject,unsigned kind) {
    Sample s={0};s.subject=subject;s.vtable=field(subject,0);
    s.sp=cpu->sp;s.fp=cpu->x[29];s.lr=cpu->x[30];
    (void)read_at(MAIN(0x1e0cc48),&s.root,8);
    s.world=field(s.root,0x78);s.world_task=field(s.root,0x30);
    s.controller=field(s.world,0xcf0);s.controller_control=field(s.world,0xcf8);
    s.session=field(s.controller,0x18);s.session_control=field(s.controller,0x20);
    s.session_task=field(s.session,0x48);
    uint64_t app=0;(void)read_at(MAIN(0x1ff39b8),&app,8);s.app_task=field(app,0x60);
    if(kind==2) {
        s.task_context=field(subject,0x10);s.task_scheduler=field(subject,0x38);
        if(pointer(subject)) (void)read_at(subject+8,&s.task_flags,2);
    }
    uint64_t again=0;(void)read_at(MAIN(0x1e0cc48),&again,8);
    s.coherent=pointer(s.root) && again==s.root && field(s.root,0x78)==s.world &&
        field(s.world,0xcf0)==s.controller && field(s.world,0xcf8)==s.controller_control &&
        field(s.controller,0)==MAIN(0x1c56bc0) &&
        field(s.controller,0x18)==s.session && field(s.controller,0x20)==s.session_control;
    /* Read saved returns, never follow an arbitrary pointer outside this stack
       window. Entry hooks have caller FP; controller kind1 has its own frame. */
    uint64_t fp=s.fp;
    for(unsigned i=0; i<FRAME_COUNT && pointer(fp) && pointer(s.sp) &&
        fp>=s.sp && fp-s.sp<=65536-16; ++i) {
        uint64_t pair[2],check[2];
        if(!read_at(fp,pair,16) || !read_at(fp,check,16) || memcmp(pair,check,16))break;
        s.frames[s.frame_count++]=pair[1];
        if(pair[0]<=fp)break;
        fp=pair[0];
    }
    return s;
}
void rt_coop_session_observe(Cpu *cpu,uint64_t subject,unsigned kind) {
    rt_coop_native_session_tick(cpu,subject,kind);
    const char *enabled=cfg_get("XCX_COOP_SESSION_OBSERVE");
    if(!enabled || strcmp(enabled,"1"))return;
    const char *mode=cfg_get("XCX_COOP_MODE");
    if(!mode || strcmp(mode,"off") || !cpu || !pointer(subject) || kind<1 || kind>3)return;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire)) {
        atomic_fetch_add_explicit(&dropped,1,memory_order_relaxed);return;
    }
    if(logs>=LOG_LIMIT)goto done;
    uint64_t now=plat_now_ms(),tls=cpu->tpidr,thread=(uint64_t)(uintptr_t)cpu->thread;
    uint32_t tid=plat_thread_id();Slot *slot=NULL;
    for(unsigned i=0;i<SLOT_COUNT;++i) {
        if(!slots[i].subject || (slots[i].subject==subject && slots[i].kind==kind &&
            slots[i].tls==tls && slots[i].thread==tid && slots[i].guest_thread==thread)) {slot=&slots[i];break;}
    }
    if(!slot) {
        if(!overflow++){rt_log("coop session observe: slot budget exhausted; trace incomplete");++logs;}
        goto done;
    }
    ++slot->hits;
    if(slot->subject && now>=slot->last_log && now-slot->last_log<10000)goto done;
    Sample s=sample(cpu,subject,kind);
    slot->subject=subject;slot->kind=kind;slot->tls=tls;slot->thread=tid;slot->guest_thread=thread;
    slot->last_log=now;slot->previous=s;
    rt_log("coop session observe: kind %u tid %u tls %llx guest-thread %llx subject %llx vt %llx hits %llu ms %llu coherent %u root %llx world %llx controller %llx/%llx world-task %llx app-task %llx session %llx/%llx session-task %llx task-context %llx scheduler %llx task-flags %04x sp %llx fp %llx lr %llx frames %u:%llx,%llx,%llx,%llx,%llx,%llx,%llx,%llx,%llx,%llx dropped %llu; read-only",
        kind,tid,(unsigned long long)tls,(unsigned long long)thread,(unsigned long long)subject,(unsigned long long)s.vtable,
        (unsigned long long)slot->hits,(unsigned long long)now,s.coherent,(unsigned long long)s.root,(unsigned long long)s.world,
        (unsigned long long)s.controller,(unsigned long long)s.controller_control,(unsigned long long)s.world_task,
        (unsigned long long)s.app_task,(unsigned long long)s.session,(unsigned long long)s.session_control,(unsigned long long)s.session_task,
        (unsigned long long)s.task_context,(unsigned long long)s.task_scheduler,s.task_flags,(unsigned long long)s.sp,
        (unsigned long long)s.fp,(unsigned long long)s.lr,s.frame_count,
        (unsigned long long)s.frames[0],(unsigned long long)s.frames[1],(unsigned long long)s.frames[2],
        (unsigned long long)s.frames[3],(unsigned long long)s.frames[4],(unsigned long long)s.frames[5],
        (unsigned long long)s.frames[6],(unsigned long long)s.frames[7],(unsigned long long)s.frames[8],
        (unsigned long long)s.frames[9],(unsigned long long)atomic_load_explicit(&dropped,memory_order_relaxed));
    if(++logs==LOG_LIMIT)rt_log("coop session observe: log budget reached; further samples omitted");
done:
    atomic_flag_clear_explicit(&busy,memory_order_release);
}
