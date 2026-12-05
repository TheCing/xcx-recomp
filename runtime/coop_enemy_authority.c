#include "coop_enemy_authority.h"
#include <string.h>

static int spec_valid(const XcxCoopEnemyAuthoritySpec *s) {
    return s && s->test_context && s->source_bank_id >= 1 && s->source_bank_id <= 2 &&
        s->source_ordinal < 4096 && s->member_count == 1 && s->enemy_data_id &&
        s->level && s->max_hp > 0;
}
static int spec_equal(const XcxCoopEnemyAuthoritySpec *a, const XcxCoopEnemyAuthoritySpec *b) {
    return a->test_context == b->test_context && a->source_bank_id == b->source_bank_id &&
        a->source_ordinal == b->source_ordinal && a->group_key == b->group_key &&
        a->member_count == b->member_count && a->enemy_data_id == b->enemy_data_id &&
        a->level == b->level && a->max_hp == b->max_hp;
}
static int fresh(uint64_t source, uint64_t now) {
    return source <= now && now-source <= XCX_COOP_ENEMY_AUTH_MAX_AGE_MS;
}
static int local_valid(const XcxCoopEnemyAuthoritySpec *spec,
    const XcxCoopEnemyAuthorityLocal *local, uint64_t now) {
    return local && local->ready == 1 && local->binding && spec_equal(spec,&local->spec) &&
        local->hp > 0 && local->hp <= spec->max_hp && fresh(local->observed_ms,now);
}
static int revoke(XcxCoopEnemyAuthority *s, uint64_t now, uint32_t reason) {
    s->armed = 0;
    s->reason = reason;
    if (now < s->last_tick_ms) now = s->last_tick_ms;
    if (now > s->accept_after_ms) s->accept_after_ms = now;
    s->last_tick_ms = now;
    return XCX_COOP_ENEMY_AUTH_REVOKED;
}
static int advance(XcxCoopEnemyAuthority *s, uint64_t now) {
    if (s->exhausted) return XCX_COOP_ENEMY_AUTH_EXHAUSTED;
    if (now < s->last_tick_ms) return revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_CLOCK);
    if (now-s->last_tick_ms > XCX_COOP_ENEMY_AUTH_MAX_GAP_MS)
        return revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_GAP);
    s->last_tick_ms = now;
    return XCX_COOP_ENEMY_AUTH_UNCHANGED;
}

int xcx_coop_enemy_authority_init(XcxCoopEnemyAuthority *s,
    const XcxCoopEnemyAuthoritySpec *spec, uint64_t incarnation, uint64_t now) {
    if (!s || s->initialized || !spec_valid(spec) || !incarnation) return XCX_COOP_ENEMY_AUTH_INVALID;
    memset(s,0,sizeof *s);
    s->spec = *spec;
    s->incarnation = incarnation;
    s->accept_after_ms = s->last_tick_ms = now;
    s->initialized = 1;
    return XCX_COOP_ENEMY_AUTH_DISARMED;
}
int xcx_coop_enemy_authority_reset(XcxCoopEnemyAuthority *s, uint64_t now) {
    if (!s || !s->initialized) return XCX_COOP_ENEMY_AUTH_INVALID;
    if (s->exhausted) return XCX_COOP_ENEMY_AUTH_EXHAUSTED;
    return revoke(s,now,now < s->last_tick_ms ? XCX_COOP_ENEMY_AUTH_REASON_CLOCK :
        XCX_COOP_ENEMY_AUTH_REASON_LIFECYCLE);
}
int xcx_coop_enemy_authority_select_host(XcxCoopEnemyAuthority *s,
    uint64_t incarnation, uint64_t now) {
    if (!s || !s->initialized || !incarnation) return XCX_COOP_ENEMY_AUTH_INVALID;
    int result = advance(s,now);
    if (result != XCX_COOP_ENEMY_AUTH_UNCHANGED) return result;
    if (incarnation == s->incarnation) return XCX_COOP_ENEMY_AUTH_UNCHANGED;
    for (uint32_t i = 0; i < s->retired_count; ++i)
        if (incarnation == s->retired[i]) return XCX_COOP_ENEMY_AUTH_STALE;
    if (s->retired_count == XCX_COOP_ENEMY_AUTH_RETIRED_LIMIT) {
        revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_EXHAUSTED);
        s->exhausted = 1;
        return XCX_COOP_ENEMY_AUTH_EXHAUSTED;
    }
    s->retired[s->retired_count++] = s->incarnation;
    s->incarnation = incarnation;
    s->epoch_floor = 0;
    memset(&s->last,0,sizeof s->last);
    return revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_HOST);
}
int xcx_coop_enemy_authority_tick(XcxCoopEnemyAuthority *s,
    const XcxCoopEnemyAuthorityLocal *local, uint64_t now) {
    if (!s || !s->initialized || !local) return XCX_COOP_ENEMY_AUTH_INVALID;
    int result = advance(s,now);
    if (result != XCX_COOP_ENEMY_AUTH_UNCHANGED) return result;
    int ready = local_valid(&s->spec,local,now);
    int changed = s->local_seen && (ready != s->local_ready ||
        (ready && local->binding != s->binding));
    int backwards = ready && s->local_seen && s->local_ready && !changed &&
        local->observed_ms < s->local_observed_ms;
    s->local_seen = 1;
    s->local_ready = ready;
    if (ready) {
        s->binding = local->binding;
        if (!backwards) s->local_observed_ms = local->observed_ms;
    }
    if (backwards) return revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_CLOCK);
    if (changed) return revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_LIFECYCLE);
    if (!s->armed) return XCX_COOP_ENEMY_AUTH_DISARMED;
    if (!ready) return revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_LOCAL);
    if (local->hp != s->baseline_hp) return revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_HP);
    if (now < s->last.source_ms || now-s->last.source_ms >= XCX_COOP_ENEMY_AUTH_MAX_GAP_MS)
        return revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_STALE);
    return XCX_COOP_ENEMY_AUTH_ADMITTED;
}
static int snapshot_valid(const XcxCoopEnemyAuthority *s,
    const XcxCoopEnemyAuthoritySnapshot *h, uint64_t now) {
    return h->ready == 1 && h->epoch && h->sequence &&
        spec_equal(&s->spec,&h->spec) && h->hp > 0 && h->hp <= s->spec.max_hp &&
        fresh(h->source_ms,now) && h->source_ms > s->accept_after_ms;
}
int xcx_coop_enemy_authority_admit(XcxCoopEnemyAuthority *s,
    const XcxCoopEnemyAuthoritySnapshot *h,
    const XcxCoopEnemyAuthorityLocal *local, uint64_t now) {
    if (!s || !s->initialized || !h || !local) return XCX_COOP_ENEMY_AUTH_INVALID;
    /* Evaluate against the pre-attempt fence. A local lifecycle failure below
       must consume this explicit, fresh epoch attempt too, not allow a retry. */
    int candidate = !s->armed && !s->exhausted && h->incarnation == s->incarnation &&
        h->epoch > s->epoch_floor && snapshot_valid(s,h,now);
    if (candidate) s->epoch_floor = h->epoch;
    int result = xcx_coop_enemy_authority_tick(s,local,now);
    if (result != XCX_COOP_ENEMY_AUTH_ADMITTED && result != XCX_COOP_ENEMY_AUTH_DISARMED) return result;
    if (s->armed) return XCX_COOP_ENEMY_AUTH_UNCHANGED;
    if (!candidate) {
        if (h->incarnation != s->incarnation || !h->epoch || h->epoch <= s->epoch_floor)
            return XCX_COOP_ENEMY_AUTH_STALE;
        return revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_HOST);
    }
    if (!local_valid(&s->spec,local,now)) return revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_LOCAL);
    if (h->hp != local->hp) return revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_HP);
    s->last = *h;
    s->baseline_hp = h->hp;
    s->binding = local->binding;
    s->armed = 1;
    s->reason = XCX_COOP_ENEMY_AUTH_REASON_NONE;
    return XCX_COOP_ENEMY_AUTH_ADMITTED;
}
int xcx_coop_enemy_authority_accept(XcxCoopEnemyAuthority *s,
    const XcxCoopEnemyAuthoritySnapshot *h,
    const XcxCoopEnemyAuthorityLocal *local, uint64_t now, XcxCoopEnemyHpProposal *out) {
    if (out) memset(out,0,sizeof *out);
    if (!s || !s->initialized || !h || !local || !out) return XCX_COOP_ENEMY_AUTH_INVALID;
    int result = xcx_coop_enemy_authority_tick(s,local,now);
    if (result != XCX_COOP_ENEMY_AUTH_ADMITTED) return result;
    if (h->incarnation != s->incarnation) return XCX_COOP_ENEMY_AUTH_STALE;
    if (!snapshot_valid(s,h,now)) return revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_HOST);
    if (h->epoch != s->last.epoch) {
        if (h->epoch > s->epoch_floor) s->epoch_floor = h->epoch;
        return revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_LIFECYCLE);
    }
    if (h->sequence == s->last.sequence && h->source_ms == s->last.source_ms && h->hp == s->last.hp)
        return XCX_COOP_ENEMY_AUTH_UNCHANGED;
    if (s->last.sequence == UINT64_MAX || h->sequence != s->last.sequence+1 || h->source_ms < s->last.source_ms)
        return revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_ORDER);
    if (h->hp > s->baseline_hp) return revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_HP);
    s->last = *h;
    if (h->hp == s->baseline_hp) return XCX_COOP_ENEMY_AUTH_UNCHANGED;
    out->spec = h->spec;
    out->incarnation = h->incarnation;
    out->epoch = h->epoch;
    out->sequence = h->sequence;
    out->source_ms = h->source_ms;
    out->local_binding = local->binding;
    out->local_observed_ms = local->observed_ms;
    out->proposed_ms = now;
    out->expected_guest_hp = s->baseline_hp;
    out->target_hp = h->hp;
    revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_CONSUMED);
    return XCX_COOP_ENEMY_AUTH_PROPOSAL;
}

static int host_revoke(XcxCoopEnemyAuthorityHost *s, uint64_t now, uint32_t reason) {
    if (now < s->last_tick_ms) now = s->last_tick_ms;
    if (now > s->accept_after_ms) s->accept_after_ms = now;
    s->last_tick_ms = now;
    s->binding = 0;
    s->reason = reason;
    s->snapshot.ready = 0;
    s->snapshot.source_ms = now;
    if (s->snapshot.sequence == UINT64_MAX) {
        s->exhausted = 1;
        s->reason = XCX_COOP_ENEMY_AUTH_REASON_EXHAUSTED;
        return XCX_COOP_ENEMY_AUTH_EXHAUSTED;
    }
    ++s->snapshot.sequence;
    return XCX_COOP_ENEMY_AUTH_REVOKED;
}
int xcx_coop_enemy_authority_host_init(XcxCoopEnemyAuthorityHost *s,
    const XcxCoopEnemyAuthoritySpec *spec, uint64_t incarnation, uint64_t now) {
    if (!s || s->initialized || !spec_valid(spec) || !incarnation) return XCX_COOP_ENEMY_AUTH_INVALID;
    memset(s,0,sizeof *s);
    s->spec = s->snapshot.spec = *spec;
    s->snapshot.incarnation = incarnation;
    s->snapshot.source_ms = s->accept_after_ms = s->last_tick_ms = now;
    s->initialized = 1;
    return XCX_COOP_ENEMY_AUTH_DISARMED;
}
int xcx_coop_enemy_authority_host_reset(XcxCoopEnemyAuthorityHost *s, uint64_t now) {
    if (!s || !s->initialized) return XCX_COOP_ENEMY_AUTH_INVALID;
    if (s->exhausted) return XCX_COOP_ENEMY_AUTH_EXHAUSTED;
    return host_revoke(s,now,now < s->last_tick_ms ? XCX_COOP_ENEMY_AUTH_REASON_CLOCK :
        XCX_COOP_ENEMY_AUTH_REASON_LIFECYCLE);
}
int xcx_coop_enemy_authority_host_update(XcxCoopEnemyAuthorityHost *s,
    const XcxCoopEnemyAuthorityLocal *local, uint64_t now) {
    if (!s || !s->initialized || !local) return XCX_COOP_ENEMY_AUTH_INVALID;
    if (s->exhausted) return XCX_COOP_ENEMY_AUTH_EXHAUSTED;
    if (now < s->last_tick_ms) return host_revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_CLOCK);
    if (now-s->last_tick_ms > XCX_COOP_ENEMY_AUTH_MAX_GAP_MS)
        return host_revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_GAP);
    s->last_tick_ms = now;
    if (!local_valid(&s->spec,local,now))
        return host_revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_LOCAL);
    if (s->snapshot.ready && local->binding != s->binding)
        return host_revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_LIFECYCLE);
    if (!s->snapshot.ready) {
        if (local->observed_ms <= s->accept_after_ms) return XCX_COOP_ENEMY_AUTH_DISARMED;
        if (s->snapshot.epoch == UINT64_MAX) {
            s->exhausted = 1;
            s->reason = XCX_COOP_ENEMY_AUTH_REASON_EXHAUSTED;
            return XCX_COOP_ENEMY_AUTH_EXHAUSTED;
        }
        ++s->snapshot.epoch;
        s->snapshot.sequence = 1;
        s->snapshot.ready = 1;
        s->binding = local->binding;
    } else {
        if (local->observed_ms < s->snapshot.source_ms)
            return host_revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_CLOCK);
        if (local->hp > s->snapshot.hp) return host_revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_HP);
        if (local->observed_ms == s->snapshot.source_ms) {
            if (local->hp == s->snapshot.hp) return XCX_COOP_ENEMY_AUTH_UNCHANGED;
            return host_revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_ORDER);
        }
        if (s->snapshot.sequence == UINT64_MAX)
            return host_revoke(s,now,XCX_COOP_ENEMY_AUTH_REASON_EXHAUSTED);
        ++s->snapshot.sequence;
    }
    s->snapshot.source_ms = local->observed_ms;
    s->snapshot.hp = local->hp;
    s->reason = XCX_COOP_ENEMY_AUTH_REASON_NONE;
    return XCX_COOP_ENEMY_AUTH_READY;
}
int xcx_coop_enemy_authority_host_export(const XcxCoopEnemyAuthorityHost *s,
    XcxCoopEnemyAuthoritySnapshot *out) {
    if (out) memset(out,0,sizeof *out);
    if (!s || !s->initialized || !out) return XCX_COOP_ENEMY_AUTH_INVALID;
    *out = s->snapshot;
    if (s->exhausted) return XCX_COOP_ENEMY_AUTH_EXHAUSTED;
    return s->snapshot.ready ? XCX_COOP_ENEMY_AUTH_READY : XCX_COOP_ENEMY_AUTH_DISARMED;
}
