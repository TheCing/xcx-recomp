#include "coop_area_gate.h"

#include <math.h>
#include <string.h>

void xcx_coop_area_gate_reset(XcxCoopAreaGate *state) {
    if (state) memset(state, 0, sizeof *state);
}

static void reset_settling(XcxCoopAreaGate *state) {
    uint64_t interior_actor = state->interior_actor;
    uint32_t interior_handle = state->interior_handle;
    memset(state, 0, sizeof *state);
    state->interior_actor = interior_actor;
    state->interior_handle = interior_handle;
}

static uint32_t area_class(const XcxCoopAreaSnapshot *area) {
    if (!area || memcmp(area->map_name, "ma9990", sizeof "ma9990") ||
        area->extra_available != 1 || !area->extra_owner || area->extra_id != 0 ||
        area->controller_available != 1 || !area->transition_owner ||
        area->transition_active || area->callback || (area->adjustor & 1) ||
        area->phase_label_pointer || area->phase_label[0]) return 0;
    /* The exact native final-completion/reset paths clear the phase label
       along with the callback. A residual label is not the observed idle
       tuple, even when callback presence alone reports inactive. */
    if (area->scene_type == 0) return XCX_COOP_AREA_OBSERVED_OVERWORLD;
    if (area->scene_type == 1) return XCX_COOP_AREA_OBSERVED_INTERIOR;
    return 0;
}

uint32_t xcx_coop_area_gate_step(XcxCoopAreaGate *state, uint64_t now_ms,
    uint64_t actor, uint32_t handle, float dt, int snapshot_valid,
    const XcxCoopAreaSnapshot *area) {
    if (!state) return 0;
    uint32_t candidate = snapshot_valid ? area_class(area) : 0;
    if (!candidate || !actor || !handle || handle == UINT32_MAX ||
        !isfinite(dt) || dt <= 0) {
        reset_settling(state);
        return 0;
    }
    if (candidate == XCX_COOP_AREA_OBSERVED_INTERIOR) {
        state->interior_actor = actor;
        state->interior_handle = handle;
    } else if (state->interior_actor == actor && state->interior_handle == handle) {
        // Live Barracks return changes scene_type before the old interior
        // actors are replaced. Waiting longer on those actors is insufficient.
        reset_settling(state);
        return 0;
    }
    int changed = !state->tracking || state->actor != actor || state->handle != handle ||
        state->candidate != candidate || state->extra_owner != area->extra_owner ||
        state->transition_owner != area->transition_owner ||
        state->controller_flags != area->controller_flags || state->adjustor != area->adjustor ||
        state->phase_label_pointer != area->phase_label_pointer;
    if (changed || now_ms < state->last_seen_ms ||
        now_ms - state->last_seen_ms > XCX_COOP_AREA_MAX_GAP_MS) {
        reset_settling(state);
        state->tracking = 1;
        state->first_seen_ms = now_ms;
        state->actor = actor;
        state->handle = handle;
        state->candidate = candidate;
        state->extra_owner = area->extra_owner;
        state->transition_owner = area->transition_owner;
        state->controller_flags = area->controller_flags;
        state->adjustor = area->adjustor;
        state->phase_label_pointer = area->phase_label_pointer;
    }
    state->last_seen_ms = now_ms;
    return now_ms - state->first_seen_ms >= XCX_COOP_AREA_SETTLE_MS ? candidate : 0;
}
