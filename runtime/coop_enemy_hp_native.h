/* Synchronous native HP adapter for the observed own-update type-5 route only. */
#ifndef XCX_COOP_ENEMY_HP_NATIVE_H
#define XCX_COOP_ENEMY_HP_NATIVE_H

#include "cpu.h"
#include <stdatomic.h>

typedef int (*XcxCoopEnemyHpNativeRead)(uint64_t address,void *out,size_t size);
typedef uint64_t (*XcxCoopEnemyHpNativeResolve)(uint32_t handle);

typedef struct XcxCoopEnemyHpNativeState {
    /* Zero initialize once. Never reset after an enabled attempt. */
    _Atomic unsigned used;
} XcxCoopEnemyHpNativeState;

typedef struct XcxCoopEnemyHpNativeBinding {
    uint64_t actor, component, guest_tls, earliest_ms, deadline_ms;
    uint32_t handle;
    int32_t expected_hp, target_hp, max_hp;
} XcxCoopEnemyHpNativeBinding;

typedef struct XcxCoopEnemyHpNativeOutcome {
    int called, gate_result;
    int32_t returned_hp, observed_hp;
} XcxCoopEnemyHpNativeOutcome;

enum XcxCoopEnemyHpNativeResult {
    XCX_COOP_HP_NATIVE_DISABLED = 0,
    XCX_COOP_HP_NATIVE_CONFIRMED = 1,
    XCX_COOP_HP_NATIVE_ARGUMENT = -1,
    XCX_COOP_HP_NATIVE_USED = -2,
    XCX_COOP_HP_NATIVE_BUSY = -3,
    XCX_COOP_HP_NATIVE_STACK = -4,
    XCX_COOP_HP_NATIVE_BINDING = -5,
    XCX_COOP_HP_NATIVE_GATE = -6,
    XCX_COOP_HP_NATIVE_DISPATCH = -7,
    XCX_COOP_HP_NATIVE_POSTCONDITION = -8,
    XCX_COOP_HP_NATIVE_TIME = -9
};

/* No configuration, network or authority policy is owned here. Disabled
   makes no reads, resolves or native calls and does not consume state. Caller
   must consume a fresh one-shot authority ticket first, validate positive dt,
   current selected one-member identity/area/master/thread, and pass the Cpu
   synchronized at main+1edd94 for THIS enemy's own preparation callback.
   Every enabled attempt consumes state before later checks. Read/resolve must
   be read-only and may not call guest code. Exact object identities, the saved
   own-update stack prefix and conservative HP gate are checked again here.
   A monotonic clock check immediately before dispatch must lie within caller's
   earliest_ms..deadline_ms, a window no wider than250ms; no time is restamped.

   This first adapter supports the portable/x64 Cpu FP path only; native
   AArch64 lowering is rejected. Contention permanently disarms this helper's
   process lifetime rather than attempting recovery.
   One synchronous call uses the full native enemy override, never a raw HP
   write or lower-layer bypass. Cpu and host FP control are restored on return.
   CONFIRMED requires returned and repeatedly observed HP equal the target on
   the same binding, with sampled ancillary state unchanged. An uncertain call
   is never retried. Stack observations bind this call to the documented native
   ownership route; they do not claim global worker quiescence. */
int xcx_coop_enemy_hp_native_apply(int enabled,XcxCoopEnemyHpNativeState *state,
    Cpu *cpu,uint64_t update_actor,const XcxCoopEnemyHpNativeBinding *binding,
    XcxCoopEnemyHpNativeRead read,XcxCoopEnemyHpNativeResolve resolve,
    XcxCoopEnemyHpNativeOutcome *outcome);

#endif
