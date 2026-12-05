/* Pure bounded type-4 values only. No native calls, memory, or authority. */
#ifndef XCX_COOP_NATIVE_ENEMY_PACKET_H
#define XCX_COOP_NATIVE_ENEMY_PACKET_H
#include "coop_native_player_packet.h"

enum { XCX_NATIVE_ENEMY_KEYS=11, XCX_NATIVE_ENEMY_VALUES=181,
       /* V252 (automated V250 run native-auto-v250-20261122-235130: a host enemy
          with three status effects publishes its whole record as 247 bytes
          plus three 86-byte rows, keys 11, 267 and 523, 505 bytes; our 333
          byte bound refused it, the host's carrier was withheld and the
          original retransmitted it for the rest of the session). The bound
          is the whole record with a row in each of the eight row keys. */
       XCX_NATIVE_ENEMY_PAYLOAD_MAX=247+86*8, XCX_NATIVE_ENEMY_RECORD_MAX=24+247+86*8,
       XCX_NATIVE_ENEMY_HP_VALUE=80, XCX_NATIVE_ENEMY_COUNTER_VALUE=164,
       XCX_NATIVE_ENEMY_EFFECT_BYTES=80 };
typedef struct XcxNativeEnemyPropertyRecord {
    uint64_t native_id;
    uint16_t sequence,key_mask,purge_sequence;
    uint8_t kind;
    const unsigned char *values[XCX_NATIVE_ENEMY_KEYS];
    /* Delta key11/index0 only: borrowed status22/slot14 row, or NULL for
       the native zero-length deletion. Bit11 distinguishes deletion from
       omission. Admission needs the separate explicit source policy below. */
    const unsigned char *effect_row;
} XcxNativeEnemyPropertyRecord;

/* Reads one record at the START of a caller-bounded span: native16-byte
   header,8-byte fragment header, then fixed-length properties. Returns the
   consumed byte count, or0; trailing bytes belong to the caller, are not
   validated, and MUST NOT be dispatched on this result. Output is cleared on
   failure and property pointers borrow the input. Supports type4, full3/all11
   or nonempty delta2, one complete fragment, finite position/angles/motion,
   key5 motion flags limited to bits0..2, byte0/1
   presence for HP/counter, positive int32 HP when present, ancillary HP count
   0..16 with positive int32 HP for every used entry, and empty nested-state
   marker0/1. Native scalar padding and unused ancillary entries are ignored.
   Delta key11 additionally recognizes one80-byte status22/slot14 row or its
   zero-length deletion. Source IDs belong to namespace1/2; their ownership is
   not established here. Duration20, effect25 and scalar15 remain pinned;
   native ignored bytes and the wrapping revision stay opaque. No other nested
   index, full status initialization, envelope, ACK, roster, control or
   fragmentation support. Default value admission rejects any status
   field, including deletion. Decode alone never authorizes native dispatch
   or object creation. */
size_t xcx_native_enemy_record_decode(const void *,size_t,XcxNativeEnemyPropertyRecord *);
/* STRUCTURE ONLY: explicitly permits zero present body/used-part HP in the
   same bounded format. The ordinary decoder above stays positive-only. This
   does not authorize zero initialization, native break/death, or dispatch;
   the separate default-off ticket below is also required for value admission. */
size_t xcx_native_enemy_record_decode_terminal(const void *,size_t,XcxNativeEnemyPropertyRecord *);
/* Exact bounded status22 row semantics and source IDs only. The caller must
   independently establish both current player owners and native resources.
   Shares the record policy; never supplies publication or native authority. */
int xcx_native_enemy_status22_row(const void *,size_t,uint64_t host_id,uint64_t guest_id);

typedef struct XcxNativeEnemyBaseline {
    uint64_t native_id;
    int32_t max_hp;
    uint16_t last_sequence;
    uint8_t valid;
    unsigned char initial[XCX_NATIVE_ENEMY_VALUES];
    unsigned char current[XCX_NATIVE_ENEMY_VALUES];
    /* Retain the last row even after deletion: future admissions must still
       validate its source against the current explicit two-player policy. */
    uint8_t effect_seen,effect_present;
    unsigned char effect_row[XCX_NATIVE_ENEMY_EFFECT_BYTES];
} XcxNativeEnemyBaseline;

typedef struct XcxNativeEnemyPacketTicket {
    uint64_t native_id,expected_counter;
    int32_t max_hp,expected_hp;
    /* Flatten keys0..10 with lengths16,4,12,8,4,24,8,80,16,8,1. These
       initial values and HP/counter require separate caller authority: either
       a validated native owner snapshot or an authenticated host descriptor
       admitted by an explicit spawn/value/consumer policy. Decoding a record
       alone never supplies that authority. */
    const unsigned char *initial_values;
    size_t initial_size;
    const XcxNativeEnemyBaseline *baseline; /* NULL for first full. */
    /* Opt-in caller policy, not native ownership/consumer authority. Default0
       pins used part HP. Value1 permits positive reductions (or zero with the
       separate terminal flag), retaining count and initial maxima and rejecting
       increases from current values. */
    uint8_t allow_part_reduction;
    /* Default0 preserves the positive-only policy. Value1 allows monotonic
       present body HP down to0 only after an established baseline. A previously
       absent body value cannot first become present at0. Used-part zeros also
       require allow_part_reduction=1. Initial values/first full remain positive;
       zero cannot heal/regrow. No native terminal/lifecycle permission. */
    uint8_t allow_terminal_zero;
    /* Default0 closes status history and updates. Both IDs must be current
       caller-owned players, host high16=1 and guest high16=2. The pure module
       checks exact IDs only; native ownership/resources remain caller gates. */
    uint64_t effect_host_id,effect_guest_id;
} XcxNativeEnemyPacketTicket;

/* Caller pins nonzero host-owned ID(high16=1), maxHP, initial181-byte state
   and expected merged HP/counter. First record must be a full semantic initial
   match: ignore key5 padding22..23, key6 padding7, key7 padding1..3 and unused
   ancillary entries, key8 padding1..7, and absent scalars. The caller MUST
   separately prove that native consumer
   part count equals this wire count before delivery/consumption.
   Presence must match the initial ticket; an absent scalar does not authorize
   HP/counter application. Subsequently pose keys2/3, motion key5, key7 bytes4..7(HP), and
   key8 bytes8..15(counter) may differ. Presence0->1 requires a newer sequence;
   presence1->0 is rejected. Key7 count0..16 and exactly that many positive
   ancillary HP entries stay initial-pinned by default, independent of scalar
   presence. With allow_part_reduction=1 and allow_terminal_zero=0, each used part must remain positive,
   no greater than its initial value, and no greater than its previous current
   value. Count changes remain rejected; this flag does not authorize part
   break/regrowth effects or replace native part identity/consumer checks.
   All other fields,
   including the nested marker, stay pinned.
   Delta key11 may set/delete exact status22 only with an established baseline,
   marker1 and both explicit source IDs. Deleting an unseen status is refused.
   The last row is retained after deletion and its source policy is required
   on EVERY later admission, even when this record omits key11. Newer rows may
   switch between the two owned sources. Full records after any retained
   history are refused; their nested replacement semantics are not admitted.
   Stale/equal records cannot change
   status presence/history/semantics; ignored bytes1..7,25..27,32..35,73..79
   do not cause a semantic difference. Revision byte72 is compared exactly.
   By default present HP must be1..maxHP and equal expected_hp; present counter must equal
   expected_counter (no inferred monotonicity). Absent expected values are
   ignored. New sequences use uint16 half-range order; exact half-cycle fails.
   Stale/equal records require semantic equality with current state AND their
   cutoff before current seq, and return the unchanged baseline. Output
   unchanged on failure, no input writes.
   Caller commits next ONLY after successful authorized native delivery.

   This does NOT establish sender authentication, encounter/spawn identity,
   actor/record ownership, pending-queue safety, freshness, HP authority, native
   lifecycle or dispatch authorization. Those remain independent prerequisites.
   With allow_terminal_zero=1, established present body HP must additionally
   be nonincreasing;0 is allowed and must match expected_hp. A first present0
   from an absent body scalar is refused. With both flags1, used parts may
   decrease to0, retaining count, initial bounds and current monotonicity.
   A baseline containing zeros is refused when this flag is0. Bootstrap still
   requires strictly positive initial state and a full initial semantic match.
   Native part-break/death effects, rewards and new enemy creation remain
   outside this module. No runtime consumer is enabled by these pure checks. */
int xcx_native_enemy_record_admit(const XcxNativeEnemyPropertyRecord *,
    const XcxNativeEnemyPacketTicket *,XcxNativeEnemyBaseline *next);
/* Relaxed (milestone 1): a part may reach HP 0 (broken) while the body lives.
   Part HP still never rises and never exceeds its limit. Default off. */
void xcx_native_enemy_packet_relaxed_parts(int enabled);
#endif
