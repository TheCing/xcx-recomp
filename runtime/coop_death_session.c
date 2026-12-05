#include "coop_death_session.h"
#include <string.h>

static int spec_equal(const XcxCoopEnemyAuthoritySpec *a,const XcxCoopEnemyAuthoritySpec *b) {
    return a->test_context==b->test_context && a->source_bank_id==b->source_bank_id &&
        a->source_ordinal==b->source_ordinal && a->group_key==b->group_key && a->member_count==b->member_count &&
        a->enemy_data_id==b->enemy_data_id && a->level==b->level && a->max_hp==b->max_hp;
}
static int snapshot_equal(const XcxCoopEnemyAuthoritySnapshot *a,const XcxCoopEnemyAuthoritySnapshot *b) {
    return spec_equal(&a->spec,&b->spec) && a->incarnation==b->incarnation && a->epoch==b->epoch &&
        a->sequence==b->sequence && a->source_ms==b->source_ms && a->hp==b->hp && a->ready==b->ready;
}
static int fresh(uint64_t stamp,uint64_t now) { return stamp && stamp<=now && now-stamp<=250; }
static int canonical(const XcxCoopEncounterMessage *m) {
    unsigned char bytes[XCX_COOP_ENCOUNTER_WIRE_SIZE];
    return xcx_coop_death_wire_encode(m,bytes,sizeof bytes)==XCX_COOP_ENCOUNTER_WIRE_PACKET;
}
static void clear(XcxCoopEncounterMessage *out) { if (out) memset(out,0,sizeof *out); }
static uint32_t local_reason(const XcxCoopDeathSession *s,const XcxCoopDeathLocal *d,uint64_t binding,uint64_t now) {
    if (!d || d->local.ready!=1 || !d->local.binding || !fresh(d->local.observed_ms,now) || d->death_complete>1)
        return XCX_COOP_ENCOUNTER_REASON_LOCAL;
    const XcxCoopEnemyAuthorityLocal *l=&d->local;
    if (!spec_equal(&l->spec,&s->offer.snapshot.spec)) return XCX_COOP_ENCOUNTER_REASON_IDENTITY;
    if (binding && l->binding!=binding) return XCX_COOP_ENCOUNTER_REASON_LOCAL;
    if (l->observed_ms<s->local_observed_ms) return XCX_COOP_ENCOUNTER_REASON_CLOCK;
    if (l->hp<0 || l->hp>l->spec.max_hp || (d->death_complete && l->hp!=0)) return XCX_COOP_ENCOUNTER_REASON_HP;
    if (s->config.role==XCX_COOP_ENCOUNTER_GUEST) {
        if (d->death_complete || l->hp!=s->offer.snapshot.hp) return XCX_COOP_ENCOUNTER_REASON_HP;
    } else if ((!l->hp && s->phase!=XCX_COOP_ENCOUNTER_ACTIVE) || (s->pending_zero_ms && l->hp))
        return XCX_COOP_ENCOUNTER_REASON_HP;
    return 0;
}
int xcx_coop_death_session_init(XcxCoopDeathSession *s,const XcxCoopEncounterSessionConfig *c,uint64_t now) {
    if (!s || s->initialized || !c || !c->session_token || !c->test_context || !c->host_incarnation ||
        (c->role!=XCX_COOP_ENCOUNTER_HOST && c->role!=XCX_COOP_ENCOUNTER_GUEST) ||
        (c->role==XCX_COOP_ENCOUNTER_HOST ? c->guest_incarnation!=0 : c->guest_incarnation==0))
        return XCX_COOP_ENCOUNTER_INVALID;
    memset(s,0,sizeof *s);s->config=*c;s->initialized=1;s->started_ms=s->last_tick_ms=now;
    return XCX_COOP_ENCOUNTER_IDLE;
}
int xcx_coop_death_session_abort(XcxCoopDeathSession *s,uint32_t reason,uint64_t now,XcxCoopEncounterMessage *out) {
    clear(out);
    if (!s || !s->initialized || !out) return XCX_COOP_ENCOUNTER_INVALID;
    if (s->phase==XCX_COOP_ENCOUNTER_TERMINAL) return XCX_COOP_ENCOUNTER_STOPPED;
    if (now<s->last_tick_ms) now=s->last_tick_ms;
    s->phase=XCX_COOP_ENCOUNTER_TERMINAL;s->reason=reason;s->last_tick_ms=now;s->pending_count=0;
    if (s->last_sent.snapshot.sequence && s->host_binding &&
        (s->config.role==XCX_COOP_ENCOUNTER_HOST || s->guest_binding)) {
        *out=s->last_sent;out->type=XCX_COOP_ENCOUNTER_REVOKE;out->sender_role=s->config.role;out->message_ms=now;
        out->guest_incarnation=s->config.role==XCX_COOP_ENCOUNTER_GUEST?s->config.guest_incarnation:s->peer_guest_incarnation;
        out->host_binding=s->host_binding;out->guest_binding=s->guest_binding;out->snapshot.ready=0;
    }
    return XCX_COOP_ENCOUNTER_STOPPED;
}
int xcx_coop_death_session_tick(XcxCoopDeathSession *s,uint64_t now,XcxCoopEncounterMessage *out) {
    clear(out);
    if (!s || !s->initialized || !out) return XCX_COOP_ENCOUNTER_INVALID;
    if (s->phase==XCX_COOP_ENCOUNTER_TERMINAL) return XCX_COOP_ENCOUNTER_STOPPED;
    if (now<s->last_tick_ms) return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_CLOCK,now,out);
    if (s->phase!=XCX_COOP_ENCOUNTER_WAITING && now-s->last_tick_ms>500)
        return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_GAP,now,out);
    s->last_tick_ms=now;
    if (s->pending_zero_ms && now-s->pending_zero_ms>250)
        return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_EXPIRED,now,out);
    if ((s->phase==XCX_COOP_ENCOUNTER_WAIT_ACK || s->phase==XCX_COOP_ENCOUNTER_WAIT_LOCAL) &&
        !fresh(s->offer.snapshot.source_ms,now))
        return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_EXPIRED,now,out);
    if (s->phase==XCX_COOP_ENCOUNTER_ACTIVE) {
        uint64_t peer=s->config.role==XCX_COOP_ENCOUNTER_HOST?s->peer_message_ms:s->last_received.snapshot.source_ms;
        if (now<peer || now-peer>=500) return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_EXPIRED,now,out);
        if (!fresh(s->local_observed_ms,now)) return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_LOCAL,now,out);
    }
    return XCX_COOP_ENCOUNTER_IDLE;
}
static void guest_ack(XcxCoopDeathSession *s,const XcxCoopEncounterMessage *m,uint64_t now,XcxCoopEncounterMessage *out) {
    *out=*m;out->type=XCX_COOP_ENCOUNTER_ADMIT_ACK;out->sender_role=XCX_COOP_ENCOUNTER_GUEST;
    out->guest_incarnation=s->config.guest_incarnation;out->guest_binding=s->guest_binding;out->message_ms=now;
    s->last_sent=s->last_ack=*out;
}
int xcx_coop_death_session_observe(XcxCoopDeathSession *s,const XcxCoopDeathLocal *d,uint64_t now,XcxCoopEncounterMessage *out) {
    int result=xcx_coop_death_session_tick(s,now,out);
    if (result!=XCX_COOP_ENCOUNTER_IDLE) return result;
    if (s->phase==XCX_COOP_ENCOUNTER_WAITING) {
        if (s->config.role==XCX_COOP_ENCOUNTER_GUEST) return XCX_COOP_ENCOUNTER_IDLE;
        if (!d || d->death_complete || d->local.ready!=1 || !d->local.binding ||
            d->local.spec.test_context!=s->config.test_context || !fresh(d->local.observed_ms,now) ||
            d->local.observed_ms<=s->started_ms) return XCX_COOP_ENCOUNTER_IDLE;
        const XcxCoopEnemyAuthorityLocal *l=&d->local;
        XcxCoopEncounterMessage m={0};m.type=XCX_COOP_ENCOUNTER_OFFER;m.sender_role=XCX_COOP_ENCOUNTER_HOST;
        m.session_token=s->config.session_token;m.host_binding=l->binding;m.message_ms=now;
        m.snapshot.spec=l->spec;m.snapshot.incarnation=s->config.host_incarnation;
        m.snapshot.epoch=m.snapshot.sequence=1;m.snapshot.source_ms=l->observed_ms;m.snapshot.hp=l->hp;m.snapshot.ready=1;
        if (!canonical(&m)) return XCX_COOP_ENCOUNTER_IDLE;
        s->host_binding=l->binding;s->local_observed_ms=l->observed_ms;
        s->offer=s->last_sent=s->pending[0]=m;s->pending_count=1;s->phase=XCX_COOP_ENCOUNTER_WAIT_ACK;
        *out=m;return XCX_COOP_ENCOUNTER_OFFERED;
    }
    uint64_t binding=s->config.role==XCX_COOP_ENCOUNTER_HOST?s->host_binding:s->guest_binding;
    uint32_t reason=local_reason(s,d,binding,now);
    if (reason) return xcx_coop_death_session_abort(s,reason,now,out);
    const XcxCoopEnemyAuthorityLocal *l=&d->local;
    s->local_observed_ms=l->observed_ms;
    if (s->phase==XCX_COOP_ENCOUNTER_WAIT_ACK) {
        if (l->hp!=s->offer.snapshot.hp) return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_HP,now,out);
        return XCX_COOP_ENCOUNTER_IDLE;
    }
    if (s->phase==XCX_COOP_ENCOUNTER_WAIT_LOCAL) {
        if (l->observed_ms<s->offer.snapshot.source_ms || l->hp!=s->offer.snapshot.hp)
            return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_HP,now,out);
        s->guest_binding=l->binding;s->last_received=s->offer;s->phase=XCX_COOP_ENCOUNTER_ACTIVE;
        guest_ack(s,&s->offer,now,out);return XCX_COOP_ENCOUNTER_ADMITTED;
    }
    if (s->config.role==XCX_COOP_ENCOUNTER_GUEST) return XCX_COOP_ENCOUNTER_IDLE;
    const XcxCoopEnemyAuthoritySnapshot *last=&s->last_sent.snapshot;
    if (l->hp>last->hp) return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_HP,now,out);
    if (l->observed_ms<last->source_ms || (l->observed_ms==last->source_ms && l->hp!=last->hp))
        return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_ORDER,now,out);
    if (!l->hp && !d->death_complete) {
        if (!s->pending_zero_ms) s->pending_zero_ms=l->observed_ms;
        return XCX_COOP_ENCOUNTER_IDLE;
    }
    if (l->observed_ms==last->source_ms && l->hp==last->hp) return XCX_COOP_ENCOUNTER_IDLE;
    if (l->observed_ms<=last->source_ms || l->observed_ms-last->source_ms>500 || last->sequence==UINT64_MAX)
        return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_ORDER,now,out);
    if (s->pending_count==XCX_COOP_ENCOUNTER_PENDING_LIMIT)
        return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_BUFFER,now,out);
    *out=s->last_sent;out->type=l->hp?XCX_COOP_ENCOUNTER_OBSERVATION:XCX_COOP_DEATH_MESSAGE;
    out->guest_incarnation=s->peer_guest_incarnation;out->guest_binding=s->guest_binding;out->message_ms=now;
    out->snapshot.sequence++;out->snapshot.source_ms=l->observed_ms;out->snapshot.hp=l->hp;out->snapshot.ready=l->hp?1:0;
    s->last_sent=*out;
    if (!l->hp) { s->phase=XCX_COOP_ENCOUNTER_TERMINAL;s->reason=XCX_COOP_DEATH_REASON_COMPLETE;s->pending_count=0; }
    else s->pending[s->pending_count++]=*out;
    return XCX_COOP_ENCOUNTER_UPDATED;
}
const XcxCoopEncounterMessage *xcx_coop_death_session_pending_offer(const XcxCoopDeathSession *s) {
    return s && s->initialized && s->phase==XCX_COOP_ENCOUNTER_WAIT_LOCAL?&s->offer:NULL;
}
int xcx_coop_death_session_repeat(XcxCoopDeathSession *s,uint64_t now,XcxCoopEncounterMessage *out) {
    int result=xcx_coop_death_session_tick(s,now,out);
    if (result!=XCX_COOP_ENCOUNTER_IDLE) return result;
    const XcxCoopEncounterMessage *m=s->phase==XCX_COOP_ENCOUNTER_WAIT_ACK?&s->offer:
        s->config.role==XCX_COOP_ENCOUNTER_GUEST && s->phase==XCX_COOP_ENCOUNTER_ACTIVE?&s->last_ack:NULL;
    if (m && fresh(m->message_ms,now) && fresh(m->snapshot.source_ms,now)) *out=*m;
    return XCX_COOP_ENCOUNTER_IDLE;
}
int xcx_coop_death_session_receive(XcxCoopDeathSession *s,const XcxCoopEncounterMessage *m,
    const XcxCoopDeathLocal *d,uint64_t now,XcxCoopEncounterMessage *out,XcxCoopEnemyHpProposal *proposal) {
    if (proposal) memset(proposal,0,sizeof *proposal);
    int result=xcx_coop_death_session_tick(s,now,out);
    if (result!=XCX_COOP_ENCOUNTER_IDLE) return result;
    if (!m || !proposal) return XCX_COOP_ENCOUNTER_INVALID;
    if (m->session_token!=s->config.session_token || m->snapshot.spec.test_context!=s->config.test_context)
        return XCX_COOP_ENCOUNTER_IGNORED;
    if (m->snapshot.incarnation!=s->config.host_incarnation)
        return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_RESTART,now,out);
    if (!canonical(m) || m->sender_role==s->config.role)
        return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_IDENTITY,now,out);
    if (!fresh(m->message_ms,now)) return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_EXPIRED,now,out);
    if (s->phase==XCX_COOP_ENCOUNTER_WAITING) {
        if (s->config.role!=XCX_COOP_ENCOUNTER_GUEST || m->type!=XCX_COOP_ENCOUNTER_OFFER)
            return XCX_COOP_ENCOUNTER_IGNORED;
        if (m->snapshot.epoch!=1 || m->snapshot.sequence!=1 || !fresh(m->snapshot.source_ms,now) ||
            m->snapshot.source_ms<=s->started_ms)
            return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_ORDER,now,out);
        s->offer=*m;s->host_binding=m->host_binding;s->phase=XCX_COOP_ENCOUNTER_WAIT_LOCAL;
        return XCX_COOP_ENCOUNTER_OFFERED;
    }
    if (m->host_binding!=s->host_binding || !spec_equal(&m->snapshot.spec,&s->offer.snapshot.spec))
        return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_IDENTITY,now,out);
    if (m->snapshot.epoch!=1) return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_RESTART,now,out);
    int unbound=m->type==XCX_COOP_ENCOUNTER_REVOKE && !m->guest_incarnation && !m->guest_binding;
    if (s->config.role==XCX_COOP_ENCOUNTER_GUEST && m->type!=XCX_COOP_ENCOUNTER_OFFER && !unbound &&
        (m->guest_incarnation!=s->config.guest_incarnation || m->guest_binding!=s->guest_binding))
        return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_RESTART,now,out);
    if (s->config.role==XCX_COOP_ENCOUNTER_HOST && s->peer_guest_incarnation &&
        (m->guest_incarnation!=s->peer_guest_incarnation || m->guest_binding!=s->guest_binding))
        return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_RESTART,now,out);
    if (m->type==XCX_COOP_ENCOUNTER_REVOKE) return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_PEER,now,out);
    if (!fresh(m->snapshot.source_ms,now)) return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_EXPIRED,now,out);
    if (s->config.role==XCX_COOP_ENCOUNTER_GUEST && s->phase==XCX_COOP_ENCOUNTER_WAIT_LOCAL &&
        m->type==XCX_COOP_ENCOUNTER_OFFER && snapshot_equal(&m->snapshot,&s->offer.snapshot) &&
        m->message_ms==s->offer.message_ms) return XCX_COOP_ENCOUNTER_IGNORED;
    uint64_t binding=s->config.role==XCX_COOP_ENCOUNTER_HOST?s->host_binding:s->guest_binding;
    uint32_t reason=local_reason(s,d,binding,now);
    if (reason) return xcx_coop_death_session_abort(s,reason,now,out);
    const XcxCoopEnemyAuthorityLocal *l=&d->local;
    if (s->config.role==XCX_COOP_ENCOUNTER_GUEST) {
        if (m->type==XCX_COOP_ENCOUNTER_OFFER && snapshot_equal(&m->snapshot,&s->offer.snapshot) &&
            m->message_ms==s->offer.message_ms) {
            if (s->phase==XCX_COOP_ENCOUNTER_ACTIVE) {
                s->local_observed_ms=l->observed_ms;
                if (s->last_ack.snapshot.sequence==m->snapshot.sequence) *out=s->last_ack;
            }
            return XCX_COOP_ENCOUNTER_IGNORED;
        }
        if (s->phase!=XCX_COOP_ENCOUNTER_ACTIVE ||
            (m->type!=XCX_COOP_ENCOUNTER_OBSERVATION && m->type!=XCX_COOP_DEATH_MESSAGE))
            return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_ORDER,now,out);
        const XcxCoopEnemyAuthoritySnapshot *last=&s->last_received.snapshot,*h=&m->snapshot;
        int duplicate=m->type==s->last_received.type && snapshot_equal(h,last) && m->message_ms==s->last_received.message_ms;
        s->local_observed_ms=l->observed_ms;
        if (duplicate) { *out=s->last_ack;return XCX_COOP_ENCOUNTER_IGNORED; }
        if (last->sequence==UINT64_MAX || h->sequence!=last->sequence+1 || h->source_ms<=last->source_ms ||
            m->message_ms<s->last_received.message_ms)
            return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_ORDER,now,out);
        if (h->hp>last->hp) return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_HP,now,out);
        s->last_received=*m;
        if (m->type==XCX_COOP_DEATH_MESSAGE) {
            proposal->spec=h->spec;proposal->incarnation=h->incarnation;proposal->epoch=h->epoch;
            proposal->sequence=h->sequence;proposal->source_ms=h->source_ms;
            proposal->local_binding=l->binding;proposal->local_observed_ms=l->observed_ms;proposal->proposed_ms=now;
            proposal->expected_guest_hp=s->offer.snapshot.hp;proposal->target_hp=0;
            s->last_sent=*m;
            xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_PROPOSAL,now,out);
            return XCX_COOP_ENCOUNTER_PROPOSED;
        }
        guest_ack(s,m,now,out);return XCX_COOP_ENCOUNTER_UPDATED;
    }
    if (m->type!=XCX_COOP_ENCOUNTER_ADMIT_ACK)
        return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_ORDER,now,out);
    if ((l->hp!=s->last_sent.snapshot.hp && !(s->pending_zero_ms && !l->hp)) || d->death_complete)
        return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_HP,now,out);
    if (m->snapshot.sequence<=s->acknowledged_sequence) return XCX_COOP_ENCOUNTER_IGNORED;
    unsigned i;
    for (i=0;i<s->pending_count;i++) if (snapshot_equal(&m->snapshot,&s->pending[i].snapshot)) break;
    if (i==s->pending_count || m->message_ms<s->pending[i].message_ms ||
        (s->peer_message_ms && m->message_ms<s->peer_message_ms))
        return xcx_coop_death_session_abort(s,XCX_COOP_ENCOUNTER_REASON_ORDER,now,out);
    s->peer_guest_incarnation=m->guest_incarnation;s->guest_binding=m->guest_binding;
    s->peer_message_ms=m->message_ms;s->acknowledged_sequence=m->snapshot.sequence;s->local_observed_ms=l->observed_ms;
    s->pending_count-=i+1;memmove(s->pending,s->pending+i+1,s->pending_count*sizeof s->pending[0]);
    int first=s->phase==XCX_COOP_ENCOUNTER_WAIT_ACK;s->phase=XCX_COOP_ENCOUNTER_ACTIVE;
    return first?XCX_COOP_ENCOUNTER_ADMITTED:XCX_COOP_ENCOUNTER_UPDATED;
}
