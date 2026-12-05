#include "coop_action_journal.h"

#include <string.h>

void xcx_coop_action_journal_fault(XcxCoopActionJournal *s) {
    if (!s) return;
    s->snapshot.ready = 0;
    s->snapshot.count = 0;
    memset(s->snapshot.events,0,sizeof s->snapshot.events);
}

int xcx_coop_action_journal_begin(XcxCoopActionJournal *s, uint64_t now) {
    if (!s) return XCX_COOP_JOURNAL_INVALID;
    if (s->snapshot.epoch == UINT64_MAX || (s->clock_seen && now < s->last_ms)) {
        xcx_coop_action_journal_fault(s);
        return XCX_COOP_JOURNAL_FAULT;
    }
    uint64_t epoch = s->snapshot.epoch + 1;
    memset(&s->snapshot,0,sizeof s->snapshot);
    s->snapshot.epoch = epoch;
    s->snapshot.ready = 1;
    s->last_ms = now;
    s->clock_seen = 1;
    return XCX_COOP_JOURNAL_EVENTS;
}

static int advance(XcxCoopActionJournal *s, uint64_t now) {
    if (!s->snapshot.ready) return 0;
    if (now < s->last_ms || now-s->last_ms > XCX_COOP_JOURNAL_MAX_GAP_MS) {
        xcx_coop_action_journal_fault(s);
        return 0;
    }
    s->last_ms = now;
    unsigned expired = 0, count = s->snapshot.count;
    while (expired < count && now-s->snapshot.events[expired].source_ms > XCX_COOP_JOURNAL_HISTORY_MS) expired++;
    if (expired) {
        memmove(s->snapshot.events,s->snapshot.events+expired,(count-expired)*sizeof s->snapshot.events[0]);
        memset(s->snapshot.events+count-expired,0,expired*sizeof s->snapshot.events[0]);
        s->snapshot.count -= expired;
    }
    return 1;
}

int xcx_coop_action_journal_append(XcxCoopActionJournal *s, uint64_t now, uint32_t edge) {
    if (!s || (edge != XCX_COOP_JOURNAL_START && edge != XCX_COOP_JOURNAL_RELEASE)) return XCX_COOP_JOURNAL_INVALID;
    if (!advance(s,now)) return XCX_COOP_JOURNAL_FAULT;
    if (s->snapshot.count >= XCX_COOP_JOURNAL_CAPACITY || s->snapshot.watermark == UINT64_MAX) {
        xcx_coop_action_journal_fault(s);
        return XCX_COOP_JOURNAL_FAULT;
    }
    XcxCoopActionEvent *event = &s->snapshot.events[s->snapshot.count++];
    event->sequence = ++s->snapshot.watermark;
    event->source_ms = now;
    event->edge = edge;
    return XCX_COOP_JOURNAL_EVENTS;
}

int xcx_coop_action_journal_export(XcxCoopActionJournal *s, uint64_t now, XcxCoopActionSnapshot *out) {
    if (!s || !out) return XCX_COOP_JOURNAL_INVALID;
    int valid = advance(s,now);
    XcxCoopActionSnapshot copy = {0};
    copy.epoch = s->snapshot.epoch;
    copy.watermark = s->snapshot.watermark;
    copy.ready = s->snapshot.ready;
    copy.count = s->snapshot.count;
    memcpy(copy.events,s->snapshot.events,copy.count*sizeof copy.events[0]);
    *out = copy;
    return valid ? XCX_COOP_JOURNAL_EVENTS : XCX_COOP_JOURNAL_FAULT;
}

void xcx_coop_action_receiver_reset(XcxCoopActionReceiver *s, uint64_t now) {
    if (!s) return;
    if (!s->reset_gate || now > s->accept_after_ms) s->accept_after_ms = now;
    s->reset_gate = 1;
    s->baseline = s->live = 0;
}

int xcx_coop_action_receiver_tick(XcxCoopActionReceiver *s, uint64_t now) {
    if (!s) return XCX_COOP_JOURNAL_INVALID;
    int broken = (s->polled && (now < s->last_tick_ms || now-s->last_tick_ms > XCX_COOP_JOURNAL_MAX_GAP_MS)) ||
        (s->live && (now < s->last_packet_ms || now-s->last_packet_ms >= XCX_COOP_JOURNAL_MAX_GAP_MS));
    if (broken) {
        uint64_t fence = s->polled && s->last_tick_ms > now ? s->last_tick_ms : now;
        xcx_coop_action_receiver_reset(s,fence);
    }
    s->last_tick_ms = now;
    s->polled = 1;
    return broken ? XCX_COOP_JOURNAL_DISCONTINUITY : XCX_COOP_JOURNAL_EMPTY;
}

static int valid_snapshot(const XcxCoopActionSnapshot *v, uint64_t packet) {
    if (!v || !v->epoch || v->ready > 1 || v->count > XCX_COOP_JOURNAL_CAPACITY || (!v->ready && v->count)) return 0;
    for (unsigned i=0;i<v->count;i++) {
        const XcxCoopActionEvent *e = &v->events[i];
        if (!e->sequence || e->source_ms > packet ||
            (e->edge != XCX_COOP_JOURNAL_START && e->edge != XCX_COOP_JOURNAL_RELEASE) ||
            (i && (v->events[i-1].sequence == UINT64_MAX || e->sequence != v->events[i-1].sequence+1 ||
                e->source_ms < v->events[i-1].source_ms))) return 0;
    }
    return !v->count || v->events[v->count-1].sequence == v->watermark;
}

int xcx_coop_action_receiver_accept(XcxCoopActionReceiver *s, uint64_t incarnation,
    uint64_t packet, uint64_t now, const XcxCoopActionSnapshot *v, XcxCoopActionBatch *out) {
    if (out) memset(out,0,sizeof *out);
    if (!s || !out || !incarnation || !valid_snapshot(v,packet)) return XCX_COOP_JOURNAL_INVALID;
    if (s->have_packet && incarnation == s->incarnation && v->epoch == s->epoch && s->disarmed && v->ready)
        return XCX_COOP_JOURNAL_INVALID;
    if (xcx_coop_action_receiver_tick(s,now) == XCX_COOP_JOURNAL_DISCONTINUITY) return XCX_COOP_JOURNAL_DISCONTINUITY;
    int changed = s->have_packet && incarnation != s->incarnation;
    if (packet > now || now-packet > XCX_COOP_JOURNAL_MAX_AGE_MS ||
        (s->reset_gate && packet <= s->accept_after_ms) ||
        (s->have_packet && (packet < s->last_packet_ms || (changed && packet <= s->last_packet_ms))) ||
        (!changed && s->have_packet && (v->epoch < s->epoch || (v->epoch == s->epoch && v->watermark < s->sequence))))
        return XCX_COOP_JOURNAL_STALE;
    int new_epoch = !s->have_packet || changed || v->epoch != s->epoch;
    if (new_epoch) {
        s->baseline = s->disarmed = s->have_event_time = 0;
        s->last_event_ms = 0;
    }
    s->incarnation = incarnation;
    s->epoch = v->epoch;
    s->last_packet_ms = packet;
    s->have_packet = s->live = 1;
    if (!v->ready) {
        int was_disarmed = s->disarmed;
        s->disarmed = 1;
        s->baseline = 0;
        s->sequence = v->watermark;
        if (!was_disarmed) xcx_coop_action_receiver_reset(s,now);
        return was_disarmed ? XCX_COOP_JOURNAL_EMPTY : XCX_COOP_JOURNAL_DISCONTINUITY;
    }
    if (!s->baseline) {
        s->baseline = 1;
        s->sequence = v->watermark;
        if (v->count && (!s->have_event_time || v->events[v->count-1].source_ms > s->last_event_ms)) {
            s->last_event_ms = v->events[v->count-1].source_ms;
            s->have_event_time = 1;
        }
        return XCX_COOP_JOURNAL_BASELINE;
    }
    if (v->watermark == s->sequence) return XCX_COOP_JOURNAL_EMPTY;
    uint64_t expected = s->sequence;
    for (unsigned i=0;i<v->count;i++) {
        const XcxCoopActionEvent *e = &v->events[i];
        if (e->sequence <= s->sequence) continue;
        if (expected == UINT64_MAX || e->sequence != expected+1 ||
            now-e->source_ms > XCX_COOP_JOURNAL_MAX_AGE_MS ||
            (s->have_event_time && e->source_ms < s->last_event_ms) ||
            (s->reset_gate && e->source_ms <= s->accept_after_ms)) goto lost;
        out->events[out->count++] = *e;
        expected = e->sequence;
    }
    if (expected != v->watermark) goto lost;
    s->sequence = expected;
    s->last_event_ms = out->events[out->count-1].source_ms;
    s->have_event_time = 1;
    return XCX_COOP_JOURNAL_EVENTS;
lost:
    memset(out,0,sizeof *out);
    s->sequence = v->watermark;
    xcx_coop_action_receiver_reset(s,now);
    return XCX_COOP_JOURNAL_DISCONTINUITY;
}
