#include "coop_encounter_session.h"
#include <string.h>

static int spec_equal(const XcxCoopEnemyAuthoritySpec *a, const XcxCoopEnemyAuthoritySpec *b) {
    return a->test_context==b->test_context && a->source_bank_id==b->source_bank_id &&
        a->source_ordinal==b->source_ordinal && a->group_key==b->group_key &&
        a->member_count==b->member_count && a->enemy_data_id==b->enemy_data_id &&
        a->level==b->level && a->max_hp==b->max_hp;
}
static int snapshot_equal(const XcxCoopEnemyAuthoritySnapshot *a, const XcxCoopEnemyAuthoritySnapshot *b) {
    return spec_equal(&a->spec,&b->spec) && a->incarnation==b->incarnation && a->epoch==b->epoch &&
        a->sequence==b->sequence && a->source_ms==b->source_ms && a->hp==b->hp && a->ready==b->ready;
}
static int fresh(uint64_t stamp, uint64_t now) {
    return stamp && stamp<=now && now-stamp<=XCX_COOP_ENEMY_AUTH_MAX_AGE_MS;
}
static uint32_t local_reason(const XcxCoopEnemyAuthorityLocal *l,
    const XcxCoopEnemyAuthoritySpec *spec, uint64_t binding, uint64_t now) {
    if (!l || l->ready!=1 || !l->binding || !fresh(l->observed_ms,now)) return XCX_COOP_ENCOUNTER_REASON_LOCAL;
    if (!spec_equal(&l->spec,spec)) return XCX_COOP_ENCOUNTER_REASON_IDENTITY;
    if (binding && l->binding!=binding) return XCX_COOP_ENCOUNTER_REASON_LOCAL;
    if (l->hp<=0 || l->hp>spec->max_hp) return XCX_COOP_ENCOUNTER_REASON_HP;
    return XCX_COOP_ENCOUNTER_REASON_NONE;
}
static uint32_t authority_reason(uint32_t reason) {
    switch (reason) {
    case XCX_COOP_ENEMY_AUTH_REASON_HP: return XCX_COOP_ENCOUNTER_REASON_HP;
    case XCX_COOP_ENEMY_AUTH_REASON_ORDER: return XCX_COOP_ENCOUNTER_REASON_ORDER;
    case XCX_COOP_ENEMY_AUTH_REASON_CLOCK: return XCX_COOP_ENCOUNTER_REASON_CLOCK;
    case XCX_COOP_ENEMY_AUTH_REASON_GAP: return XCX_COOP_ENCOUNTER_REASON_GAP;
    case XCX_COOP_ENEMY_AUTH_REASON_STALE: return XCX_COOP_ENCOUNTER_REASON_EXPIRED;
    case XCX_COOP_ENEMY_AUTH_REASON_IDENTITY: return XCX_COOP_ENCOUNTER_REASON_IDENTITY;
    default: return XCX_COOP_ENCOUNTER_REASON_LOCAL;
    }
}
static void clear_message(XcxCoopEncounterMessage *out) { if (out) memset(out,0,sizeof *out); }

int xcx_coop_encounter_session_init(XcxCoopEncounterSession *s,
    const XcxCoopEncounterSessionConfig *c, uint64_t now) {
    if (!s || s->initialized || !c || !c->session_token || !c->test_context || !c->host_incarnation ||
        (c->role!=XCX_COOP_ENCOUNTER_HOST && c->role!=XCX_COOP_ENCOUNTER_GUEST) ||
        (c->role==XCX_COOP_ENCOUNTER_HOST ? c->guest_incarnation!=0 : c->guest_incarnation==0))
        return XCX_COOP_ENCOUNTER_INVALID;
    memset(s,0,sizeof *s); s->config=*c; s->initialized=1;
    s->started_ms=s->last_tick_ms=now;
    return XCX_COOP_ENCOUNTER_IDLE;
}
int xcx_coop_encounter_session_abort(XcxCoopEncounterSession *s,
    uint32_t reason, uint64_t now, XcxCoopEncounterMessage *out) {
    clear_message(out);
    if (!s || !s->initialized || !out) return XCX_COOP_ENCOUNTER_INVALID;
    if (s->phase==XCX_COOP_ENCOUNTER_TERMINAL) return XCX_COOP_ENCOUNTER_STOPPED;
    if (now<s->last_tick_ms) now=s->last_tick_ms;
    s->phase=XCX_COOP_ENCOUNTER_TERMINAL; s->reason=reason; s->last_tick_ms=now;
    s->pending_count=0;
    if (s->authority.initialized) xcx_coop_enemy_authority_reset(&s->authority,now);
    if (s->host.initialized) xcx_coop_enemy_authority_host_reset(&s->host,now);
    /* An unadmitted guest has no canonical binding to publish in a revocation. */
    if (s->last_sent.snapshot.sequence && s->host_binding &&
        (s->config.role==XCX_COOP_ENCOUNTER_HOST || s->guest_binding)) {
        *out=s->last_sent; out->type=XCX_COOP_ENCOUNTER_REVOKE;
        out->sender_role=s->config.role; out->message_ms=now;
        out->guest_incarnation=s->config.role==XCX_COOP_ENCOUNTER_GUEST ?
            s->config.guest_incarnation : s->peer_guest_incarnation;
        out->host_binding=s->host_binding; out->guest_binding=s->guest_binding;
        out->snapshot.ready=0;
    }
    return XCX_COOP_ENCOUNTER_STOPPED;
}
int xcx_coop_encounter_session_tick(XcxCoopEncounterSession *s,
    uint64_t now, XcxCoopEncounterMessage *out) {
    clear_message(out);
    if (!s || !s->initialized || !out) return XCX_COOP_ENCOUNTER_INVALID;
    if (s->phase==XCX_COOP_ENCOUNTER_TERMINAL) return XCX_COOP_ENCOUNTER_STOPPED;
    if (now<s->last_tick_ms) return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_CLOCK,now,out);
    if (s->phase!=XCX_COOP_ENCOUNTER_WAITING && now-s->last_tick_ms>XCX_COOP_ENEMY_AUTH_MAX_GAP_MS)
        return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_GAP,now,out);
    s->last_tick_ms=now;
    if ((s->phase==XCX_COOP_ENCOUNTER_WAIT_ACK || s->phase==XCX_COOP_ENCOUNTER_WAIT_LOCAL) &&
        !fresh(s->offer.snapshot.source_ms,now))
        return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_EXPIRED,now,out);
    if (s->phase==XCX_COOP_ENCOUNTER_ACTIVE) {
        uint64_t peer=s->config.role==XCX_COOP_ENCOUNTER_HOST ? s->peer_message_ms : s->authority.last.source_ms;
        if (now<peer || now-peer>=XCX_COOP_ENEMY_AUTH_MAX_GAP_MS)
            return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_EXPIRED,now,out);
        if (!fresh(s->local_observed_ms,now))
            return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_LOCAL,now,out);
    }
    return XCX_COOP_ENCOUNTER_IDLE;
}
static void host_message(XcxCoopEncounterSession *s, uint32_t type, uint64_t now,
    XcxCoopEncounterMessage *out) {
    out->type=type; out->sender_role=XCX_COOP_ENCOUNTER_HOST;
    out->session_token=s->config.session_token; out->guest_incarnation=s->peer_guest_incarnation;
    out->host_binding=s->host_binding; out->guest_binding=s->guest_binding;
    out->message_ms=now; out->snapshot=s->host.snapshot;
}
static void guest_ack(XcxCoopEncounterSession *s, const XcxCoopEncounterMessage *received,
    uint64_t now, XcxCoopEncounterMessage *out) {
    *out=*received; out->type=XCX_COOP_ENCOUNTER_ADMIT_ACK;
    out->sender_role=XCX_COOP_ENCOUNTER_GUEST; out->message_ms=now;
    out->guest_incarnation=s->config.guest_incarnation; out->guest_binding=s->guest_binding;
    s->last_ack=s->last_sent=*out;
}
int xcx_coop_encounter_session_observe(XcxCoopEncounterSession *s,
    const XcxCoopEnemyAuthorityLocal *l, uint64_t now, XcxCoopEncounterMessage *out) {
    int status=xcx_coop_encounter_session_tick(s,now,out);
    if (status!=XCX_COOP_ENCOUNTER_IDLE) return status;
    if (s->phase==XCX_COOP_ENCOUNTER_WAITING) {
        if (s->config.role==XCX_COOP_ENCOUNTER_GUEST) return XCX_COOP_ENCOUNTER_IDLE;
        if (!l || l->ready!=1 || l->spec.test_context!=s->config.test_context ||
            !fresh(l->observed_ms,now) || l->observed_ms<=s->started_ms)
            return XCX_COOP_ENCOUNTER_IDLE;
        /* The session start fence is checked above. Initialize the existing
           authority immediately before this fresh original observation. */
        if (xcx_coop_enemy_authority_host_init(&s->host,&l->spec,s->config.host_incarnation,l->observed_ms-1)
            !=XCX_COOP_ENEMY_AUTH_DISARMED) return XCX_COOP_ENCOUNTER_IDLE;
        int result=xcx_coop_enemy_authority_host_update(&s->host,l,now);
        if (result!=XCX_COOP_ENEMY_AUTH_READY)
            return xcx_coop_encounter_session_abort(s,authority_reason(s->host.reason),now,out);
        s->host_binding=l->binding; s->local_observed_ms=l->observed_ms;
        host_message(s,XCX_COOP_ENCOUNTER_OFFER,now,out);
        s->offer=s->last_sent=s->pending[0]=*out; s->pending_count=1;
        s->phase=XCX_COOP_ENCOUNTER_WAIT_ACK;
        return XCX_COOP_ENCOUNTER_OFFERED;
    }
    const XcxCoopEnemyAuthoritySpec *spec=&s->offer.snapshot.spec;
    uint64_t binding=s->config.role==XCX_COOP_ENCOUNTER_HOST ? s->host_binding : s->guest_binding;
    uint32_t reason=local_reason(l,spec,binding,now);
    if (reason) return xcx_coop_encounter_session_abort(s,reason,now,out);
    if (l->observed_ms<s->local_observed_ms)
        return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_CLOCK,now,out);
    s->local_observed_ms=l->observed_ms;
    if (s->phase==XCX_COOP_ENCOUNTER_WAIT_ACK) {
        if (l->hp!=s->offer.snapshot.hp)
            return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_HP,now,out);
        return XCX_COOP_ENCOUNTER_IDLE;
    }
    if (s->phase==XCX_COOP_ENCOUNTER_WAIT_LOCAL) {
        if (l->observed_ms<s->offer.snapshot.source_ms)
            return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_LOCAL,now,out);
        if (xcx_coop_enemy_authority_init(&s->authority,spec,s->config.host_incarnation,
                s->offer.snapshot.source_ms-1)!=XCX_COOP_ENEMY_AUTH_DISARMED)
            return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_IDENTITY,now,out);
        int result=xcx_coop_enemy_authority_admit(&s->authority,&s->offer.snapshot,l,now);
        if (result!=XCX_COOP_ENEMY_AUTH_ADMITTED)
            return xcx_coop_encounter_session_abort(s,authority_reason(s->authority.reason),now,out);
        s->guest_binding=l->binding; s->phase=XCX_COOP_ENCOUNTER_ACTIVE;
        guest_ack(s,&s->offer,now,out);
        return XCX_COOP_ENCOUNTER_ADMITTED;
    }
    if (s->config.role==XCX_COOP_ENCOUNTER_GUEST) {
        int result=xcx_coop_enemy_authority_tick(&s->authority,l,now);
        if (result!=XCX_COOP_ENEMY_AUTH_ADMITTED)
            return xcx_coop_encounter_session_abort(s,authority_reason(s->authority.reason),now,out);
        return XCX_COOP_ENCOUNTER_IDLE;
    }
    int result=xcx_coop_enemy_authority_host_update(&s->host,l,now);
    if (result==XCX_COOP_ENEMY_AUTH_UNCHANGED) return XCX_COOP_ENCOUNTER_IDLE;
    if (result!=XCX_COOP_ENEMY_AUTH_READY)
        return xcx_coop_encounter_session_abort(s,authority_reason(s->host.reason),now,out);
    if (s->pending_count==XCX_COOP_ENCOUNTER_PENDING_LIMIT)
        return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_BUFFER,now,out);
    host_message(s,XCX_COOP_ENCOUNTER_OBSERVATION,now,out);
    s->last_sent=s->pending[s->pending_count++]=*out;
    return XCX_COOP_ENCOUNTER_UPDATED;
}
const XcxCoopEncounterMessage *xcx_coop_encounter_session_pending_offer(const XcxCoopEncounterSession *s) {
    return s && s->initialized && s->phase==XCX_COOP_ENCOUNTER_WAIT_LOCAL ? &s->offer : NULL;
}
int xcx_coop_encounter_session_repeat(XcxCoopEncounterSession *s,
    uint64_t now, XcxCoopEncounterMessage *out) {
    int status=xcx_coop_encounter_session_tick(s,now,out);
    if (status!=XCX_COOP_ENCOUNTER_IDLE) return status;
    const XcxCoopEncounterMessage *copy=s->phase==XCX_COOP_ENCOUNTER_WAIT_ACK ? &s->offer :
        s->config.role==XCX_COOP_ENCOUNTER_GUEST && s->phase==XCX_COOP_ENCOUNTER_ACTIVE ? &s->last_ack : NULL;
    if (copy && fresh(copy->message_ms,now) && fresh(copy->snapshot.source_ms,now)) *out=*copy;
    return XCX_COOP_ENCOUNTER_IDLE;
}
int xcx_coop_encounter_session_receive(XcxCoopEncounterSession *s,
    const XcxCoopEncounterMessage *m, const XcxCoopEnemyAuthorityLocal *l,
    uint64_t now, XcxCoopEncounterMessage *out, XcxCoopEnemyHpProposal *proposal) {
    if (proposal) memset(proposal,0,sizeof *proposal);
    int status=xcx_coop_encounter_session_tick(s,now,out);
    if (status!=XCX_COOP_ENCOUNTER_IDLE) return status;
    if (!m || !proposal) return XCX_COOP_ENCOUNTER_INVALID;
    if (m->session_token!=s->config.session_token || m->snapshot.spec.test_context!=s->config.test_context)
        return XCX_COOP_ENCOUNTER_IGNORED;
    if (m->snapshot.incarnation!=s->config.host_incarnation)
        return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_RESTART,now,out);
    if (m->sender_role==s->config.role || !fresh(m->message_ms,now) ||
        !m->snapshot.source_ms || m->message_ms<m->snapshot.source_ms)
        return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_EXPIRED,now,out);
    if (s->phase==XCX_COOP_ENCOUNTER_WAITING && s->config.role==XCX_COOP_ENCOUNTER_GUEST) {
        if (m->type!=XCX_COOP_ENCOUNTER_OFFER) return XCX_COOP_ENCOUNTER_IGNORED;
        if (!m->host_binding || m->guest_binding || m->guest_incarnation || m->snapshot.ready!=1 ||
            m->snapshot.sequence!=1 || !m->snapshot.epoch || !fresh(m->snapshot.source_ms,now) ||
            m->snapshot.source_ms<=s->started_ms)
            return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_IDENTITY,now,out);
        s->offer=*m; s->host_binding=m->host_binding; s->phase=XCX_COOP_ENCOUNTER_WAIT_LOCAL;
        return XCX_COOP_ENCOUNTER_OFFERED;
    }
    if (s->phase==XCX_COOP_ENCOUNTER_WAITING) return XCX_COOP_ENCOUNTER_IGNORED;
    if (m->host_binding!=s->host_binding || !spec_equal(&m->snapshot.spec,&s->offer.snapshot.spec))
        return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_IDENTITY,now,out);
    int unbound_revoke=m->type==XCX_COOP_ENCOUNTER_REVOKE && !m->guest_incarnation && !m->guest_binding;
    if (s->config.role==XCX_COOP_ENCOUNTER_GUEST && m->type!=XCX_COOP_ENCOUNTER_OFFER && !unbound_revoke &&
        (m->guest_incarnation!=s->config.guest_incarnation || m->guest_binding!=s->guest_binding))
        return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_RESTART,now,out);
    if (s->config.role==XCX_COOP_ENCOUNTER_HOST && s->peer_guest_incarnation &&
        (m->guest_incarnation!=s->peer_guest_incarnation || m->guest_binding!=s->guest_binding))
        return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_RESTART,now,out);
    if (m->type==XCX_COOP_ENCOUNTER_REVOKE)
        return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_PEER,now,out);
    if (!fresh(m->snapshot.source_ms,now))
        return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_EXPIRED,now,out);
    if (s->config.role==XCX_COOP_ENCOUNTER_GUEST) {
        if (m->type==XCX_COOP_ENCOUNTER_OFFER && snapshot_equal(&m->snapshot,&s->offer.snapshot) &&
            m->message_ms==s->offer.message_ms && !m->guest_incarnation && !m->guest_binding) {
            if (s->phase==XCX_COOP_ENCOUNTER_ACTIVE) {
                uint32_t reason=local_reason(l,&s->offer.snapshot.spec,s->guest_binding,now);
                if (reason) return xcx_coop_encounter_session_abort(s,reason,now,out);
                int result=xcx_coop_enemy_authority_tick(&s->authority,l,now);
                if (result!=XCX_COOP_ENEMY_AUTH_ADMITTED)
                    return xcx_coop_encounter_session_abort(s,authority_reason(s->authority.reason),now,out);
                s->local_observed_ms=l->observed_ms;
                if (s->last_ack.snapshot.sequence==m->snapshot.sequence) *out=s->last_ack;
            }
            return XCX_COOP_ENCOUNTER_IGNORED;
        }
        if (m->type!=XCX_COOP_ENCOUNTER_OBSERVATION || s->phase!=XCX_COOP_ENCOUNTER_ACTIVE)
            return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_ORDER,now,out);
        uint32_t reason=local_reason(l,&s->offer.snapshot.spec,s->guest_binding,now);
        if (reason) return xcx_coop_encounter_session_abort(s,reason,now,out);
        int duplicate=snapshot_equal(&m->snapshot,&s->authority.last);
        int result=xcx_coop_enemy_authority_accept(&s->authority,&m->snapshot,l,now,proposal);
        if (result==XCX_COOP_ENEMY_AUTH_PROPOSAL) {
            s->last_sent=*m;
            xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_PROPOSAL,now,out);
            return XCX_COOP_ENCOUNTER_PROPOSED;
        }
        if (result!=XCX_COOP_ENEMY_AUTH_UNCHANGED)
            return xcx_coop_encounter_session_abort(s,authority_reason(s->authority.reason),now,out);
        s->local_observed_ms=l->observed_ms;
        if (duplicate) *out=s->last_ack;
        else guest_ack(s,m,now,out);
        return XCX_COOP_ENCOUNTER_UPDATED;
    }
    if (m->type!=XCX_COOP_ENCOUNTER_ADMIT_ACK || !m->guest_incarnation || !m->guest_binding)
        return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_ORDER,now,out);
    uint32_t reason=local_reason(l,&s->offer.snapshot.spec,s->host_binding,now);
    if (reason) return xcx_coop_encounter_session_abort(s,reason,now,out);
    if (l->observed_ms<s->local_observed_ms)
        return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_CLOCK,now,out);
    /* ACK handling cannot consume a new HP observation without publishing its
       sequence. Route changed host HP through observe before draining ACKs. */
    if (l->hp!=s->host.snapshot.hp)
        return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_HP,now,out);
    if (m->snapshot.sequence<=s->acknowledged_sequence) return XCX_COOP_ENCOUNTER_IGNORED;
    unsigned index;
    for (index=0;index<s->pending_count;index++)
        if (snapshot_equal(&m->snapshot,&s->pending[index].snapshot)) break;
    if (index==s->pending_count || (s->peer_message_ms && m->message_ms<s->peer_message_ms))
        return xcx_coop_encounter_session_abort(s,XCX_COOP_ENCOUNTER_REASON_ORDER,now,out);
    s->peer_guest_incarnation=m->guest_incarnation; s->guest_binding=m->guest_binding;
    s->peer_message_ms=m->message_ms; s->acknowledged_sequence=m->snapshot.sequence;
    s->local_observed_ms=l->observed_ms;
    s->pending_count-=index+1;
    memmove(s->pending,s->pending+index+1,s->pending_count*sizeof s->pending[0]);
    int first=s->phase==XCX_COOP_ENCOUNTER_WAIT_ACK;
    s->phase=XCX_COOP_ENCOUNTER_ACTIVE;
    return first ? XCX_COOP_ENCOUNTER_ADMITTED : XCX_COOP_ENCOUNTER_UPDATED;
}
