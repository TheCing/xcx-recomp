/* Separate pure, one-epoch death-state experiment; no native operation. */
#ifndef XCX_COOP_DEATH_SESSION_H
#define XCX_COOP_DEATH_SESSION_H
#include "coop_encounter_session.h"

enum { XCX_COOP_DEATH_REASON_COMPLETE = XCX_COOP_ENCOUNTER_REASON_PROPOSAL+1 };
typedef struct XcxCoopDeathLocal {
    XcxCoopEnemyAuthorityLocal local;
    /* Host only: caller independently observed HP0, native kind1 dead1 and
       rule2 disabled on the pinned enemy's own callback. This bit supplies
       evidence to the pure policy; it cannot authorize or cause native death. */
    uint32_t death_complete;
} XcxCoopDeathLocal;
typedef struct XcxCoopDeathSession {
    XcxCoopEncounterSessionConfig config;
    XcxCoopEncounterMessage offer,last_sent,last_ack,last_received;
    XcxCoopEncounterMessage pending[XCX_COOP_ENCOUNTER_PENDING_LIMIT];
    uint64_t started_ms,last_tick_ms,local_observed_ms,peer_message_ms;
    uint64_t host_binding,guest_binding,peer_guest_incarnation,acknowledged_sequence;
    uint64_t pending_zero_ms;
    uint32_t phase,reason,pending_count;
    int initialized;
} XcxCoopDeathSession;

/* Zero-init once. Reuses existing config/result/phase/reason enums. Fixed epoch1,
   explicit token/context/pinned host, startup fence, equal positive baseline.
   Both peers must start before OFFER. No reset/rearm/retry/new epoch API.
   The caller retains lifecycle/target/area ownership and aborts on any change;
   a natural host target clear is allowed only after verified native death.
   Same-machine monotonic times, fresh source/local/message<=250ms, peer lease
   <500ms, API gap<=500ms. New source observations normally arrive every100ms.
   Every output must be sent unchanged; failed/dropped send or drain-budget
   exhaustion requires abort. Transport never coalesces policy observations. */
int xcx_coop_death_session_init(XcxCoopDeathSession *state,
    const XcxCoopEncounterSessionConfig *config,uint64_t now_ms);
int xcx_coop_death_session_observe(XcxCoopDeathSession *state,
    const XcxCoopDeathLocal *local,uint64_t now_ms,XcxCoopEncounterMessage *out);
int xcx_coop_death_session_receive(XcxCoopDeathSession *state,
    const XcxCoopEncounterMessage *message,const XcxCoopDeathLocal *local,
    uint64_t now_ms,XcxCoopEncounterMessage *out,XcxCoopEnemyHpProposal *proposal);
const XcxCoopEncounterMessage *xcx_coop_death_session_pending_offer(const XcxCoopDeathSession *state);
int xcx_coop_death_session_tick(XcxCoopDeathSession *state,uint64_t now_ms,XcxCoopEncounterMessage *out);
int xcx_coop_death_session_abort(XcxCoopDeathSession *state,uint32_t reason,uint64_t now_ms,XcxCoopEncounterMessage *out);
int xcx_coop_death_session_repeat(XcxCoopDeathSession *state,uint64_t now_ms,XcxCoopEncounterMessage *out);

/* Positive host HP must be monotonic; unchanged or damaged values publish real
   contiguous observations, never fabricated baseline HP. Guest HP must remain
   the admitted positive baseline throughout. Host ready1/HP0/death_complete1
   emits one bound DEATH packet, returns UPDATED and becomes terminal before
   returning. Guest consumes its continuous source chain and emits one proposal
   target_hp0, returns PROPOSED and becomes terminal BEFORE returning it.
   This output is an experiment ticket, not native-call permission or kill/
   reward attribution. All other outputs are zero. Repeats preserve original
   clocks; DEATH is never retransmitted by this policy. HP0 without completed
   native death is silent for at most250ms from its original observation; any
   subsequent positive HP revokes. The source/peer lease remains in force and
   no synthetic positive observation or zero heartbeat is published. ACK host-
   local HP must equal the latest published HP except during that already
   observed zero stage: observe before draining ACKs. */
#endif
