/* Pure conservative admission predicate for one native nonlethal HP call. */
#ifndef XCX_COOP_ENEMY_HP_GATE_H
#define XCX_COOP_ENEMY_HP_GATE_H

#include <stdint.h>

typedef struct XcxCoopEnemyHpGateInput {
    int32_t current_hp, target_hp, max_hp;
    /* Scalar addresses are compared only, never dereferenced by this module. */
    uint64_t update_actor, cached_owner, callback, native_fpcr;
    uint32_t actor_flags;       /* Native actor+0xd0 through +0xd3. */
    uint32_t cleanup_flags;     /* Native actor+0xd6 byte. */
    uint32_t getter_ready;      /* Exactly1: initialized party getter fast path. */
    uint32_t threshold, latch;  /* Native component+0x3e50 u16 / +0x3e52 byte. */
} XcxCoopEnemyHpGateInput;

typedef struct XcxCoopEnemyHpGatePermit {
    /* Native1d30e8 subtracts a POSITIVE damage argument. */
    int32_t damage;
} XcxCoopEnemyHpGatePermit;

enum XcxCoopEnemyHpGateResult {
    XCX_COOP_HP_GATE_PERMITTED = 1,
    XCX_COOP_HP_GATE_ARGUMENT = -1,
    XCX_COOP_HP_GATE_HP = -2,
    XCX_COOP_HP_GATE_FLAGS = -3,
    XCX_COOP_HP_GATE_OWNER = -4,
    XCX_COOP_HP_GATE_CALLBACK = -5,
    XCX_COOP_HP_GATE_GETTER = -6,
    XCX_COOP_HP_GATE_FP = -7,
    XCX_COOP_HP_GATE_THRESHOLD = -8
};

/* No game reads/calls/writes, allocation, clocks, I/O or retained state.
   Input is immutable; every rejection clears a non-NULL permit. A permit is
   only this arithmetic/metadata predicate, NOT native-write authorization.
   Runtime must separately prove current own-update identity, component/owner
   lifetime, freshness, encounter authority, exact native functions and consume
   the transaction before calling. It must reject changed preconditions and
   never retry an uncertain native result.

   Supports current<=max and0<target<current, with target>=80%max. Nearest guest
   FP rounding is required and enabled FP exception traps are rejected. Native
   positive-int32 SCVTF/multiply100/divide has <0.001 percentage-point rounding
   error here, so the resulting truncated percentage is at least79. Requiring
   threshold<=76 or an already-set latch excludes configured latch activation;
   all known built-in crossing thresholds are<=76. Thresholds77..100 with latch0
   are deliberately unsupported even when a particular reduction would be safe.
   This does not alter or bypass a callback, threshold field or native queue. */
int xcx_coop_enemy_hp_gate(const XcxCoopEnemyHpGateInput *input,
    XcxCoopEnemyHpGatePermit *permit);

#endif
