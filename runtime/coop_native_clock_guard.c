#include "coop_native_clock_guard.h"
#include <string.h>

static uint64_t le(const unsigned char *p, unsigned count) {
    uint64_t value = 0;
    for (unsigned i = 0; i < count; ++i) value |= (uint64_t)p[i] << (8*i);
    return value;
}

/* How long a clock ticket lives. 250 ms on one computer. V434: a response
   ticket is made when the guest's request leaves and used when the host's
   response arrives, so between two computers its age is the round trip plus
   a frame on each side; the online session sets the transport's own lease
   (coop_native_session.c). The exact sequence and request time in the packet
   are what tie a response to its request, not this age. */
static uint64_t window_ms = 250;
void xcx_coop_native_clock_guard_window(uint64_t ms) { if (ms >= 250) window_ms = ms; }
uint64_t xcx_coop_native_clock_guard_window_ms(void) { return window_ms; }

int xcx_coop_native_clock_guard(int enabled, const void *packet, size_t size,
                                XcxNativeClockTicket *t,
                                const XcxNativeClockDelivery *d) {
    if (!enabled) return 0;
    if (!packet || !t || !d || t->used || !t->peer_id || !t->peer_record ||
        !t->peer_control || d->peer_id != t->peer_id ||
        d->peer_record != t->peer_record || d->peer_control != t->peer_control)
        return 0;
    if (d->now_ms < t->created_ms || d->now_ms-t->created_ms > window_ms ||
        d->now_ms < d->source_ms || d->now_ms-d->source_ms > window_ms)
        return 0;
    if ((t->event != 0x44c && t->event != 0x44d) ||
        size != (t->event == 0x44c ? 56u : 64u)) return 0;
    const unsigned char *p = packet;
    static const unsigned char request[32] = "SessionClockRequestPacket";
    static const unsigned char response[32] = "SessionClockResponsePacket";
    if (le(p, 2) != t->event || le(p+2, 2) != size || le(p+4, 4) != 1 ||
        memcmp(p+8, t->event == 0x44c ? request : response, 32) ||
        le(p+40, 8) != t->sequence || le(p+48, 8) != t->request_ms)
        return 0;
    t->used = 1;
    return 1;
}
