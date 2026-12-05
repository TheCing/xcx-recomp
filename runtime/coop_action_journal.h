/* Original pure policy for a future localhost native-jump experiment. */
#ifndef XCX_COOP_ACTION_JOURNAL_H
#define XCX_COOP_ACTION_JOURNAL_H

#include <stdint.h>

enum {
    XCX_COOP_JOURNAL_CAPACITY = 16,
    XCX_COOP_JOURNAL_HISTORY_MS = 500,
    XCX_COOP_JOURNAL_MAX_GAP_MS = 500,
    XCX_COOP_JOURNAL_MAX_AGE_MS = 250,
    XCX_COOP_JOURNAL_START = 1,
    XCX_COOP_JOURNAL_RELEASE = 2
};
enum XcxCoopJournalResult {
    XCX_COOP_JOURNAL_FAULT = -3,
    XCX_COOP_JOURNAL_STALE = -2,
    XCX_COOP_JOURNAL_INVALID = -1,
    XCX_COOP_JOURNAL_EMPTY = 0,
    XCX_COOP_JOURNAL_EVENTS = 1,
    XCX_COOP_JOURNAL_BASELINE = 2,
    XCX_COOP_JOURNAL_DISCONTINUITY = 3
};
typedef struct XcxCoopActionEvent {
    uint64_t sequence, source_ms;
    uint32_t edge;
} XcxCoopActionEvent;
typedef struct XcxCoopActionSnapshot {
    uint64_t epoch, watermark;
    uint32_t ready, count;
    XcxCoopActionEvent events[XCX_COOP_JOURNAL_CAPACITY];
} XcxCoopActionSnapshot;
typedef struct XcxCoopActionJournal {
    XcxCoopActionSnapshot snapshot;
    uint64_t last_ms;
    int clock_seen;
} XcxCoopActionJournal;
typedef struct XcxCoopActionBatch {
    uint32_t count;
    XcxCoopActionEvent events[XCX_COOP_JOURNAL_CAPACITY];
} XcxCoopActionBatch;
typedef struct XcxCoopActionReceiver {
    uint64_t incarnation, epoch, sequence;
    uint64_t last_tick_ms, last_packet_ms, accept_after_ms, last_event_ms;
    int polled, have_packet, reset_gate, live, baseline, disarmed, have_event_time;
} XcxCoopActionReceiver;

/* Zero initialization is sufficient. All APIs are single-owner, bounded pure
   state transitions: no locks, allocation, clocks, I/O, game calls or wire codec.
   Callers supply the existing localhost machine-wide monotonic milliseconds.
   No LAN clock, delivery guarantee or physical-jump guarantee is implied. */

/* Begin a new local actor/area/pause lifecycle, incrementing its opaque epoch.
   Does not reuse an epoch, including after a fault. Epoch exhaustion cannot
   recover inside this sender incarnation. A backwards reset clock faults too.
   RETURNS EVENTS on success, FAULT on exhaustion/rollback, INVALID on NULL. */
int xcx_coop_action_journal_begin(XcxCoopActionJournal *state, uint64_t now_ms);
/* Explicitly mark a lost capture or other continuity failure. Discards history
   and stays disarmed until begin(). The caller must propagate this snapshot. */
void xcx_coop_action_journal_fault(XcxCoopActionJournal *state);
/* Retains original timestamps of START/RELEASE independently of pose sampling.
   History older than 500ms is retired. A seventeenth unexpired edge, sequence
   exhaustion, backwards clock or API gap over 500ms faults the stream. Thus
   sustained capture and every call's work/memory are bounded, not silently lost.
   Invalid edge arguments return INVALID without changing state. */
int xcx_coop_action_journal_append(XcxCoopActionJournal *state, uint64_t now_ms, uint32_t edge);
/* Call during the normal frame/send loop even without actions. The complete
   bounded history is repeated; export never refreshes an edge's source time.
   Unused output slots are zeroed. FAULT still exports a disarmed snapshot. */
int xcx_coop_action_journal_export(XcxCoopActionJournal *state, uint64_t now_ms, XcxCoopActionSnapshot *out);

/* Local lifecycle reset retains source high-water marks but removes authority
   to replay history. Subsequent packets AND unseen edges must be strictly after
   the reset fence; the first valid packet is only a baseline. */
void xcx_coop_action_receiver_reset(XcxCoopActionReceiver *state, uint64_t now_ms);
/* Call once each frame, including frames without packets. A polling gap,
   rollback or a live source age >=500ms returns DISCONTINUITY once and raises
   the reset fence. Consumer must clear scheduling and clean up its old jump. */
int xcx_coop_action_receiver_tick(XcxCoopActionReceiver *state, uint64_t now_ms);
/* Input must first pass transport endpoint/token/version/packet-order checks
   and its sender-incarnation selection (including rejection of predecessors).
   This API additionally checks timestamps and snapshot shape. Incarnation is
   the transport's sender identity, never an actor pointer or generation.
   First packet, new incarnation or newer epoch: BASELINE, no history replay.
   Thereafter only contiguous unseen edges are returned. Repeats: EMPTY.
   Missing/stale/backwards unseen edges or a disarmed sender: DISCONTINUITY,
   no partial batch, and a new local reset fence requiring a fresh baseline.
   Old packets/epochs: STALE; malformed data: INVALID, state unchanged.
   All non-EVENTS results clear out. Accepted event IDs are consumed once even
   if downstream native eligibility later rejects a start.

   This is ingestion, NOT a scheduler: a returned batch may contain both edges
   of a short pulse. A separate bounded consumer must preserve their source
   interval across game frames, or discard a late cycle safely. Never directly
   dispatch every returned edge in one frame. On BASELINE/DISCONTINUITY/reset,
   discard pending schedules and retain same-binding release cleanup; never
   dispatch into a paused/blocked area or a replaced actor. */
int xcx_coop_action_receiver_accept(XcxCoopActionReceiver *state, uint64_t incarnation,
    uint64_t packet_ms, uint64_t now_ms, const XcxCoopActionSnapshot *snapshot, XcxCoopActionBatch *out);

#endif
