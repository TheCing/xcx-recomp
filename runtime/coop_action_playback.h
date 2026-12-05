/* Original bounded pure scheduler for the experimental native jump journal. */
#ifndef XCX_COOP_ACTION_PLAYBACK_H
#define XCX_COOP_ACTION_PLAYBACK_H

#include "coop_action_journal.h"

enum {
    XCX_COOP_PLAYBACK_DELAY_MS = 150,
    XCX_COOP_PLAYBACK_MAX_START_AGE_MS = 250,
    XCX_COOP_PLAYBACK_MAX_HOLD_MS = 2000,
    XCX_COOP_PLAYBACK_MAX_GAP_MS = 500
};
enum XcxCoopPlaybackResult {
    XCX_COOP_PLAYBACK_STALE = -2,
    XCX_COOP_PLAYBACK_INVALID = -1,
    XCX_COOP_PLAYBACK_IDLE = 0,
    XCX_COOP_PLAYBACK_EDGE = 1,
    XCX_COOP_PLAYBACK_CLEANUP = 2,
    XCX_COOP_PLAYBACK_WAIT_ACK = 3,
    XCX_COOP_PLAYBACK_FAULT = 4
};
enum XcxCoopPlaybackFault {
    XCX_COOP_PLAYBACK_REASON_NONE,
    XCX_COOP_PLAYBACK_REASON_RESET,
    XCX_COOP_PLAYBACK_REASON_BINDING,
    XCX_COOP_PLAYBACK_REASON_CLOCK,
    XCX_COOP_PLAYBACK_REASON_QUEUE,
    XCX_COOP_PLAYBACK_REASON_SEQUENCE,
    XCX_COOP_PLAYBACK_REASON_HOLD,
    XCX_COOP_PLAYBACK_REASON_RELEASE,
    XCX_COOP_PLAYBACK_REASON_EXHAUSTED
};
typedef struct XcxCoopActionRequest {
    uint64_t id, binding, source_sequence, source_ms, dispatch_ms, frame_id;
    uint32_t edge;
} XcxCoopActionRequest;
typedef struct XcxCoopActionPlayback {
    uint64_t binding, cleanup_owner, next_request_id;
    uint64_t last_api_ms, last_step_ms, last_frame_id, last_emitted_frame;
    uint64_t last_source_sequence, last_source_ms;
    uint64_t active_binding, active_source_ms, active_dispatch_ms, active_frame_id;
    unsigned count;
    int armed, clock_seen, step_seen, emitted_seen, source_seen, active, cleanup, inflight;
    enum XcxCoopPlaybackFault reason;
    XcxCoopActionRequest pending;
    XcxCoopActionEvent events[XCX_COOP_JOURNAL_CAPACITY];
} XcxCoopActionPlayback;

/* Zero initialize once. Single owner only; no I/O, allocation, native calls,
   input access or clock reads. Binding tokens are caller-owned nonzero opaque
   lifecycle IDs, never pointers. Caller still validates actor, positive dt,
   area, peer freshness and native eligibility immediately before every call.
   Milliseconds use the existing shared localhost monotonic clock.

   EDGE is a one-shot request, not proof of a native jump. Dispatch immediately
   on that frame, then ack before another step/enqueue/reset. A request is never
   returned twice. Native rejection consumes a start permanently. Publication
   intervals do not prove equal physical arcs or collision behavior. */

/* Clear the timeline and invalidate outstanding request IDs. With forget=0,
   an accepted or possibly dispatched in-flight start retains a release cleanup
   obligation. Returns CLEANUP until the caller confirms cleanup_done. With
   forget=1, the caller asserts the old binding is no longer owned/live; discard
   its obligation WITHOUT a call to that old actor. Use this only for actual
   binding/component replacement. Binding0 leaves dispatch disabled.
   Clock rollback or exhausted request IDs cannot rearm through reset. */
int xcx_coop_action_playback_reset(XcxCoopActionPlayback *state, uint64_t binding,
    uint64_t now_ms, int forget_old_binding);
/* Accept an already validated, contiguous journal batch for this binding.
   Preserves repeated starts/orphan releases as ordered publications. At most16
   pending events. A queue/sequence/clock failure discards pending starts and
   requests cleanup if a start may be active. Entire duplicate batches return
   STALE without mutation; a mixed old/new batch is a continuity fault.
   Does not accept batches while cleanup, unarmed, or awaiting acknowledgment. */
int xcx_coop_action_playback_enqueue(XcxCoopActionPlayback *state, uint64_t binding,
    uint64_t now_ms, const XcxCoopActionBatch *batch);
/* Call once per validated follower frame, including frames without events.
   Frame IDs must be monotonic. At most one EDGE per frame; other results zero
   out_request. An unacknowledged request is never reissued; advancing to a new
   frame without its immediate acknowledgment faults with conservative cleanup.
   START waits until source+150ms; starts older than250ms are
   consumed without a call. Active START overlap and inactive RELEASE are also
   consumed. A positive hold releases on a later frame at/after actual start
   dispatch + original source interval. A late release becomes due immediately;
   native release rejection is delegated to cleanup, never retried here.
   A hold reaching2000ms, clock/frame rollback or >500ms stepping gap faults the
   timeline. CLEANUP is a status only, never an old-binding release request. */
int xcx_coop_action_playback_step(XcxCoopActionPlayback *state, uint64_t current_binding,
    uint64_t now_ms, uint64_t frame_id, XcxCoopActionRequest *out_request);
/* called=1 only when the guarded native publisher returned CALLED, otherwise0.
   The immediately preceding step's dispatch time is the actual start time.
   Old/wrong request IDs or bindings return STALE and cannot change a new actor.
   A release rejection returns CLEANUP and requires reset before rearming. */
int xcx_coop_action_playback_ack(XcxCoopActionPlayback *state, uint64_t request_id,
    uint64_t binding, int called);
/* Existing actor cleanup owns its bounded retries/suspension and area guards.
   Only call cleanup_done after its release succeeded. Binding replacement must
   use reset(...,forget=1), never direct a cleanup call to the previous actor.
   cleanup_done clears the obligation; a fault still requires reset to rearm. */
uint64_t xcx_coop_action_playback_cleanup_binding(const XcxCoopActionPlayback *state);
int xcx_coop_action_playback_cleanup_done(XcxCoopActionPlayback *state, uint64_t binding);

#endif
