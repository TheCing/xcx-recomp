/* Original separate encounter diagnostic protocol; no native game operations. */
#ifndef XCX_COOP_ENCOUNTER_WIRE_H
#define XCX_COOP_ENCOUNTER_WIRE_H

#include <stddef.h>
#include <stdint.h>
#include "coop_enemy_authority.h"

enum {
    XCX_COOP_ENCOUNTER_HOST = 1, XCX_COOP_ENCOUNTER_GUEST = 2,
    XCX_COOP_ENCOUNTER_HOST_PORT = 27874, XCX_COOP_ENCOUNTER_GUEST_PORT = 27875,
    XCX_COOP_DEATH_HOST_PORT = 27876, XCX_COOP_DEATH_GUEST_PORT = 27877,
    XCX_COOP_ENCOUNTER_WIRE_SIZE = 128, XCX_COOP_ENCOUNTER_DRAIN_LIMIT = 64
};
enum { XCX_COOP_DEATH_MESSAGE = 5 };
enum XcxCoopEncounterMessageType {
    XCX_COOP_ENCOUNTER_OFFER = 1,
    XCX_COOP_ENCOUNTER_ADMIT_ACK,
    XCX_COOP_ENCOUNTER_OBSERVATION,
    XCX_COOP_ENCOUNTER_REVOKE
};
typedef struct XcxCoopEncounterMessage {
    uint32_t type, sender_role;
    uint64_t session_token, guest_incarnation;
    uint64_t host_binding, guest_binding;
    /* Original creation time of THIS message, including an ACK or revocation.
       Repeating a message must not refresh this or snapshot.source_ms. */
    uint64_t message_ms;
    /* Always the host source tuple. ACK echoes its exact offered/observed snapshot.
       REVOKE uses ready=0 and the last known host tuple; it does not manufacture
       a new host observation sequence when sent by the guest. */
    XcxCoopEnemyAuthoritySnapshot snapshot;
} XcxCoopEncounterMessage;

enum XcxCoopEncounterWireResult {
    XCX_COOP_ENCOUNTER_WIRE_IO_ERROR = -4,
    XCX_COOP_ENCOUNTER_WIRE_OVERFLOW = -3,
    XCX_COOP_ENCOUNTER_WIRE_REJECTED = -2,
    XCX_COOP_ENCOUNTER_WIRE_INVALID = -1,
    XCX_COOP_ENCOUNTER_WIRE_EMPTY = 0,
    XCX_COOP_ENCOUNTER_WIRE_PACKET = 1
};
enum XcxCoopEncounterWireReject {
    XCX_COOP_ENCOUNTER_WIRE_REJECT_NONE = 0,
    XCX_COOP_ENCOUNTER_WIRE_REJECT_SIZE,
    XCX_COOP_ENCOUNTER_WIRE_REJECT_ENCODING,
    XCX_COOP_ENCOUNTER_WIRE_REJECT_ENDPOINT,
    XCX_COOP_ENCOUNTER_WIRE_REJECT_CONFIG
};
typedef struct XcxCoopEncounterWireStats {
    uint64_t sent, received, rejected, overflows, io_errors, would_block;
    uint32_t last_reject;
    int last_socket_error;
} XcxCoopEncounterWireStats;
typedef struct XcxCoopEncounterWire XcxCoopEncounterWire;

/* Portable pure codec: exact128-byte canonical little-endian v1, never a C
   structure dump. encode/decode return PACKET or INVALID/REJECTED. decode
   clears non-NULL out on failure; encode clears an exact-size output buffer
   on failure. No clock, authority, freshness, ordering or admission decisions.

   All messages require nonzero token/context/host incarnation/epoch/sequence,
   host binding, source_ms and message_ms>=source_ms. Spec is bank1/2,
   ordinal<4096, member_count1, nonzero dataID/level and positive maxHP.
   OFFER: host sender, guest incarnation/binding zero, ready1 and positive HP.
   ADMIT_ACK: guest sender, guest incarnation/binding nonzero, ready1, positiveHP.
   OBSERVATION: host sender, guest incarnation/binding nonzero, ready1, positiveHP.
   REVOKE: either sender, ready0 and 0<=HP<=maxHP; guest sender requires nonzero
   guest incarnation/binding; host permits both zero or both nonzero.
   Opaque bindings are controller-assigned lifecycle tokens, never actor pointers.
   No automatic packet/observation sequence or timestamp is generated here. */
int xcx_coop_encounter_wire_encode(const XcxCoopEncounterMessage *message,
    unsigned char *bytes, size_t size);
int xcx_coop_encounter_wire_decode(const unsigned char *bytes, size_t size,
    XcxCoopEncounterMessage *out);

/* Separate XCED v1 dialect. Types1..4 retain exactly the original canonical
   rules. Type5 is HOST-only DEATH: ready0, HP0 and nonzero guest incarnation/
   binding, in addition to every original envelope/spec constraint. The codec
   does not prove native death. XCEH APIs reject XCED/type5, and XCED APIs reject
   XCEH. No old protocol interpretation is changed. */
int xcx_coop_death_wire_encode(const XcxCoopEncounterMessage *message,
    unsigned char *bytes, size_t size);
int xcx_coop_death_wire_decode(const unsigned char *bytes, size_t size,
    XcxCoopEncounterMessage *out);

/* Windows-only, single-owner, nonblocking UDP, exclusive fixed loopback ports.
   Both sides explicitly configure the same per-run host incarnation, nonzero
   session token and experiment context. The guest obtains a fresh OS-random
   nonzero incarnation at open; retrieve it before constructing messages.
   The host does not elect/pin a guest: the encounter controller validates ACKs
   and retains predecessor/lifecycle state. No game calls, threads or implicit
   receives/sends. Returns NULL on failure or unsupported OS; close(NULL) is inert.
   Token/incarnations separate local experiments; they are not authentication.
   This is independent of the existing108-byte enemy channel, not a LAN protocol. */
XcxCoopEncounterWire *xcx_coop_encounter_wire_open(uint32_t role,
    uint64_t session_token, uint64_t test_context, uint64_t host_incarnation);
/* Same transport ownership/API, exclusively XCED on ports27876/27877.
   The common send/recv functions select the dialect fixed at open. */
XcxCoopEncounterWire *xcx_coop_death_wire_open(uint32_t role,
    uint64_t session_token, uint64_t test_context, uint64_t host_incarnation);
void xcx_coop_encounter_wire_close(XcxCoopEncounterWire *wire);
uint64_t xcx_coop_encounter_wire_guest_incarnation(const XcxCoopEncounterWire *wire);
const XcxCoopEncounterWireStats *xcx_coop_encounter_wire_stats(const XcxCoopEncounterWire *wire);

/* One datagram per call. send returns PACKET on success, EMPTY for would-block,
   INVALID for local/canonical/config rejection, OVERFLOW for WSAENOBUFS, or
   IO_ERROR. It never changes the message, its source sequence or original time.
   A failed send is surfaced; caller must revoke instead of silently skipping a
   policy sequence. Retrying/repeating is a controller decision, not transport. */
int xcx_coop_encounter_wire_send(XcxCoopEncounterWire *wire,
    const XcxCoopEncounterMessage *message);
/* recv consumes AT MOST ONE datagram and exposes every accepted packet, including
   repeats and reorder. No latest-snapshot coalescing or hidden drain. It returns
   EMPTY on would-block, PACKET, REJECTED (endpoint/size/canonical/config),
   OVERFLOW (oversized datagram or WSAENOBUFS), or IO_ERROR. Every non-PACKET result
   clears non-NULL out. A NULL output consumes nothing and returns INVALID.
   Wrong opposite role/port, host incarnation, token, context or addressed guest
   incarnation is rejected. OFFER and unbound host REVOKE target guest0; otherwise
   guest receivers require their own incarnation. Host receives any canonical
   guest incarnation for the controller to admit/reject explicitly.

   Caller drains at most DRAIN_LIMIT calls per frame, counts rejected packets
   against that budget, and revokes on errors or budget exhaustion when engaged.
   UDP can silently lose datagrams (including kernel queue overflow); this API
   cannot detect every drop. Sequence gaps/reorder, time expiry/rollback and
   lifecycle/admission decisions belong to the controller and pure authority
   layer, which must see ORIGINAL timestamps. No delivery guarantee is implied. */
int xcx_coop_encounter_wire_recv(XcxCoopEncounterWire *wire,
    XcxCoopEncounterMessage *out);

/* Wire offsets: magic"XCEH"0, u16 version1 at4, u8 type6/role7; u64 token8,
   context16, host incarnation24, guest incarnation32, host epoch40, sequence48,
   source_ms56, host binding64, guest binding72, message_ms80; u32 bank88,
   ordinal92, group96, members100; u16 data104/level106; u32 maxHP108/HP112/
   ready116; zero reserved bytes120..127. Unknown versions/fields fail closed. */
#endif
