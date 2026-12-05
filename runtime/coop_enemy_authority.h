/* Original pure, one-proposal enemy encounter policy. No game-write permission. */
#ifndef XCX_COOP_ENEMY_AUTHORITY_H
#define XCX_COOP_ENEMY_AUTHORITY_H

#include <stdint.h>

enum {
    XCX_COOP_ENEMY_AUTH_MAX_AGE_MS = 250,
    XCX_COOP_ENEMY_AUTH_MAX_GAP_MS = 500,
    XCX_COOP_ENEMY_AUTH_RETIRED_LIMIT = 16
};
enum XcxCoopEnemyAuthorityResult {
    XCX_COOP_ENEMY_AUTH_INVALID = -1,
    XCX_COOP_ENEMY_AUTH_DISARMED = 0,
    XCX_COOP_ENEMY_AUTH_ADMITTED,
    XCX_COOP_ENEMY_AUTH_PROPOSAL,
    XCX_COOP_ENEMY_AUTH_REVOKED,
    XCX_COOP_ENEMY_AUTH_UNCHANGED,
    XCX_COOP_ENEMY_AUTH_READY,
    XCX_COOP_ENEMY_AUTH_STALE,
    XCX_COOP_ENEMY_AUTH_EXHAUSTED
};
enum XcxCoopEnemyAuthorityReason {
    XCX_COOP_ENEMY_AUTH_REASON_NONE = 0,
    XCX_COOP_ENEMY_AUTH_REASON_CLOCK,
    XCX_COOP_ENEMY_AUTH_REASON_GAP,
    XCX_COOP_ENEMY_AUTH_REASON_LOCAL,
    XCX_COOP_ENEMY_AUTH_REASON_HOST,
    XCX_COOP_ENEMY_AUTH_REASON_STALE,
    XCX_COOP_ENEMY_AUTH_REASON_IDENTITY,
    XCX_COOP_ENEMY_AUTH_REASON_HP,
    XCX_COOP_ENEMY_AUTH_REASON_ORDER,
    XCX_COOP_ENEMY_AUTH_REASON_LIFECYCLE,
    XCX_COOP_ENEMY_AUTH_REASON_CONSUMED,
    XCX_COOP_ENEMY_AUTH_REASON_EXHAUSTED
};

typedef struct XcxCoopEnemyAuthoritySpec {
    /* Explicitly configured experiment context, NOT a scene name/universal map ID. */
    uint64_t test_context;
    uint32_t source_bank_id, source_ordinal, group_key, member_count;
    uint16_t enemy_data_id, level;
    int32_t max_hp;
} XcxCoopEnemyAuthoritySpec;

typedef struct XcxCoopEnemyAuthorityLocal {
    XcxCoopEnemyAuthoritySpec spec;
    /* Opaque local lifecycle token: change for actor/component/generation, area,
       pause, readiness or admission-relevant replacement. Never a wire pointer. */
    uint64_t binding, observed_ms;
    int32_t hp;
    uint32_t ready;
} XcxCoopEnemyAuthorityLocal;

typedef struct XcxCoopEnemyAuthoritySnapshot {
    XcxCoopEnemyAuthoritySpec spec;
    uint64_t incarnation, epoch, sequence, source_ms;
    int32_t hp;
    uint32_t ready;
} XcxCoopEnemyAuthoritySnapshot;

typedef struct XcxCoopEnemyHpProposal {
    XcxCoopEnemyAuthoritySpec spec;
    uint64_t incarnation, epoch, sequence, source_ms;
    uint64_t local_binding, local_observed_ms, proposed_ms;
    int32_t expected_guest_hp, target_hp;
} XcxCoopEnemyHpProposal;

typedef struct XcxCoopEnemyAuthority {
    XcxCoopEnemyAuthoritySpec spec;
    XcxCoopEnemyAuthoritySnapshot last;
    uint64_t incarnation, epoch_floor, accept_after_ms, last_tick_ms;
    uint64_t binding, local_observed_ms, retired[XCX_COOP_ENEMY_AUTH_RETIRED_LIMIT];
    int32_t baseline_hp;
    uint32_t retired_count, reason;
    int initialized, armed, exhausted, local_seen, local_ready;
} XcxCoopEnemyAuthority;

typedef struct XcxCoopEnemyAuthorityHost {
    XcxCoopEnemyAuthoritySpec spec;
    XcxCoopEnemyAuthoritySnapshot snapshot;
    uint64_t binding, accept_after_ms, last_tick_ms;
    uint32_t reason;
    int initialized, exhausted;
} XcxCoopEnemyAuthorityHost;

/* All state starts zeroed; init refuses to reinitialize an initialized object.
   Pure single-owner, constant-work APIs: no allocation, I/O, clocks, pointers to
   game objects, native calls, wire codec or memory writes outside these values.
   now/observed/source use the existing same-machine monotonic-ms clock, not LAN
   time. ready means the caller has independently validated the current settled
   context, single-member identity, actor/component lifetime and observations.
   This policy does NOT prove native callback/threshold safety or authorize an
   HP write. Its sole action is one dry-run absolute-HP proposal.

   Specs require nonzero context/data ID/level, bank 1 or 2, ordinal <4096,
   member_count=1 and positive maxHP. Equality includes group (including zero).
   Supply a new local binding token for every relevant local lifecycle. Call
   tick even without packets, and reset on discontinuities not represented by
   the local observation. Fresh observations/source snapshots are <=250 ms old;
   >500 ms API gaps, rollback, or source lease >=500 ms revoke. */
int xcx_coop_enemy_authority_init(XcxCoopEnemyAuthority *state,
    const XcxCoopEnemyAuthoritySpec *spec, uint64_t incarnation, uint64_t now_ms);
/* Explicit upstream-approved host selection only; no timestamp-based election.
   Retired incarnations cannot return. Sixteen replacements are supported;
   exhaustion permanently disarms this policy instance. Selection requires a
   subsequent source timestamp strictly after now, then explicit admission. */
int xcx_coop_enemy_authority_select_host(XcxCoopEnemyAuthority *state,
    uint64_t incarnation, uint64_t now_ms);
int xcx_coop_enemy_authority_reset(XcxCoopEnemyAuthority *state, uint64_t now_ms);
int xcx_coop_enemy_authority_tick(XcxCoopEnemyAuthority *state,
    const XcxCoopEnemyAuthorityLocal *local, uint64_t now_ms);
/* Admission is explicit and only while disarmed: exact spec and fresh equal
   positive host/guest HP, pinned host, epoch strictly above every attempted
   well-formed, fresh matching-spec admission attempt for that host, source
   strictly after the local reset fence. Such an epoch is consumed even if the
   local observation or equal-HP baseline is rejected. Malformed, mismatched or
   stale/future source snapshots revoke but cannot advance the epoch floor.
   Calling admit while armed never refreshes admission or the source lease. */
int xcx_coop_enemy_authority_admit(XcxCoopEnemyAuthority *state,
    const XcxCoopEnemyAuthoritySnapshot *host,
    const XcxCoopEnemyAuthorityLocal *local, uint64_t now_ms);
/* Requires armed state, unchanged guest baseline HP/binding/spec, same epoch,
   contiguous sequence and nondecreasing ORIGINAL source time. An exact repeat
   is inert and does not refresh time. Old/future/stale/conflicting packets from
   the pinned host revoke; other incarnations are ignored as STALE. A positive
   host HP strictly below baseline emits one proposal then retires the epoch,
   before the caller can act. Healing/death revoke. No retries or automatic
   admission; even a rejected/unused proposal needs a newer host epoch and a
   fresh equal-HP baseline. Non-PROPOSAL results zero a non-NULL output. */
int xcx_coop_enemy_authority_accept(XcxCoopEnemyAuthority *state,
    const XcxCoopEnemyAuthoritySnapshot *host,
    const XcxCoopEnemyAuthorityLocal *local, uint64_t now_ms,
    XcxCoopEnemyHpProposal *out);

/* Host lifecycle helper. Caller supplies a unique nonzero process incarnation.
   init/reset and every ready/binding discontinuity export revoked state first;
   a later fresh valid observation begins a strictly newer epoch at sequence 1.
   Changing the configured identity requires a separate configured experiment.
   Healing, dead/invalid observations, API gaps/rollback revoke; a subsequent
   valid observation may begin a new epoch, but the receiver still must admit it.
   Original observed_ms is retained; exporting or repeating an observation never
   restamps HP. Every new valid observation increments sequence; a future caller
   must publish every such sequence or accept receiver revocation on gaps.
   Sequence/epoch exhaustion disarms permanently. No heartbeat or delivery
   guarantee is supplied here. reset deliberately starts a fresh
   encounter even for the same binding, for an explicit new dry-run admission. */
int xcx_coop_enemy_authority_host_init(XcxCoopEnemyAuthorityHost *state,
    const XcxCoopEnemyAuthoritySpec *spec, uint64_t incarnation, uint64_t now_ms);
int xcx_coop_enemy_authority_host_reset(XcxCoopEnemyAuthorityHost *state, uint64_t now_ms);
int xcx_coop_enemy_authority_host_update(XcxCoopEnemyAuthorityHost *state,
    const XcxCoopEnemyAuthorityLocal *local, uint64_t now_ms);
int xcx_coop_enemy_authority_host_export(const XcxCoopEnemyAuthorityHost *state,
    XcxCoopEnemyAuthoritySnapshot *out);

#endif
