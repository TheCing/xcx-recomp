#include "coop_action_playback.h"

#include <string.h>

static int status(const XcxCoopActionPlayback *s) {
    return s->cleanup ? XCX_COOP_PLAYBACK_CLEANUP : s->armed ? XCX_COOP_PLAYBACK_IDLE : XCX_COOP_PLAYBACK_FAULT;
}

static void retain_cleanup(XcxCoopActionPlayback *s) {
    if (s->cleanup) return;
    if (s->active || (s->inflight && s->pending.edge == XCX_COOP_JOURNAL_START)) {
        s->cleanup = 1;
        s->cleanup_owner = s->active ? s->active_binding : s->pending.binding;
    }
}

static void clear_timeline(XcxCoopActionPlayback *s) {
    s->count = 0;
    s->inflight = 0;
    memset(s->events,0,sizeof s->events);
    memset(&s->pending,0,sizeof s->pending);
}

static int fault(XcxCoopActionPlayback *s, enum XcxCoopPlaybackFault reason) {
    retain_cleanup(s);
    clear_timeline(s);
    s->armed = 0;
    s->reason = reason;
    return status(s);
}

int xcx_coop_action_playback_reset(XcxCoopActionPlayback *s, uint64_t binding, uint64_t now, int forget) {
    if (!s || (forget != 0 && forget != 1)) return XCX_COOP_PLAYBACK_INVALID;
    if (forget) {
        s->cleanup = s->active = 0;
        s->cleanup_owner = s->active_binding = 0;
    } else retain_cleanup(s);
    clear_timeline(s);
    s->binding = binding;
    s->armed = binding != 0;
    s->source_seen = s->step_seen = 0;
    s->last_source_sequence = s->last_source_ms = 0;
    s->reason = s->cleanup ? XCX_COOP_PLAYBACK_REASON_RESET : XCX_COOP_PLAYBACK_REASON_NONE;
    if (s->clock_seen && now < s->last_api_ms) return fault(s,XCX_COOP_PLAYBACK_REASON_CLOCK);
    s->clock_seen = 1;
    s->last_api_ms = s->last_step_ms = now;
    if (s->next_request_id == UINT64_MAX) return fault(s,XCX_COOP_PLAYBACK_REASON_EXHAUSTED);
    return s->cleanup ? XCX_COOP_PLAYBACK_CLEANUP : XCX_COOP_PLAYBACK_IDLE;
}

int xcx_coop_action_playback_enqueue(XcxCoopActionPlayback *s, uint64_t binding,
    uint64_t now, const XcxCoopActionBatch *batch) {
    if (!s || !batch) return XCX_COOP_PLAYBACK_INVALID;
    if (s->cleanup || !s->armed) return status(s);
    if (s->inflight) return XCX_COOP_PLAYBACK_WAIT_ACK;
    if (!binding || binding != s->binding) return fault(s,XCX_COOP_PLAYBACK_REASON_BINDING);
    if (now < s->last_api_ms) return fault(s,XCX_COOP_PLAYBACK_REASON_CLOCK);
    if (batch->count > XCX_COOP_JOURNAL_CAPACITY) return fault(s,XCX_COOP_PLAYBACK_REASON_QUEUE);
    for (unsigned i=0;i<batch->count;i++) {
        const XcxCoopActionEvent *e = &batch->events[i];
        if (!e->sequence || (e->edge != XCX_COOP_JOURNAL_START && e->edge != XCX_COOP_JOURNAL_RELEASE))
            return XCX_COOP_PLAYBACK_INVALID;
        if (e->source_ms > now || (i && e->source_ms < batch->events[i-1].source_ms))
            return fault(s,XCX_COOP_PLAYBACK_REASON_CLOCK);
        if (i && (batch->events[i-1].sequence == UINT64_MAX || e->sequence != batch->events[i-1].sequence+1))
            return fault(s,XCX_COOP_PLAYBACK_REASON_SEQUENCE);
    }
    if (batch->count && s->source_seen) {
        if (batch->events[batch->count-1].sequence <= s->last_source_sequence) return XCX_COOP_PLAYBACK_STALE;
        if (s->last_source_sequence == UINT64_MAX || batch->events[0].sequence != s->last_source_sequence+1)
            return fault(s,XCX_COOP_PLAYBACK_REASON_SEQUENCE);
        if (batch->events[0].source_ms < s->last_source_ms) return fault(s,XCX_COOP_PLAYBACK_REASON_CLOCK);
    }
    if (batch->count > XCX_COOP_JOURNAL_CAPACITY-s->count) return fault(s,XCX_COOP_PLAYBACK_REASON_QUEUE);
    memcpy(s->events+s->count,batch->events,batch->count*sizeof batch->events[0]);
    s->count += batch->count;
    if (batch->count) {
        s->last_source_sequence = batch->events[batch->count-1].sequence;
        s->last_source_ms = batch->events[batch->count-1].source_ms;
        s->source_seen = 1;
    }
    s->last_api_ms = now;
    return XCX_COOP_PLAYBACK_IDLE;
}

static XcxCoopActionEvent pop(XcxCoopActionPlayback *s) {
    XcxCoopActionEvent event = s->events[0];
    --s->count;
    memmove(s->events,s->events+1,s->count*sizeof s->events[0]);
    memset(s->events+s->count,0,sizeof s->events[0]);
    return event;
}

static int request(XcxCoopActionPlayback *s, const XcxCoopActionEvent *event,
    uint64_t now, uint64_t frame, XcxCoopActionRequest *out) {
    if (s->next_request_id == UINT64_MAX) return fault(s,XCX_COOP_PLAYBACK_REASON_EXHAUSTED);
    s->pending = (XcxCoopActionRequest){++s->next_request_id,s->binding,event->sequence,
        event->source_ms,now,frame,event->edge};
    s->inflight = s->emitted_seen = 1;
    s->last_emitted_frame = frame;
    *out = s->pending;
    return XCX_COOP_PLAYBACK_EDGE;
}

int xcx_coop_action_playback_step(XcxCoopActionPlayback *s, uint64_t binding,
    uint64_t now, uint64_t frame, XcxCoopActionRequest *out) {
    if (out) memset(out,0,sizeof *out);
    if (!s || !out) return XCX_COOP_PLAYBACK_INVALID;
    if (s->cleanup || !s->armed) return status(s);
    if (!binding || binding != s->binding) return fault(s,XCX_COOP_PLAYBACK_REASON_BINDING);
    if (now < s->last_api_ms || (s->step_seen &&
        (frame < s->last_frame_id || now-s->last_step_ms > XCX_COOP_PLAYBACK_MAX_GAP_MS)))
        return fault(s,XCX_COOP_PLAYBACK_REASON_CLOCK);
    s->last_api_ms = s->last_step_ms = now;
    s->last_frame_id = frame;
    s->step_seen = 1;
    if (s->inflight) {
        if (frame != s->pending.frame_id || now-s->pending.dispatch_ms > XCX_COOP_PLAYBACK_MAX_GAP_MS)
            return fault(s,XCX_COOP_PLAYBACK_REASON_CLOCK);
        return XCX_COOP_PLAYBACK_WAIT_ACK;
    }
    if (s->active && (s->active_binding != binding || now < s->active_dispatch_ms))
        return fault(s,XCX_COOP_PLAYBACK_REASON_BINDING);
    if (s->active && now-s->active_dispatch_ms >= XCX_COOP_PLAYBACK_MAX_HOLD_MS)
        return fault(s,XCX_COOP_PLAYBACK_REASON_HOLD);
    if (s->emitted_seen && frame == s->last_emitted_frame) return XCX_COOP_PLAYBACK_IDLE;
    // Each iteration removes one publication or returns; at most16 iterations.
    while (s->count) {
        const XcxCoopActionEvent event = s->events[0];
        if (event.edge == XCX_COOP_JOURNAL_START) {
            if (s->active || now-event.source_ms > XCX_COOP_PLAYBACK_MAX_START_AGE_MS) { pop(s);continue; }
            if (event.source_ms > UINT64_MAX-XCX_COOP_PLAYBACK_DELAY_MS)
                return fault(s,XCX_COOP_PLAYBACK_REASON_CLOCK);
            if (now < event.source_ms+XCX_COOP_PLAYBACK_DELAY_MS) return XCX_COOP_PLAYBACK_IDLE;
            pop(s);
            return request(s,&event,now,frame,out);
        }
        if (!s->active) { pop(s);continue; }
        if (event.source_ms < s->active_source_ms) return fault(s,XCX_COOP_PLAYBACK_REASON_CLOCK);
        uint64_t hold = event.source_ms-s->active_source_ms;
        if (hold > XCX_COOP_PLAYBACK_MAX_HOLD_MS) return fault(s,XCX_COOP_PLAYBACK_REASON_HOLD);
        if (s->active_dispatch_ms > UINT64_MAX-hold) return fault(s,XCX_COOP_PLAYBACK_REASON_CLOCK);
        if (now < s->active_dispatch_ms+hold || frame <= s->active_frame_id) return XCX_COOP_PLAYBACK_IDLE;
        pop(s);
        return request(s,&event,now,frame,out);
    }
    return XCX_COOP_PLAYBACK_IDLE;
}

int xcx_coop_action_playback_ack(XcxCoopActionPlayback *s, uint64_t id, uint64_t binding, int called) {
    if (!s || (called != 0 && called != 1)) return XCX_COOP_PLAYBACK_INVALID;
    if (!s->inflight || s->pending.id != id || s->pending.binding != binding) return XCX_COOP_PLAYBACK_STALE;
    XcxCoopActionRequest p = s->pending;
    s->inflight = 0;
    memset(&s->pending,0,sizeof s->pending);
    if (p.edge == XCX_COOP_JOURNAL_START) {
        if (called) {
            s->active = 1;
            s->active_binding = p.binding;
            s->active_source_ms = p.source_ms;
            s->active_dispatch_ms = p.dispatch_ms;
            s->active_frame_id = p.frame_id;
        }
        return XCX_COOP_PLAYBACK_IDLE;
    }
    if (!called) return fault(s,XCX_COOP_PLAYBACK_REASON_RELEASE);
    s->active = 0;
    s->active_binding = 0;
    return XCX_COOP_PLAYBACK_IDLE;
}

uint64_t xcx_coop_action_playback_cleanup_binding(const XcxCoopActionPlayback *s) {
    return s && s->cleanup ? s->cleanup_owner : 0;
}

int xcx_coop_action_playback_cleanup_done(XcxCoopActionPlayback *s, uint64_t binding) {
    if (!s) return XCX_COOP_PLAYBACK_INVALID;
    if (!s->cleanup || !binding || binding != s->cleanup_owner) return XCX_COOP_PLAYBACK_STALE;
    s->cleanup = s->active = 0;
    s->cleanup_owner = s->active_binding = 0;
    return XCX_COOP_PLAYBACK_IDLE;
}
