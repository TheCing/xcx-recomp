/* Original pure encounter handshake around the existing authority policy. */
#ifndef XCX_COOP_ENCOUNTER_SESSION_H
#define XCX_COOP_ENCOUNTER_SESSION_H

#include "coop_encounter_wire.h"

enum { XCX_COOP_ENCOUNTER_PENDING_LIMIT = 8 };
enum XcxCoopEncounterPhase {
    XCX_COOP_ENCOUNTER_WAITING = 0,
    XCX_COOP_ENCOUNTER_WAIT_ACK,
    XCX_COOP_ENCOUNTER_WAIT_LOCAL,
    XCX_COOP_ENCOUNTER_ACTIVE,
    XCX_COOP_ENCOUNTER_TERMINAL
};
enum XcxCoopEncounterResult {
    XCX_COOP_ENCOUNTER_INVALID = -1,
    XCX_COOP_ENCOUNTER_IDLE = 0,
    XCX_COOP_ENCOUNTER_OFFERED,
    XCX_COOP_ENCOUNTER_ADMITTED,
    XCX_COOP_ENCOUNTER_UPDATED,
    XCX_COOP_ENCOUNTER_PROPOSED,
    XCX_COOP_ENCOUNTER_STOPPED,
    XCX_COOP_ENCOUNTER_IGNORED
};
enum XcxCoopEncounterReason {
    XCX_COOP_ENCOUNTER_REASON_NONE = 0,
    XCX_COOP_ENCOUNTER_REASON_CLOCK,
    XCX_COOP_ENCOUNTER_REASON_GAP,
    XCX_COOP_ENCOUNTER_REASON_EXPIRED,
    XCX_COOP_ENCOUNTER_REASON_IDENTITY,
    XCX_COOP_ENCOUNTER_REASON_HP,
    XCX_COOP_ENCOUNTER_REASON_LOCAL,
    XCX_COOP_ENCOUNTER_REASON_ORDER,
    XCX_COOP_ENCOUNTER_REASON_PEER,
    XCX_COOP_ENCOUNTER_REASON_RESTART,
    XCX_COOP_ENCOUNTER_REASON_TRANSPORT,
    XCX_COOP_ENCOUNTER_REASON_BUFFER,
    XCX_COOP_ENCOUNTER_REASON_PROPOSAL
};
typedef struct XcxCoopEncounterSessionConfig {
    uint32_t role;
    uint64_t session_token, test_context, host_incarnation;
    /* Host supplies zero; guest supplies its runtime-unique wire incarnation. */
    uint64_t guest_incarnation;
} XcxCoopEncounterSessionConfig;
typedef struct XcxCoopEncounterSession {
    XcxCoopEncounterSessionConfig config;
    XcxCoopEnemyAuthority authority;
    XcxCoopEnemyAuthorityHost host;
    XcxCoopEncounterMessage offer, last_sent, last_ack;
    XcxCoopEncounterMessage pending[XCX_COOP_ENCOUNTER_PENDING_LIMIT];
    uint64_t started_ms, last_tick_ms, local_observed_ms, peer_message_ms;
    uint64_t host_binding, guest_binding, peer_guest_incarnation, acknowledged_sequence;
    uint32_t phase, reason, pending_count;
    int initialized;
} XcxCoopEncounterSession;

/* Zero-initialize once. No I/O, game reads/writes, clocks or automatic rearm.
   Caller pins an explicit run token/context/host incarnation. Both peers must
   start before the first selected-enemy offer; late joins need a new run.
   Binding tokens include target/area/actor/component lifetime and are opaque.
   All times use the same-machine monotonic clock. */
int xcx_coop_encounter_session_init(XcxCoopEncounterSession *state,
    const XcxCoopEncounterSessionConfig *config, uint64_t now_ms);

/* Fresh full observations normally arrive every100ms. Host first valid sample
   creates exactly one offer; awaiting ACK requires unchanged HP/binding/spec.
   Guest first resolves pending_offer independently, then observe admits it
   once and returns its ACK. Active host publishes EVERY new authority sequence;
   never coalesce outputs. Active guest observations check local divergence.
   Nonempty out->type means send this exact message, preserving both clocks. */
int xcx_coop_encounter_session_observe(XcxCoopEncounterSession *state,
    const XcxCoopEnemyAuthorityLocal *local, uint64_t now_ms,
    XcxCoopEncounterMessage *out);

/* Call for every decoded message in order, with a fresh cached local observation
   for active validation (NULL is allowed while staging the first offer).
   OFFER is staged first; getter below exposes its exact key for guest lookup.
   ACK also receipts each accepted observation. Original ACK time drives host
   peer liveness; duplicate ACKs cannot refresh it. Host ACKs must match an exact
   pending snapshot. ACK-local host HP must equal its latest published snapshot;
   route changed host observations through observe before draining ACKs so no
   observed damage/healing can be hidden between published sequences.
   Guest sequence loss/reorder and sender/guest restart stop.
   A guest HP proposal is returned once, with terminal revocation already set;
   it is diagnostic output only. No native HP call or retry is authorized. */
int xcx_coop_encounter_session_receive(XcxCoopEncounterSession *state,
    const XcxCoopEncounterMessage *message,
    const XcxCoopEnemyAuthorityLocal *local, uint64_t now_ms,
    XcxCoopEncounterMessage *out, XcxCoopEnemyHpProposal *proposal);
const XcxCoopEncounterMessage *xcx_coop_encounter_session_pending_offer(
    const XcxCoopEncounterSession *state);

/* Tick each master frame, including packet silence. Offer lifetime <=250ms;
   active peer lease <500ms, API gap >500ms/rollback stops. Call abort immediately
   for target/area/binding changes, dropped/coalesced output, socket error or
   receive-budget exhaustion. No pending output may be silently discarded.
   Optional repeat copies the ORIGINAL offer/last ACK only while still fresh;
   it does not create a new HP observation, sequence or timestamp. */
int xcx_coop_encounter_session_tick(XcxCoopEncounterSession *state,
    uint64_t now_ms, XcxCoopEncounterMessage *out);
int xcx_coop_encounter_session_abort(XcxCoopEncounterSession *state,
    uint32_t reason, uint64_t now_ms, XcxCoopEncounterMessage *out);
int xcx_coop_encounter_session_repeat(XcxCoopEncounterSession *state,
    uint64_t now_ms, XcxCoopEncounterMessage *out);

/* All output messages/proposals are zeroed unless emitted. WAITING may persist
   without a selected enemy. Once an offer exists any failure is terminal;
   reinitializing this object or admitting another encounter is refused. */
#endif
