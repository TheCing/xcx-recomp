#include "coop_local_provider.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

typedef struct Packet {
    uint64_t stamp;
    size_t size;
    unsigned char bytes[XCX_LOCAL_PACKET_CAPACITY];
} Packet;
struct XcxLocalProvider {
    atomic_flag lock;
    uint64_t owner;
    XcxLocalSnapshot s;
    unsigned ready, peer, removed, pumping, sending;
    Packet queue[XCX_LOCAL_QUEUE_CAPACITY];
};
static int enter(XcxLocalProvider *p, uint64_t owner) {
    if (!p || !owner || owner != p->owner) return XCX_LOCAL_REJECTED;
    return atomic_flag_test_and_set_explicit(&p->lock, memory_order_acquire) ?
        XCX_LOCAL_BUSY : XCX_LOCAL_OK;
}
static void leave(XcxLocalProvider *p) {
    atomic_flag_clear_explicit(&p->lock, memory_order_release);
}
static void close_locked(XcxLocalProvider *p) {
    if (p->s.state == 4) return;
    p->s.state = 3;
    if (!p->s.operation) p->s.operation = 2;
    p->s.rejected += p->s.queued;
    p->s.queued = 0;
}
static void uncertain(XcxLocalProvider *p) {
    close_locked(p);
    p->s.faulted = 1;
    p->s.done = 0;
}
XcxLocalProvider *xcx_local_create(int enabled, uint64_t owner, uint64_t local, uint64_t remote) {
    if (!enabled || !owner || !local || !remote || local == remote) return NULL;
    XcxLocalProvider *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    atomic_flag_clear(&p->lock);
    p->owner = owner;
    p->s.local_peer = local; p->s.remote_peer = remote;
    p->s.state = 1;
    return p;
}
int xcx_local_install_listener(XcxLocalProvider *p, uint64_t owner, uint64_t listener) {
    int r = enter(p, owner); if (r != 1) return r;
    r = listener && p->s.state == 1 && !p->s.listener && !p->pumping && !p->s.faulted;
    if (r) p->s.listener = listener;
    leave(p); return r;
}
int xcx_local_connect(XcxLocalProvider *p, uint64_t owner) {
    int r = enter(p, owner); if (r != 1) return r;
    r = p->s.state == 1 && p->s.listener && !p->s.faulted;
    if (r) p->s.state = 2;
    leave(p); return r;
}
int xcx_local_stage_start(XcxLocalProvider *p, uint64_t owner) {
    int r = enter(p, owner); if (r != 1) return r;
    r = p->s.state == 1 && !p->s.staged && !p->pumping && !p->sending && !p->s.faulted;
    if (r) p->s.staged = 1;
    leave(p); return r;
}
int xcx_local_admit_peer(XcxLocalProvider *p, uint64_t owner) {
    int r = enter(p, owner); if (r != 1) return r;
    r = p->s.state == 2 && p->s.staged && p->ready && p->s.operation == 1 &&
        !p->s.peer_admitted && !p->peer && !p->pumping && !p->sending && !p->s.faulted;
    if (r) p->s.peer_admitted = 1;
    leave(p); return r;
}
int xcx_local_receive(XcxLocalProvider *p, uint64_t owner, uint64_t peer,
                      uint64_t sequence, uint64_t stamp, uint64_t now,
                      const void *bytes, size_t size) {
    int r = enter(p, owner); if (r != 1) return r;
    r = p->s.state == 2 && !p->s.faulted && peer == p->s.remote_peer &&
        sequence && sequence > p->s.received_sequence && stamp <= now &&
        now - stamp <= XCX_LOCAL_MAX_AGE_MS && bytes && size && size <= XCX_LOCAL_PACKET_CAPACITY;
    if (!r) ++p->s.rejected;
    else if (p->s.queued == XCX_LOCAL_QUEUE_CAPACITY) {
        ++p->s.rejected; close_locked(p); r = 0;
    } else {
        Packet *q = &p->queue[p->s.queued++];
        q->stamp = stamp; q->size = size; memcpy(q->bytes, bytes, size);
        p->s.received_sequence = sequence;
    }
    leave(p); return r;
}
int xcx_local_send(XcxLocalProvider *p, uint64_t owner, uint64_t peer,
                   const void *bytes, size_t size, XcxLocalSend send, void *context) {
    int r = enter(p, owner); if (r != 1) return r;
    if (p->s.state != 2 || p->s.faulted || (p->s.staged && !p->s.peer_admitted) ||
        p->sending || peer != p->s.remote_peer ||
        !bytes || !size || size > XCX_LOCAL_PACKET_CAPACITY || !send) {
        ++p->s.rejected; leave(p); return 0;
    }
    unsigned char copy[XCX_LOCAL_PACKET_CAPACITY];
    memcpy(copy, bytes, size); p->sending = 1; leave(p);
    r = send(context, peer, copy, size);
    /* No other thread may impersonate owner. Reentry has returned here; every
       callback API releases the lock before returning or invoking user code. */
    if (enter(p, owner) != 1) return XCX_LOCAL_UNCERTAIN;
    p->sending = 0;
    if (r == 1) ++p->s.sent; else ++p->s.rejected;
    leave(p); return r == 1;
}
int xcx_local_close(XcxLocalProvider *p, uint64_t owner) {
    int r = enter(p, owner); if (r != 1) return r;
    close_locked(p); leave(p); return 1;
}
int xcx_local_snapshot(XcxLocalProvider *p, uint64_t owner, XcxLocalSnapshot *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    int r = enter(p, owner); if (r != 1) return r;
    *out = p->s; leave(p); return 1;
}
int xcx_local_pump(XcxLocalProvider *p, uint64_t owner, uint64_t now,
                   XcxLocalEmit emit, void *context) {
    int r = enter(p, owner); if (r != 1) return r;
    if (!emit || p->pumping || p->sending) { leave(p); return XCX_LOCAL_BUSY; }
    if (p->s.faulted) { leave(p); return XCX_LOCAL_UNCERTAIN; }
    p->pumping = 1;
    unsigned count = 0;
    while (count < 4) {
        unsigned event = 0;
        Packet packet = {0};
        if (p->s.state == 3) event = p->peer && !p->removed ? XCX_LOCAL_PEER_REMOVED : XCX_LOCAL_CLOSED;
        else if (p->s.state == 2) {
            if (!p->ready) { p->ready = 1; event = XCX_LOCAL_READY; }
            else if (!p->peer) {
                if (p->s.staged && !p->s.peer_admitted) break;
                p->s.peer_admitted = 1; p->peer = 1; event = XCX_LOCAL_PEER;
            }
            else if (p->s.queued) {
                packet = p->queue[0];
                --p->s.queued;
                memmove(p->queue, p->queue + 1, p->s.queued * sizeof *p->queue);
                if (packet.stamp > now || now - packet.stamp > XCX_LOCAL_MAX_AGE_MS) {
                    ++p->s.rejected; continue;
                }
                event = XCX_LOCAL_DATA;
            }
        }
        if (!event) break;
        uint64_t listener = p->s.listener, peer = p->s.remote_peer;
        /* A cancellation before listener installation needs no guest callback. */
        p->s.in_callback = 1;
        leave(p);
        r = listener ? emit(context, listener, event, peer,
                            event == XCX_LOCAL_DATA ? packet.bytes : NULL, packet.size) : 1;
        if (enter(p, owner) != 1) return XCX_LOCAL_UNCERTAIN;
        p->s.in_callback = 0; ++count;
        if (r != 1) { uncertain(p); break; }
        if (event == XCX_LOCAL_CLOSED) {
            p->s.listener = 0; p->s.state = 4; p->s.done = 1; break;
        }
        if (event == XCX_LOCAL_PEER_REMOVED) p->removed = 1;
        if (event == XCX_LOCAL_PEER) p->s.peer_published = 1;
        if (event == XCX_LOCAL_DATA) ++p->s.delivered;
        if (p->s.state == 3) break; /* Reentrant close: unwind before teardown. */
        if ((event == XCX_LOCAL_PEER || (event == XCX_LOCAL_READY && p->s.staged)) &&
            !p->s.operation) p->s.operation = 1;
    }
    p->pumping = 0;
    r = p->s.faulted ? XCX_LOCAL_UNCERTAIN : (int)count;
    leave(p); return r;
}
int xcx_local_destroy(XcxLocalProvider *p, uint64_t owner) {
    int r = enter(p, owner); if (r != 1) return r;
    if (!p->s.done || p->s.state != 4 || p->s.listener || p->pumping ||
        p->sending || p->s.in_callback || p->s.faulted) { leave(p); return 0; }
    leave(p); free(p); return 1;
}
