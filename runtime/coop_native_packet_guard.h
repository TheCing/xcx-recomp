/* Bounds gate for the first one-enemy original-protocol experiment. It admits
   only one complete event515/full snapshot with the known eleven-property
   manifest. Identity, exact sequence and a living authoritative HP value are
   pinned by the caller's one-shot encounter ticket. This is not authentication,
   actor admission, arbitrary native protocol support, or safe game dispatch. */
#ifndef XCX_COOP_NATIVE_PACKET_GUARD_H
#define XCX_COOP_NATIVE_PACKET_GUARD_H
#include <stddef.h>
#include <stdint.h>

typedef struct XcxNativePacketTicket {
    uint64_t object_id, counter;
    uint16_t object_type, sequence;
    int32_t hp;
} XcxNativePacketTicket;

/* No guest access or state change. Failure leaves the caller's encounter and
   native state untouched. A successful result is only a wire/HP-shape check;
   caller must revalidate lifecycle/current HP, bind all non-HP properties to
   its admitted snapshot, and consume authority before any native application.
   Fragment reassembly here validates bounds only; pass the original unmodified
   packet to the native parser after all other gates succeed. */
int xcx_coop_native_packet_guard(const void *packet, size_t size,
                                 const XcxNativePacketTicket *ticket);
#endif
