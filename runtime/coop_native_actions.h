/* Original guarded native-action prototype for the checked XCX build only. */
#ifndef XCX_COOP_NATIVE_ACTIONS_H
#define XCX_COOP_NATIVE_ACTIONS_H

#include "cpu.h"

typedef struct XcxCoopNativeActionBinding {
    uint32_t master_handle, follower_handle;
    uint64_t master, actor, component, child;
} XcxCoopNativeActionBinding;

typedef uint64_t (*XcxCoopNativeActionResolve)(uint32_t handle);
typedef struct XcxCoopNativeActions {
    uint64_t last_edge_id;
} XcxCoopNativeActions;

enum XcxCoopNativeActionEdge {
    XCX_COOP_JUMP_START = 1,
    XCX_COOP_JUMP_END = 2
};
enum XcxCoopNativeActionResult {
    XCX_COOP_ACTION_DISABLED = 0,
    XCX_COOP_ACTION_CALLED = 1,
    XCX_COOP_ACTION_INVALID = -1,
    XCX_COOP_ACTION_DUPLICATE = -2,
    XCX_COOP_ACTION_BINDING = -3,
    XCX_COOP_ACTION_QUEUE = -4,
    XCX_COOP_ACTION_INELIGIBLE = -5,
    XCX_COOP_ACTION_DISPATCH = -6,
    XCX_COOP_ACTION_PAYLOAD = -7
};

/* Explicit opt-in only. Disabled returns without reads, writes, or native calls.
   Caller owns one zero-initialized state on the original actor-update thread,
   validates the exact build, and gates dt, network freshness and transitions.
   update_actor must be the actor currently executing that update, never slot0.
   resolve must perform a read-only live generation check, without guest calls.

   edge_id must be positive and strictly increasing for the state lifetime.
   Every recognized newer edge is consumed even if a later guard rejects it;
   retrying a rejected start after landing must not replay that old jump. Keep
   edge IDs increasing across actor replacement and reconnect; the caller must
   baseline new remote flags without submitting an old rising edge.

   Checks slot1 ownership, exact native families and bounded queue integrity.
   Requires an empty control queue and at least one free movement queue entry.
   Direct native prerequisites include readable action data (index -1 or0..31),
   state-machine header, tag records (1..308), and optional shared actor context.
   The native object graph must already be fully initialized and live; these
   checks cannot prove every downstream native pointer or subscriber is safe.
   Jump start uses the original native eligibility helper; end does not require
   grounded eligibility. Physics/collision remain entirely native. CPU and FPCR
   are restored after every call. No transforms, input routing or camera owner
   are written here. The original event publisher can have native side effects.

   CALLED means the guarded event publisher returned, not that its queue accepted
   the event, the actor jumped, or gameplay/camera isolation has been verified.
   Repeated reads are not an atomic lifetime lock; this relies on the update
   thread boundary. Feeding AT_JumpAll edges approximates airborne state, not
   original button press/release timing or exact jump height. */
int xcx_coop_native_action_apply(int enabled, XcxCoopNativeActions *state, Cpu *cpu,
    uint64_t update_actor, const XcxCoopNativeActionBinding *binding,
    XcxCoopNativeActionResolve resolve, uint64_t edge_id,
    enum XcxCoopNativeActionEdge edge);

#endif
