/* Original pure policy for the two area tuples observed in disposable tests. */
#ifndef XCX_COOP_AREA_GATE_H
#define XCX_COOP_AREA_GATE_H

#include "coop_observe.h"

enum XcxCoopAreaClass {
    XCX_COOP_AREA_UNKNOWN = 0,
    XCX_COOP_AREA_OBSERVED_OVERWORLD = 1,
    XCX_COOP_AREA_OBSERVED_INTERIOR = 2
};

enum { XCX_COOP_AREA_SETTLE_MS = 500, XCX_COOP_AREA_MAX_GAP_MS = 500 };

typedef struct XcxCoopAreaGate {
    uint64_t first_seen_ms, last_seen_ms;
    uint64_t actor, extra_owner, transition_owner;
    uint64_t adjustor, phase_label_pointer;
    uint64_t interior_actor;
    uint32_t handle, candidate, controller_flags;
    uint32_t interior_handle;
    uint8_t tracking;
} XcxCoopAreaGate;

/* No I/O, guest calls or memory accesses through stored pointers. The caller
   supplies a coherent observer snapshot and a generation-validated master
   actor/handle on every step. Returns a candidate class after 500 ms of stable,
   positive-dt observations with no callback or phase label; invalid input,
   rollback or gaps over 500 ms reset the settling interval. A residual label
   remains blocked until the complete idle tuple settles. A zero-initialized
   state is ready to use.

   After a coherent, positive-dt idle interior observation, the remembered
   interior master cannot become an outdoor master merely because the scene
   request changed. A different generation-validated actor/handle binding must
   settle first. Pauses, invalid observations, rollback and gaps retain this
   barrier. Returns that reuse the same interior binding remain blocked by
   design; this is a conservative policy for the observed rebuilding route.

   These are experimental classes, not unique geographic IDs or loaded-world
   proof. Class 1 was observed in NLA and FN112; class 2 in the Barracks, but its
   uniqueness across other interiors is unproven. A caller may log class 2 while
   allowing movement only for class 1. Keep distance, lifecycle, network freshness
   and exact-build guards; this policy cannot detect every streamed transition. */
uint32_t xcx_coop_area_gate_step(XcxCoopAreaGate *state, uint64_t now_ms,
    uint64_t actor, uint32_t handle, float dt, int snapshot_valid,
    const XcxCoopAreaSnapshot *area);
/* Full initialization for a new experiment: forgets the interior binding too.
   Do not call for a pause, transition, loss of observations or network reset;
   step() invalidates settling while retaining its transition barrier. */
void xcx_coop_area_gate_reset(XcxCoopAreaGate *state);

#endif
