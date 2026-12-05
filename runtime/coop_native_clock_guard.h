/* Exact native clock-packet gate for the opt-in local provider experiment.
   No native calls, peer discovery, retained-reference ownership or guest access.
   The caller pins the provider-owned peer record and an outstanding clock tuple
   at its serialized callback boundary. This is not network authentication. */
#ifndef XCX_COOP_NATIVE_CLOCK_GUARD_H
#define XCX_COOP_NATIVE_CLOCK_GUARD_H
#include <stddef.h>
#include <stdint.h>

typedef struct XcxNativeClockTicket {
    uint32_t event, used;
    uint64_t peer_id, peer_record, peer_control;
    uint64_t sequence, request_ms, created_ms;
} XcxNativeClockTicket;

typedef struct XcxNativeClockDelivery {
    uint64_t peer_id, peer_record, peer_control, source_ms, now_ms;
} XcxNativeClockDelivery;

/* Disabled returns without dereferencing any other argument. Success consumes
   the ticket before the caller dispatches the original unchanged packet. A
   failed/uncertain native call must never restore or retry the ticket. Caller
   must hold the pinned native owners, validate current provider lifecycle and
   perform this check on the same serialized thread as dispatch. Response
   tickets must come from the actual outstanding native request, not from an
   untrusted response. Request tickets require caller-owned sequence admission.
   Both ticket and original transport timestamp expire after 250 ms. */
/* V434: the ticket lifetime (default 250 ms, never less). */
void xcx_coop_native_clock_guard_window(uint64_t ms);
uint64_t xcx_coop_native_clock_guard_window_ms(void);
int xcx_coop_native_clock_guard(int enabled, const void *packet, size_t size,
                                XcxNativeClockTicket *ticket,
                                const XcxNativeClockDelivery *delivery);
#endif
