/* Bounded original type-3 property framing. No native memory or callbacks. */
#ifndef XCX_COOP_NATIVE_PLAYER_PACKET_H
#define XCX_COOP_NATIVE_PLAYER_PACKET_H
#include "coop_native_session_packet.h"

/* V223: the counts in a carrier's section header are bounded by what fits in
   one carrier, as in the original (its writers stop at 255 entries or the end
   of the packet; builder around 0xbaec40, reader 0xbaf440):
   - XCX_NATIVE_PLAYER_ACKS: property acknowledgements, 11 bytes at least
     (was 32);
   - XCX_NATIVE_CARRIER_RECORDS: property records of every kind in one carrier,
     16 bytes at least (was XCX_NATIVE_PLAYER_RECORDS, 16: the V222 host
     refused 33 of 33 logged carriers for holding 17 to 19 enemy records, the
     V220 host 8 of 8 for 17 to 21).
   XCX_NATIVE_PLAYER_RECORDS stays the bound of the player view (type 3
   records, fragments and controls of one carrier). */
enum { XCX_NATIVE_PLAYER_PACKET_MAX=1400, XCX_NATIVE_PLAYER_RECORDS=16,
       XCX_NATIVE_PLAYER_ACKS=(XCX_NATIVE_PLAYER_PACKET_MAX-16)/11,
       XCX_NATIVE_CARRIER_RECORDS=(XCX_NATIVE_PLAYER_PACKET_MAX-16)/16, XCX_NATIVE_PLAYER_KEYS=10,
       XCX_NATIVE_PLAYER_VALUES=998, XCX_NATIVE_PLAYER_PAYLOAD_MAX=1316,
       /* Relaxed admission only (V107). The original publisher splits a
          publication larger than its 1328-byte chunk into fragments (V106
          manual: a 1402-byte full update with four status rows, sent as
          74 + 1328 bytes). Status rows are keys 10+256*i. */
       XCX_NATIVE_PLAYER_CHUNK_MAX=1328, XCX_NATIVE_PLAYER_ROWS_MAX=8,
       XCX_NATIVE_PLAYER_TOTAL_MAX=1058+86*8, XCX_NATIVE_PLAYER_FRAGMENTS_MAX=4 };
typedef struct XcxNativePlayerPropertyRecord {
    uint64_t native_id;
    uint16_t sequence,key_mask,purge_sequence;
    uint8_t kind; /* Native 3 full, 2 delta; only the three status indices may delete. */
    const unsigned char *values[XCX_NATIVE_PLAYER_KEYS];
    /* Key10/index0: borrowed80-byte status18,33,36,81 or82 row, or NULL for
       the native zero-length deletion marker. Omission retains native state. */
    const unsigned char *effect_row;
    /* Original nested index1 key266, represented by key_mask bit11. */
    const unsigned char *effect_row_second;
    /* Original nested index2 key522, represented by key_mask bit12. */
    const unsigned char *effect_row_third;
    /* Relaxed only (V107): status rows 3..7 (keys 778..1802), bit i-3 of
       extra_mask; NULL with the bit set is the zero-length deletion. */
    uint8_t extra_mask;
    const unsigned char *effect_rows_extra[XCX_NATIVE_PLAYER_ROWS_MAX-3];
} XcxNativePlayerPropertyRecord;
/* Relaxed only (V107): one fragment of an original multi-fragment type-3
   publication. Header fields as on the wire: count/index bytes, then payload
   length, offset and total length. The payload is borrowed and NOT parsed:
   its properties are only known once every fragment has arrived. */
typedef struct XcxNativePlayerPropertyFragment {
    uint64_t native_id;
    uint16_t sequence,purge_sequence,length,offset,total;
    uint8_t kind,count,index;
    const unsigned char *payload;
} XcxNativePlayerPropertyFragment;
/* Every status row of one record in index order, NULL where absent or
   deleted. Returns 3 plus the highest present relaxed row. */
static inline unsigned xcx_native_player_record_rows(const XcxNativePlayerPropertyRecord *r,
    const unsigned char *rows[XCX_NATIVE_PLAYER_ROWS_MAX]) {
    unsigned n=3;
    rows[0]=r->effect_row;rows[1]=r->effect_row_second;rows[2]=r->effect_row_third;
    for(unsigned i=0;i<XCX_NATIVE_PLAYER_ROWS_MAX-3;i++) {
        rows[3+i]=(r->extra_mask&(1u<<i))?r->effect_rows_extra[i]:NULL;
        if(r->extra_mask&(1u<<i))n=4+i;
    }
    return n;
}
/* Native bbbdf8/bbbff0 removes same-ID older reassembly before publication.
   Native bb83c0 can retain a lagging cutoff while older publications await ACK.
   Keep cutoffs strictly older in the native uint16 half-range order;
   equal/future/ambiguous cutoffs cannot erase this publication. */
static inline int xcx_native_player_publication_cutoff(uint16_t sequence,uint16_t purge) {
    uint16_t distance=(uint16_t)(sequence-purge);
    return distance && distance<0x8000u;
}
typedef struct XcxNativePlayerPropertyAck {
    uint64_t native_id;
    uint16_t sequence;
} XcxNativePlayerPropertyAck;
typedef struct XcxNativePlayerPropertyControl {
    uint64_t native_id;
    uint16_t purge_sequence,sequence; /* Native kind0 requires both equal. */
} XcxNativePlayerPropertyControl;
typedef struct XcxNativePlayerPacket {
    uint8_t ack_count,record_count,control_count;
    XcxNativePlayerPropertyAck acks[XCX_NATIVE_PLAYER_ACKS];
    XcxNativePlayerPropertyRecord records[XCX_NATIVE_PLAYER_RECORDS];
    XcxNativePlayerPropertyControl controls[XCX_NATIVE_PLAYER_RECORDS];
    /* Relaxed only (V107); counted with records against the section limit. */
    uint8_t fragment_count;
    XcxNativePlayerPropertyFragment fragments[XCX_NATIVE_PLAYER_RECORDS];
    /* Validation copy, also used by the narrowly guarded incoming HP0 hold
       projection before backend queueing. Otherwise the caller sends the
       ORIGINAL unchanged packet after both guards pass. This copy excludes property sections
       and preserves original roster subrecords and outer label exactly. Even
       an empty roster section needs its cumulative-ACK state checked. */
    size_t roster_size;
    unsigned char roster_bytes[XCX_NATIVE_PLAYER_PACKET_MAX];
    XcxNativeSessionRosterPacket roster;
    /* Exact borrowed native record spans for retained-publication proof. */
    const unsigned char *record_bytes[XCX_NATIVE_PLAYER_RECORDS];
    size_t record_sizes[XCX_NATIVE_PLAYER_RECORDS];
} XcxNativePlayerPacket;
/* One original515 envelope, flags0/1, at most4 complete single-fragment type3
   records and8 complete propertyACKs. Known fixed key lengths, no arbitrary deletions,
   unknown keys or nonfinite xyz/angle values. Optional key10/index0 holds a
   bounded status18/slot10, self-sourced33/slot23 or36/slot26, or status81/82
   slot38 row. Key266/index1 and key522/index2 hold33/36/81/82.
   The payload bound covers the captured1316-byte three-status full update;
   the original1400-byte packet bound and single-fragment rule stay fixed.
   Each is80 bytes or an explicit zero-length deletion; other indices stay
   refused. Native compaction can temporarily retain duplicate slot38 rows. Framing alone
   does not enable status admission or establish its source ownership;
   appearance name requires a NUL within its first64 bytes before native copy.
   Also parses the exact16-byte native kind0 ACK-completion cleanup marker
   (type0, flags0, equal purge/sequence) separately from publications. Markers
   may share ACK/roster sections, but mixed marker/publication packets are held.
   Supports bounded roster+property mixtures. Output cleared on failure;
   property value pointers borrow bytes. Parsing alone NEVER authorizes native
   entry, creation, ownership, sequence progression, ACK mutation or slots. */
int xcx_native_player_packet_decode(const void *,size_t,XcxNativePlayerPacket *);
/* Relaxed admission (V107): accept the original multi-fragment publications
   (framing, identity and sequence only; see XcxNativePlayerPropertyFragment),
   status rows 3..7 and fragment acknowledgement bitmaps. Off by default. */
void xcx_native_player_packet_relaxed_fragments(int enabled);
/* V222: one property acknowledgement entry as the original writes and reads
   it (writer 0xbbd060, reader 0xbbb000): id (8 bytes), sequence (2), the
   acknowledged publication's fragment count n (1), then (n+7)/8 bytes of
   received-fragment bitmap when n is not 0. Returns the entry's length (11
   for an unfragmented publication), or 0 when it is truncated or, without
   relaxed fragments, names a fragmented publication. Until V221 every entry
   was framed as 11 bytes and the count byte was read as a bitmap. */
size_t xcx_native_player_packet_ack_length(const unsigned char *entry,size_t available);
/* The acknowledgement section of `count` entries: 1 and its length in bytes,
   or 0 when an entry does not frame. */
int xcx_native_player_packet_acks_span(const unsigned char *first,size_t available,unsigned count,size_t *span);
/* Relaxed only: parse one complete reassembled property stream (all
   fragments of one publication) with the same key/length/row rules as a
   single-fragment record. Output cleared on failure; pointers borrow. */
int xcx_native_player_packet_parse_stream(const void *payload,size_t size,uint64_t native_id,uint8_t kind,
    XcxNativePlayerPropertyRecord *out);
/* Structural roster-only view of one 0x515 carrier: the same native framing
   with property acknowledgements and records removed, exactly the layout the
   original sender emits when no property is pending. Property bytes are not
   parsed. Requires at least one roster acknowledgement or fragment and a
   valid roster decode. No native state is read. */
int xcx_native_player_packet_roster_view(const void *,size_t,unsigned char *out,size_t capacity,
    size_t *out_size,unsigned *fragments);
/* Structural property-only view of one 0x515 carrier: the same native framing
   with the roster's selective acknowledgements and reliable fragments removed
   (the cumulative acknowledgement in the section header is kept), exactly the
   layout the original sender emits when no reliable message is pending.
   Requires at least one property acknowledgement or record. Records are
   copied byte for byte and not parsed here. No native state is read. */
/* V231: the carrier without its property records: both acknowledgement
   sections and the reliable messages are copied unchanged, the record count
   becomes 0. Returns 1 with the view when the carrier has at least one
   property acknowledgement and at least one record; 0 otherwise. Pure. */
int xcx_native_player_packet_ack_view(const void *,size_t,unsigned char *out,size_t capacity,
    size_t *out_size,unsigned *acks);
int xcx_native_player_packet_property_view(const void *,size_t,unsigned char *out,size_t capacity,
    size_t *out_size);
/* Relaxed admission (set once before the transport seals its framing): the
   key9 nested-state marker may take any nonzero value and change. V96: after a
   world reload the original publisher sends marker 2; pinning it to 0/1 refused
   every later player publication. The marker is not an element count (the
   original reader derives the count from higher keys). */
void xcx_native_player_packet_relaxed_marker(int enabled);
/* Diagnostic only: the key and check of the last value admission refusal, the
   first differing byte offset within that key and its baseline/new bytes. */
const char *xcx_native_player_packet_admit_reason(unsigned *key,unsigned *offset,unsigned *base,unsigned *value);
/* Structural view of one 0x515 carrier without its 16-byte kind1 type4
   removal records for removed_id (the original publisher's record for an
   unregistered enemy object, V96). Everything else is copied byte for byte;
   section count and size are repaired. Requires at least one such record and
   at least one remaining record or acknowledgement. No native state is read. */
int xcx_native_player_packet_strip_removal(const void *,size_t,const uint64_t *removed_ids,unsigned removed_count,
    unsigned char *out,size_t capacity,size_t *out_size,unsigned *stripped);

typedef struct XcxNativePlayerBaseline {
    uint64_t native_id,peer_id;
    uint16_t last_sequence;
    uint8_t valid,wire_slot;
    unsigned char values[XCX_NATIVE_PLAYER_VALUES];
    uint8_t effect_seen; /* One-way successful-publication history; never native state. */
    uint8_t effect82_seen,effect_second_seen,effect18_seen,effect81_seen;
    uint8_t effect33_seen,effect36_seen,effect_third_seen;
} XcxNativePlayerBaseline;
typedef struct XcxNativePlayerPacketTicket {
    uint64_t peer_id,native_id; /* Authenticated sender1/2; ID0 only for first full. */
    const XcxNativePlayerBaseline *baseline;
    size_t pending_ack_count;
    const XcxNativePlayerPropertyAck *pending_acks;
    /* Zero keeps key8 pinned. Positive native bank2 maximum permits its signed
       scalar in 0..maximum and a strictly newer first presence0->1. Padding
       stays pinned; older absent snapshots cannot undo that activation. */
    int32_t battle_scalar_max;
    /* Zero keeps key7 pinned. A positive owned bank2 HP maximum permits
       present bodyHP in 1..maximum, extended to zero only by body_hp_policy.
       Selector, padding and parts stay pinned. */
    int32_t body_hp_max;
    /* Nonzero is the currently owned native enemy
       source ID, after original definition18 and the destination status bank
       have been checked. Status82 uses absent source0 in its own wire row.
       Required for status18 and its history; source-free82 instead requires
       allow_status82 and the owned player definition/bank proof. */
    uint64_t effect_source_id;
    /* Explicit owned definition82/bank proof. Zero keeps the extra route closed. */
    unsigned allow_status82;
    /* ZERO permits zero after owned native defeat admission. NO_REVIVE
       additionally rejects newer positive HP after remote
       defeat. Old property sequences keep the native no-reapply contract.
       This grants no revival or initial dead-player creation permission. */
    unsigned body_hp_policy;
    /* Separate explicit owned definition81/bank proof. Default0 keeps the
       captured source-free slot38/effect78 route closed, including history. */
    unsigned allow_status81;
    /* Independent owned definition/bank proofs for self-sourced33/36.
       Each source must equal its enclosing record ID. Both default closed. */
    unsigned allow_status33,allow_status36;
} XcxNativePlayerPacketTicket;
enum { XCX_NATIVE_PLAYER_HP_ZERO=1, XCX_NATIVE_PLAYER_HP_NO_REVIVE=2 };
/* V186: capacity of every ring of retired or dead enemy ids (host and guest:
   dead natural enemies, refused adoptions, retired identities, the pending
   scans' sets). V185 manual: about twenty shared natural enemies left within
   seconds as the players ran off; a ring of 16 dropped ids whose original
   removal had not been sent yet, the joint framing then refused that removal
   for good, and the host held its carrier on every native retransmission
   (guest: host frozen, new enemies missing). 64 is more than every shared
   slot leaving at once. */
enum { XCX_NATIVE_RETIRED_IDS=64 };
/* Pure value admission, separate from decode. Pins nativeID high16 to peer1/2
   and wire slot0. First full records the baseline. Only keys2/3/4 may
   differ subsequently. An explicit positive battle_scalar_max additionally
   admits key8 scalar changes within that bound, preserving padding bytes1..3.
   A strictly newer key8 may activate presence0->1; next.values keeps that
   one-way marker while its scalar stays the initial value. Strictly older
   absent snapshots must retain that initial absent scalar and do not regress
   the marker. Equal/new absent snapshots after activation are rejected.
   A positive body_hp_max also admits key7 bodyHP changes in 1..maximum when
   initial and incoming presence are1. Bytes0..3 and8..79 remain pinned; the
   baseline HP stays initial, allowing genuine queued snapshots and healing.
   All other supplied keys must equal initial bytes. The caller owns proof of
   the current actor/battle maximum and original retained publication bytes.
   Every propertyACK must match an exact caller-supplied outstanding ID+seq.
   Status18 additionally requires a positive effect_source_id, an existing
   marker1 baseline and a strictly newer first row. effect_seen is one-way
   history, so every later publication requires the same runtime status checks,
   including full omission and pose-only deltas. Status82 additionally requires
   allow_status82; effect82_seen preserves that requirement after deletion.
   Status81 uses the same slot38 with effect78 and a separate allow_status81
   capability/effect81_seen history. It never inherits82 permission. Both
   histories persist across replacement/deletion, requiring each owned native
   definition on later admissions. Self-sourced33/36 likewise require their
   own allow_status33/36 capabilities and preserve independent effect33/36_seen
   histories after omission or deletion. They never inherit enemy-source or
   source-free status permission. Framing alone supplies no native authority.
   Index1 requires index0 history or a supplied first row. Its separate
   effect_second_seen history gates deletion. Index2 additionally requires
   index1 history or a supplied second row, and its effect_third_seen history
   gates deletion independently. effect18_seen retains the enemy
   source requirement even after a later82 row or deletion. Only explicit
   zero-length markers delete native rows; omitted indices retain state. All flags
   are one-way successful-publication history, not native row state. Rows
   are never copied into initial values. ACKs/controls retain their rules.
   Old/equal property sequences are allowed only with valid pinned values and
   do not advance next.last_sequence; the native half-range comparison handles
   them. Exact half-cycle is rejected. Caller owns time/order/capacity/lifecycle,
   A control requires an already valid pinned baseline and the exact latest
   publication sequence; it never changes values/sequence or creates ACK
   publication history. Caller MUST additionally prove exact successful
   publication history and coherently bounded native purge queues before
   dispatching controls, using the appropriate TX/RX pending direction.
   authoritative native pending-ACK tickets, peer/table pins, free local slot,
   post-reader normalization and roster stateful admission. Commit next only
   after native dispatch succeeds. Output unchanged on failure; no state writes. */
int xcx_native_player_packet_first_full(const XcxNativePlayerPacket *,
    const XcxNativePlayerPacketTicket *,XcxNativePlayerBaseline *);
/* V254 (passthrough; docs/native-adapter-audit-20261123.md section 3.1). What
   the original sent or delivered for the one player object of `peer_id`,
   recorded without judging any value: that a whole record exists (valid, id,
   newest sequence), the nested-state marker of key 9 and which status rows
   were ever carried. The adapter's own consumers need exactly this (the
   remote actor is created once a whole record has been read; the status
   removal step asks which rows were sent). Never refuses; returns valid. */
int xcx_native_player_packet_track(const XcxNativePlayerPacket *,unsigned peer_id,XcxNativePlayerBaseline *io);
int xcx_native_player_packet_admit(const XcxNativePlayerPacket *,
    const XcxNativePlayerPacketTicket *,XcxNativePlayerBaseline *next);

/* V209 (native-authority registry section 11): opaque native objects. The
   original multiplayer owns records of object types our adapter does not
   model (first: type 5, the Skell network object, vtable 0x1c553c8, type
   global 0x1d869ca). With opaque objects enabled (passthrough), the carrier
   decoder checks only their record framing and identity namespace, keeps
   them out of the player/enemy views, and the pending checks pass over their
   queue nodes and ACKs: the original receiver applies them. Ids are those of
   our own registered opaque objects and those first seen in a framed record.
   Storage lives in coop_native_player_packet.c (every gate links it). */
enum { XCX_NATIVE_OPAQUE_TYPE_SKELL=5, XCX_NATIVE_OPAQUE_IDS=16 };
void xcx_native_opaque_enable(int enabled);
int xcx_native_opaque_enabled(void);
int xcx_native_opaque_type(unsigned type);
void xcx_native_opaque_add(uint64_t id);
int xcx_native_opaque_id(uint64_t id);
unsigned xcx_native_opaque_ids(uint64_t *out,unsigned capacity);
#endif
