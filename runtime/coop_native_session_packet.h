/* Bounded original startup metadata framing. No guest reads, calls or writes. */
#ifndef XCX_COOP_NATIVE_SESSION_PACKET_H
#define XCX_COOP_NATIVE_SESSION_PACKET_H
#include <stddef.h>
#include <stdint.h>

enum { XCX_NATIVE_METADATA_MAX=1864, XCX_NATIVE_PROFILE_SIZE=928 };
typedef struct XcxNativeSessionRawPacket {
    uint16_t event;
    const unsigned char *header, *body;
    size_t header_size, body_size;
} XcxNativeSessionRawPacket;

/* Exactly one unchanged c078f0 envelope, <=1400 bytes. Only 4b1..4b4,
   flags0/1 and a fully contained optional32-byte label. Header widths are
   those consumed by the original callback wrappers:4/8/8/12 respectively.
   Output is cleared on failure. This alone is NOT dispatch admission. */
int xcx_native_session_packet_decode(const void *,size_t,XcxNativeSessionRawPacket *);

/* Read-only prefix validation for original 3bd250 channel0 startup metadata.
   peer is the authenticated sender ID1/2. total is the declared complete
   envelope length, available is a copied contiguous prefix. At least8 bytes
   are required; available<=total<=1864. Partial success admits only bounded
   assembly, never a native callback. Call again with available==total before
   native completion. Subtype0 gameplay and all other channels are held.
   1/2/3 are host-originated,5 guest-originated;4 removes a known1/2 peer.
   Complete profile/roster records have bounded NUL strings, fixed peer IDs,
   unique roster IDs and native slots0..3. No character/profile fields are
   synthesized or changed. Native controller readiness/roster capacity,
   current child lifetime, fragment order/capacity and ACK windows remain the
   assembly caller's responsibility, rechecked immediately before dispatch. */
int xcx_native_session_metadata(uint64_t peer,const void *prefix,size_t available,size_t total);

/* Native beaac0 advances its16-bit send base only for a forward half-range.
   Bound that work to256 entries; old/equal ACKs do not advance and are safe.
   base must be freshly read from the same retained raw child at+22. */
int xcx_native_session_ack(uint16_t base,uint16_t incoming);

/* Manager event515 startup-only section framing. This is not dispatch
   admission: every reliable record must also match retained native deque
   state, and its assembled channel0 envelope must pass metadata(). */
/* V222: was 8. The original writers stop at 255 entries or the end of the
   packet (selective acknowledgements 0xbc40c0, reliable messages 0xbc3960,
   one entry per queued message), and the original reader (0xbaf440) takes
   the count bytes as they are. The V221 host built carriers naming 9, 12 and
   16 reliable messages once more than 8 were unacknowledged; framing refused
   each of them whole. The bound is now the queue snapshot's: a carrier names
   each queued message at most once, and a snapshot holds
   XCX_NATIVE_ROSTER_TX_MESSAGES (32, coop_native_session_roster.h). */
enum { XCX_NATIVE_ROSTER_RECORDS=32 };
typedef struct XcxNativeSessionRosterFragment {
    uint16_t sequence,total,mask,fragment_size,fragment_count;
    const unsigned char *payload;
    size_t payload_size;
} XcxNativeSessionRosterFragment;
typedef struct XcxNativeSessionRosterPacket {
    uint16_t acknowledged;
    uint8_t ack_count,fragment_count;
    uint16_t ack_sequence[XCX_NATIVE_ROSTER_RECORDS];
    uint16_t ack_mask[XCX_NATIVE_ROSTER_RECORDS];
    XcxNativeSessionRosterFragment fragments[XCX_NATIVE_ROSTER_RECORDS];
} XcxNativeSessionRosterPacket;
/* Rejects property/object sections and unreliable messages, unknown flags,
   trailing bytes, invalid masks, zero/oversized messages and truncation.
   Native chunks are power-of-two ceil(total, minimum512)/16, at most16.
   Output is cleared on failure. No native state is read. */
int xcx_native_session_roster_decode(const void *,size_t,XcxNativeSessionRosterPacket *);
#endif
