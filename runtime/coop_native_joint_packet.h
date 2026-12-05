/* Bounded validation views for one unchanged native player/enemy envelope. */
#ifndef XCX_COOP_NATIVE_JOINT_PACKET_H
#define XCX_COOP_NATIVE_JOINT_PACKET_H
#include "coop_native_enemy_packet.h"

typedef struct XcxNativeJointPacket {
    uint64_t enemy_id;
    uint8_t enemy_record_count;
    /* V223: as many records as one carrier can hold (was 16). */
    XcxNativeEnemyPropertyRecord enemy_records[XCX_NATIVE_CARRIER_RECORDS];
    /* Exact borrowed native record spans for retained-TX snapshot evidence. */
    const unsigned char *enemy_record_bytes[XCX_NATIVE_CARRIER_RECORDS];
    size_t enemy_record_sizes[XCX_NATIVE_CARRIER_RECORDS];
    /* ACKs and completion controls only. No enemy publication is represented
       as a player record. The caller supplies independent enemy admission. */
    XcxNativePlayerPacket enemy;
    XcxNativePlayerPacket player;
    /* Milestone 2: the original publisher's removals of host-owned type4
       objects (kind1, 16 bytes). Framing only; the caller decides which pass. */
    uint8_t enemy_removal_count;
    uint64_t enemy_removals[XCX_NATIVE_CARRIER_RECORDS];
    uint16_t enemy_removal_sequences[XCX_NATIVE_CARRIER_RECORDS];
    /* V209: opaque native objects (coop_native_player_packet.h): framed
       records (their ids, first-seen ids included), ACKs and controls kept
       out of both views and left to the original receiver. */
    uint8_t opaque_record_count,opaque_ack_count,opaque_control_count;
    uint64_t opaque_record_ids[XCX_NATIVE_CARRIER_RECORDS];
    size_t player_size;
    unsigned char player_bytes[XCX_NATIVE_PLAYER_PACKET_MAX];
} XcxNativeJointPacket;

/* Decode one event515, <=1400 bytes, at most4 total publications/controls and
   8 total ACKs. Type3 is validated by the existing player decoder, type4 by
   the enemy record decoder. A single host-owned enemy ID may be discovered
   only from a full type4 record; an initial delta requires a known ID. ACK/control
   classification ALWAYS uses known_enemy_id, never a newly discovered ID.
   The only mixed form is exactly one host type3 update followed by one distinct
   known enemy kind0 completion. Both still require independent ownership and
   history admission. Other publication/control mixtures remain forbidden.

   player_bytes removes only enemy ACKs/records/controls and repairs outer
   length/section counts. Labels, roster bytes and cumulative ACK are retained.
   It is a VALIDATION COPY, never native dispatch input. The original unchanged
   packet must pass both independent ownership/history/property guards before
   native delivery. Enemy values borrow the ORIGINAL input; player values and
   roster pointers refer to out's owned copies. Do not copy out without fixing
   its internal pointers. Output is cleared on failure; input is unchanged.
   Parsing establishes no authority, ownership, history or creation capacity. */
int xcx_native_joint_packet_decode(const void *,size_t,uint64_t known_enemy_id,
    XcxNativeJointPacket *out);
/* Milestone 1 step 2: the same decode for a set of up to
   XCX_NATIVE_JOINT_ENEMIES shared enemy ids. ACKs/controls of any listed id
   are enemy ACKs/controls; one carrier may hold type4 records of several ids
   (each listed, or new from a full record); every record keeps its native_id
   and out->enemy_id is the first. With one id it equals the call above
   except that a carrier may also carry a full record of a new id. */
/* Milestone 2: the shared slots plus dead natural enemies still draining. */
/* V193: 48 slots, draining dead ids, retired/refused ids, the pending scans' retired set, margin. */
/* V270: the slots term follows XCX_NATIVE_ENEMY_SLOTS (64, coop_native_enemy_spec.h). */
enum { XCX_NATIVE_JOINT_ENEMIES = 64 + 3 * XCX_NATIVE_RETIRED_IDS + 16 };
int xcx_native_joint_packet_decode_set(const void *,size_t,const uint64_t *ids,unsigned count,
    XcxNativeJointPacket *out);
/* V226: a copy of the carrier without the type4 delta records (kind 2) whose
   id is not in `ids`. Everything else is copied unchanged: both
   acknowledgement sections, the reliable messages, every other record; the
   record count and the length are corrected. Returns 1 when at least one
   record was left out (their number in *stripped, the first id in *first),
   0 when there is none or the carrier does not walk. Pure. */
int xcx_native_joint_packet_strip_unbound(const void *bytes,size_t size,const uint64_t *ids,unsigned count,
    unsigned char *out,size_t capacity,size_t *out_size,unsigned *stripped,uint64_t *first);
/* Transport framing only: accepts a bounded unbound type4 delta and ACKs for
   any framed ID, and recognizes the bounded mixed shape above without binding
   its enemy ID. Returns no validation view or discovered identity. This MUST
   NOT replace decode above or any native ownership/full-first/history guard. */
int xcx_native_joint_packet_framing(const void *,size_t);
#endif
