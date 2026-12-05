#include "coop_enemy_hp_native.h"
#include "coop_enemy_hp_gate.h"
#include "host.h"
#include "layout.h"
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define PARTY MAIN(0x1df58d0)
#define HANDLES MAIN(0x1dc1868)
#define ACTOR_VTABLE MAIN(0x1c33200)
#define BATTLE_VTABLE MAIN(0x1c31748)
#define MOVEMENT_VTABLE MAIN(0x1c2edf0)
#define CHILD_VTABLE MAIN(0x1c343c0)
#define HP_OVERRIDE MAIN(0x1d30e8)

static atomic_flag native_busy=ATOMIC_FLAG_INIT;
static atomic_bool native_contended=ATOMIC_VAR_INIT(0);

static int get(XcxCoopEnemyHpNativeRead read,uint64_t address,void *out,size_t size) {
    return address>=0x10000 && address<RT_ADDRESS_LIMIT && size<=RT_ADDRESS_LIMIT-address && read(address,out,size);
}
static int field(XcxCoopEnemyHpNativeRead read,uint64_t base,uint64_t off,void *out,size_t size) {
    return base>=0x10000 && !(base&7) && off<=UINT64_MAX-base && get(read,base+off,out,size);
}
static int exact(XcxCoopEnemyHpNativeRead read,uint64_t address,uint64_t expected) {
    uint64_t value;return get(read,address,&value,8) && value==expected;
}
static int own_stack(const Cpu *cpu,uint64_t actor,uint64_t tls,XcxCoopEnemyHpNativeRead read) {
    static const uint32_t prefix[]={0x1f15c4,0x1f497c,0xeaa2c,0xeb41c,0x1e2918,0x1e8f60,
        0x2f5c0,0x2f5d8,0x2f558,0x30fb54,0x3122a4,0x13ea434};
    /* This is an inline hook: v11's live LR is the earlier native return1edd7c,
       not the hook address. Saved FP returns below establish the owner route. */
    if (!tls || cpu->tpidr!=tls || cpu->x[19]!=actor || cpu->x[30]!=MAIN(0x1edd7c) ||
        cpu->sp<0x10000 || (cpu->sp&15) || cpu->sp>RT_ADDRESS_LIMIT-65536 || cpu->x[29]!=cpu->sp+8) return 0;
    uint64_t fp=cpu->x[29];
    for (unsigned i=0;i<sizeof prefix/sizeof prefix[0];i++) {
        if ((fp&7) || fp<cpu->sp || fp-cpu->sp>65536-16) return 0;
        uint64_t frame[2],again[2];
        if (!get(read,fp,frame,sizeof frame) || !get(read,fp,again,sizeof again) ||
            memcmp(frame,again,sizeof frame) || frame[1]!=MOD_MAIN_BASE+prefix[i]) return 0;
        if (i+1<sizeof prefix/sizeof prefix[0] && frame[0]<=fp) return 0;
        fp=frame[0];
    }
    return 1; // Required own-update prefix only, not an asserted full nnMain walk.
}

typedef struct NativeSnapshot {
    uint64_t model,master,master_model,movement,child,owner,callback,counter;
    uint32_t flags,master_handle,master_flags;
    int32_t hp,max_hp;
    uint16_t threshold;
    uint8_t cleanup,latch,child_ready,master_init;
    unsigned char party[0x54],pairs[24],queues[0x10c];
} NativeSnapshot;

static int snapshot(const XcxCoopEnemyHpNativeBinding *b,XcxCoopEnemyHpNativeRead read,
                    XcxCoopEnemyHpNativeResolve resolve,NativeSnapshot *out) {
    static const uint32_t slots[]={0x28,0xf0,0xf8,0x110,0x120,0x128,0x280,0x288};
    static const uint32_t targets[]={0x1d4eac,0x1cc8f4,0x1cc92c,0x1cc978,0x1cc9ac,0x1cc9c4,0x1d30e8,0x1ce74c};
    NativeSnapshot s={0};uint8_t ready,type;uint32_t self,owner_handle,generation,target;
    uint64_t component,bank_actor,release;
    if (!b->actor || !b->component || !(b->handle&0x7ffffu) || resolve(b->handle)!=b->actor ||
        !get(read,MAIN(0x1df58c0),&ready,1) || !(ready&1) ||
        !exact(read,b->actor,ACTOR_VTABLE) || !exact(read,ACTOR_VTABLE+8,MAIN(0x1ed214)) ||
        !field(read,b->actor,0xb4,&type,1) || type!=5 ||
        !field(read,b->actor,0x130,&self,4) || self!=b->handle ||
        !field(read,b->actor,0x1f0,&s.model,8) || !s.model ||
        !field(read,b->actor,0x200,&component,8) || component!=b->component ||
        !field(read,b->actor,0xd0,&s.flags,4) || !field(read,b->actor,0xd6,&s.cleanup,1)) return 0;
    uint64_t entry=HANDLES+(uint64_t)((b->handle>>19)&0xfffu)*0x18;
    if (b->handle&0x80000000u) entry+=0x1a028;
    if (!get(read,entry+0x10,&bank_actor,8) || bank_actor!=b->actor ||
        !get(read,entry+0x18,&release,8) || release!=MAIN(0x1f270c) ||
        !get(read,entry+0x20,&generation,4) || generation!=(b->handle&0x7ffffu) ||
        !exact(read,b->component,BATTLE_VTABLE) || !exact(read,BATTLE_VTABLE+8,MAIN(0x1d06d4)) ||
        !field(read,b->component,8,&owner_handle,4) || owner_handle!=b->handle ||
        !field(read,b->component,0x10,&s.owner,8) || s.owner!=b->actor ||
        !field(read,b->component,0x250,&s.hp,4) || !field(read,b->component,0x254,&s.max_hp,4) ||
        !field(read,b->component,0x258,&s.counter,8) ||
        !field(read,b->component,0x3ce0,&s.callback,8) ||
        !field(read,b->component,0x3e50,&s.threshold,2) || !field(read,b->component,0x3e52,&s.latch,1) ||
        !field(read,b->component,0x3e54,s.pairs,sizeof s.pairs)) return 0;
    for (unsigned i=0;i<sizeof slots/sizeof slots[0];i++)
        if (!exact(read,BATTLE_VTABLE+slots[i],MOD_MAIN_BASE+targets[i])) return 0;
    if (!field(read,b->actor,0x1f8,&s.movement,8) || !s.movement ||
        !exact(read,s.movement,MOVEMENT_VTABLE) || !exact(read,MOVEMENT_VTABLE+8,MAIN(0x18bfe0)) ||
        !exact(read,MOVEMENT_VTABLE+0x38,MAIN(0x185010)) || !exact(read,MOVEMENT_VTABLE+0x78,MAIN(0x1f6d2c)) ||
        !field(read,s.movement,8,&owner_handle,4) || owner_handle!=b->handle ||
        !exact(read,s.movement+0x10,b->actor) || !field(read,s.movement,0x20,&s.child,8) || !s.child ||
        !exact(read,s.child,CHILD_VTABLE) || !exact(read,CHILD_VTABLE+8,MAIN(0x215800)) ||
        !exact(read,CHILD_VTABLE+0x18,MAIN(0x20b450)) || !exact(read,CHILD_VTABLE+0x30,MAIN(0x21584c)) ||
        !field(read,s.child,0x20,&s.child_ready,1) || s.child_ready!=1 ||
        !field(read,s.child,0xc0,s.queues,sizeof s.queues)) return 0;
    uint32_t active,pending;memcpy(&active,s.queues+0x80,4);memcpy(&pending,s.queues+0x108,4);
    if (active>16 || pending>16 ||
        !exact(read,MAIN(0x1d55108),MAIN(0x1df5950)) || !exact(read,MAIN(0x1d55110),PARTY) ||
        !get(read,MAIN(0x1df5950),&s.master_init,1) || !(s.master_init&1) ||
        !get(read,PARTY,s.party,sizeof s.party) || s.party[0x15]!=1 || s.party[0x16]!=1) return 0;
    memcpy(&s.master_handle,s.party+0xc,4);s.master=resolve(s.master_handle);
    if (!s.master || s.master==b->actor || s.master_handle==b->handle ||
        !field(read,s.master,0xb4,&type,1) || type!=2 ||
        !field(read,s.master,0x130,&self,4) || self!=s.master_handle ||
        !field(read,s.master,0x138,&target,4) || target!=b->handle ||
        !field(read,s.master,0xd0,&s.master_flags,4) || (s.master_flags&((1u<<6)|(1u<<16))) ||
        !field(read,s.master,0x1f0,&s.master_model,8) || !s.master_model ||
        resolve(b->handle)!=b->actor || resolve(s.master_handle)!=s.master) return 0;
    *out=s;return 1;
}

int xcx_coop_enemy_hp_native_apply(int enabled,XcxCoopEnemyHpNativeState *state,
    Cpu *cpu,uint64_t update_actor,const XcxCoopEnemyHpNativeBinding *binding,
    XcxCoopEnemyHpNativeRead read,XcxCoopEnemyHpNativeResolve resolve,
    XcxCoopEnemyHpNativeOutcome *outcome) {
    if (outcome) memset(outcome,0,sizeof *outcome);
    if (!enabled) return XCX_COOP_HP_NATIVE_DISABLED;
#if defined(__aarch64__)
    /* This first adapter relies on the portable Cpu FP state used by x64.
       The native-AArch64 lowering owns host FPCR separately and is unsupported. */
    return XCX_COOP_HP_NATIVE_ARGUMENT;
#endif
    if (!state) return XCX_COOP_HP_NATIVE_ARGUMENT;
    unsigned unused=0;
    if (!atomic_compare_exchange_strong(&state->used,&unused,1)) return XCX_COOP_HP_NATIVE_USED;
    if (!cpu || !binding || !read || !resolve || !outcome || update_actor!=binding->actor)
        return XCX_COOP_HP_NATIVE_ARGUMENT;
    if (atomic_flag_test_and_set_explicit(&native_busy,memory_order_acquire)) {
        atomic_store_explicit(&native_contended,1,memory_order_relaxed);
        return XCX_COOP_HP_NATIVE_BUSY;
    }
    /* Contention is sticky for this one-shot process experiment. Clearing here
       could erase a failed concurrent acquisition after we acquired busy. */
    int result=XCX_COOP_HP_NATIVE_BINDING;
    if (!own_stack(cpu,update_actor,binding->guest_tls,read)) { result=XCX_COOP_HP_NATIVE_STACK;goto done; }
    NativeSnapshot before,again;
    if (!snapshot(binding,read,resolve,&before) || before.hp!=binding->expected_hp || before.max_hp!=binding->max_hp) goto done;
    XcxCoopEnemyHpGateInput gate={.current_hp=before.hp,.target_hp=binding->target_hp,.max_hp=before.max_hp,
        .update_actor=update_actor,.cached_owner=before.owner,.callback=before.callback,.native_fpcr=cpu->fpcr,
        .actor_flags=before.flags,.cleanup_flags=before.cleanup,.getter_ready=1,.threshold=before.threshold,.latch=before.latch};
    XcxCoopEnemyHpGatePermit permit;
    outcome->gate_result=xcx_coop_enemy_hp_gate(&gate,&permit);
    if (outcome->gate_result!=XCX_COOP_HP_GATE_PERMITTED) { result=XCX_COOP_HP_NATIVE_GATE;goto done; }
    static const uint32_t calls[]={0x1d30e8,0x1ce590,0x1ce74c,0x1cc8f4,0x1cc92c,0x1cc978,
        0x1cc9c4,0x1cf1b0,0x1f8068,0x175c08,0x17573c,0x1d4eac};
    for (unsigned i=0;i<sizeof calls/sizeof calls[0];i++)
        if (!rt_dispatch_lookup(MOD_MAIN_BASE+calls[i])) { result=XCX_COOP_HP_NATIVE_DISPATCH;goto done; }
    if (!snapshot(binding,read,resolve,&again) || memcmp(&before,&again,sizeof before) ||
        !own_stack(cpu,update_actor,binding->guest_tls,read)) goto done;
    if (atomic_load_explicit(&native_contended,memory_order_relaxed)) { result=XCX_COOP_HP_NATIVE_BUSY;goto done; }
    Cpu saved=*cpu;
    uint64_t now=kern_now_ns()/1000000;
    if (binding->deadline_ms<binding->earliest_ms || binding->deadline_ms-binding->earliest_ms>250 ||
        now<binding->earliest_ms || now>binding->deadline_ms) { result=XCX_COOP_HP_NATIVE_TIME;goto done; }
    outcome->called=1;
    uint64_t returned=rt_call(cpu,HP_OVERRIDE,2,(uint64_t)binding->component,(uint64_t)(uint32_t)permit.damage);
    *cpu=saved;rt_fpcr_sync(cpu);
    outcome->returned_hp=(int32_t)(uint32_t)returned;
    result=XCX_COOP_HP_NATIVE_POSTCONDITION;
    NativeSnapshot after;
    if (!snapshot(binding,read,resolve,&after)) goto done;
    outcome->observed_hp=after.hp;
    before.hp=binding->target_hp;
    if (outcome->returned_hp!=binding->target_hp || memcmp(&before,&after,sizeof before) ||
        !snapshot(binding,read,resolve,&again) || memcmp(&after,&again,sizeof after) ||
        atomic_load_explicit(&native_contended,memory_order_relaxed)) goto done;
    result=XCX_COOP_HP_NATIVE_CONFIRMED;
done:
    atomic_flag_clear_explicit(&native_busy,memory_order_release);
    return result;
}
