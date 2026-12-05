#ifndef XCX_COOP_ENEMY_DEATH_NATIVE_H
#define XCX_COOP_ENEMY_DEATH_NATIVE_H

#include "cpu.h"
#include <stdatomic.h>

typedef int (*XcxCoopEnemyDeathNativeRead)(uint64_t address,void *out,size_t size);
typedef uint64_t (*XcxCoopEnemyDeathNativeResolve)(uint32_t handle);

typedef struct XcxCoopEnemyDeathNativeState {
    /* Zero initialize once. Never reset after an enabled attempt. */
    _Atomic unsigned used;
} XcxCoopEnemyDeathNativeState;

typedef struct XcxCoopEnemyDeathNativeBinding {
    uint64_t actor,component,guest_tls,earliest_ms,deadline_ms;
    uint32_t handle;
    int32_t expected_hp,max_hp;
} XcxCoopEnemyDeathNativeBinding;

typedef struct XcxCoopEnemyDeathNativeOutcome {
    /* gate_result is 1 only after the strict idle-death gate passes. */
    int called,gate_result;
    int32_t returned_hp,observed_hp;
} XcxCoopEnemyDeathNativeOutcome;

enum XcxCoopEnemyDeathNativeResult {
    XCX_COOP_DEATH_NATIVE_DISABLED=0,
    XCX_COOP_DEATH_NATIVE_HP_ZERO_CONFIRMED=1,
    XCX_COOP_DEATH_NATIVE_ARGUMENT=-1,
    XCX_COOP_DEATH_NATIVE_USED=-2,
    XCX_COOP_DEATH_NATIVE_BUSY=-3,
    XCX_COOP_DEATH_NATIVE_STACK=-4,
    XCX_COOP_DEATH_NATIVE_BINDING=-5,
    XCX_COOP_DEATH_NATIVE_GATE=-6,
    XCX_COOP_DEATH_NATIVE_DISPATCH=-7,
    XCX_COOP_DEATH_NATIVE_POSTCONDITION=-8,
    XCX_COOP_DEATH_NATIVE_TIME=-9
};

/* Separate, default-off-at-caller experiment; no configuration, network or
   authority policy lives here. Disabled does no reads/resolves/clock/native
   calls and consumes no state. Every enabled attempt with a state consumes it
   before further checks; contention permanently disarms this helper process.

   Caller must first consume fresh one-shot authority, validate positive dt,
   current selected single-spawn Mesgen identity (bank2/ordinal147/group0),
   area/master/thread, and supply the synchronized Cpu from THIS enemy's own
   main+1edd94 hook. Read/resolve callbacks must never invoke guest code.
   Exact actor/component routes, saved12-frame prefix, TLS, data2139/level28,
   maxHP106381/currentHP>0 and idle participation are checked again. Kind1's
   ordinary death rule must be enabled, with no pending BattleStart/SetDead/
   reward event and a valid queue partition with a free native enqueue slot.
   Any active native effect0x56 entry rejects, without inferring
   its value. Counter/protection/callback must all be zero.

   One full native1d30e8 call applies positive damage equal to current HP. No
   raw HP store, SetDead invocation, reward call or credit synthesis is used.
   The portable/x64 Cpu and host FP control are restored on return; native
   AArch64 lowering is unsupported. Authorization time must be inside the
   original <=250ms window, not a restamped timestamp or uninterruptible span.

   HP_ZERO_CONFIRMED means returned and repeatedly observed HP0 with sampled
   ancillary state unchanged. It is NOT death completion, cleanup, shared kill
   credit or a guarantee of no later native notification/progression. Original
   engine phases perform death afterwards; the read-only observer must report
   that outcome. Never retry an uncertain call or reuse/reset this state. */
int xcx_coop_enemy_death_native_apply(int enabled,XcxCoopEnemyDeathNativeState *state,
    Cpu *cpu,uint64_t update_actor,const XcxCoopEnemyDeathNativeBinding *binding,
    XcxCoopEnemyDeathNativeRead read,XcxCoopEnemyDeathNativeResolve resolve,
    XcxCoopEnemyDeathNativeOutcome *outcome);

#endif
