/* Read-only exact property acknowledgement evidence, on the retained owner. */
#ifndef XCX_COOP_NATIVE_PLAYER_PENDING_H
#define XCX_COOP_NATIVE_PLAYER_PENDING_H
#include "coop_native_player_packet.h"

enum { XCX_NATIVE_PLAYER_HISTORY=64,
       XCX_NATIVE_PLAYER_ACK_RECEIVED=1, /* Local encoded TX queue, child+b0. */
       XCX_NATIVE_PLAYER_ACK_SENT=2 };   /* Remote received RX queue, child+130. */
typedef int (*XcxNativePlayerPendingRead)(uint64_t,void *,size_t);
typedef struct XcxNativePlayerPendingHistory {
    uint64_t child,control,native_id;
    unsigned direction,count,next;
    uint16_t sequences[XCX_NATIVE_PLAYER_HISTORY];
} XcxNativePlayerPendingHistory;

/* Owner-only C bookkeeping. Call ACK_RECEIVED after the unchanged native
   records were successfully sent; ACK_SENT after successful native receive.
   Never call on enqueue/shape acceptance alone. Exact repeats retain history;
   the last64 distinct publications are retained. One child/control/object and
   direction per history; zero-initialize only for a new session, no reuse. */
int xcx_native_player_pending_record(XcxNativePlayerPendingHistory *,
    uint64_t child,uint64_t control,uint64_t native_id,unsigned direction,
    const XcxNativePlayerPacket *);

/* Caller first establishes the current owner-thread/session/roster child pin,
   and keeps it across this check and dispatch. No ownership acquisition,
   allocation, native calls or writes. Native pending queue is bounded to64
   entries and double-sampled; complete single-fragment records only. Each ACK
   must match a previously successful publication in the exact history;
   presence in encoded TX alone is insufficient because it can be unsent.
   The native queue must remain a coherent collection of this pinned object's
   complete records. History admits duplicates already retired natively;
   it never accepts arbitrary older/unsent sequences. Out receives exactly the
   validated ACKs for packet_admit(). Output zeroed on failure. With no ACKs,
   returns1 without native reads; caller still checks roster/lifecycle. */
int xcx_native_player_pending_acks(uint64_t child,uint64_t control,
    uint64_t native_id,unsigned direction,const XcxNativePlayerPacket *,
    const XcxNativePlayerPendingHistory *,XcxNativePlayerPropertyAck out[XCX_NATIVE_PLAYER_ACKS],
    XcxNativePlayerPendingRead);

/* The caller independently pins each ID and native type for this session.
   An empty/NULL history permits an already queued but unsent allowed object;
   it never supplies acknowledgement evidence. Recording an enemy publication
   uses pending_record() with an ID/sequence/kind-only validation view AFTER
   successful original delivery, under the same lifetime/type pin. */
typedef struct XcxNativePlayerPendingObject {
    uint64_t native_id;
    uint16_t native_type; /* Only native player3 or enemy4. */
    const XcxNativePlayerPendingHistory *history;
} XcxNativePlayerPendingObject;

/* Validates one complete native queue against at most two distinct pinned
   objects, retaining exact successful history for every ACK. All queue nodes
   must match an allowed ID; TX also retains and checks the native type. RX
   stores publication kind2/3 and zero flags, not the registered object type,
   so its type authority remains the caller's independent object pin. No rows
   are skipped. Complete TX payload bounds are type3=1230 and type4=247.
   Unlike the legacy single-object wrapper,
   this always checks owner and queue, including packets with no ACKs.
   A zero-count allowlist is accepted only with no ACKs and an empty coherent
   queue, supporting the initial publication before any remote ID exists.
   For completion controls, pass a separate ACK-shaped validation view and the
   corresponding opposite queue direction, just as the player flow does.
   Does not interpret controls, authorize IDs/types, record history or dispatch.
   Output is zero on failure, and contains only the requested validated ACKs. */
int xcx_native_player_pending_acks_many(uint64_t child,uint64_t control,
    unsigned direction,const XcxNativePlayerPacket *,
    const XcxNativePlayerPendingObject *,size_t object_count,
    XcxNativePlayerPropertyAck out[XCX_NATIVE_PLAYER_ACKS],XcxNativePlayerPendingRead);

typedef struct XcxNativePlayerPendingPublication {
    const void *bytes; /* Original contiguous16-byte record +8-byte fragment +payload. */
    size_t size;
} XcxNativePlayerPendingPublication;

/* Proves that each outgoing record is an exact retained native TX snapshot,
   including its header and every payload byte. The owner/thread/session pin
   must already be established and held by the caller. Checks the whole queue
   against the allowed ID/type pairs, bounded shared payload vectors and their
   controls; double samples owners, nodes, vectors and payloads. At most four
   unique complete records and64 queue entries. No live object value reads,
   history updates, packet rewriting, native calls or ACK authority. A queued
   record can predate current live values. This proves its source, not whether
   its properties are permitted; the caller retains semantic/lifecycle gates.
   Requires at least one record, each matching exactly one native queue node. */
int xcx_native_player_pending_publications(uint64_t child,uint64_t control,
    const XcxNativePlayerPendingObject *,size_t object_count,
    const XcxNativePlayerPendingPublication *,size_t publication_count,
    XcxNativePlayerPendingRead);
/* At most this many pinned objects per call: the player, the current enemy
   and, in relaxed admission only, the enemy a world reset retired. */
/* The player, then per shared enemy slot its current and retired identity
   (milestone 1 step 2: up to four slots). */
#define XCX_NATIVE_PLAYER_PENDING_OBJECTS 33
/* Native queue scan bound: 64 by default; relaxed admission may raise it
   (at most 1024). */
void xcx_native_player_pending_set_queue_limit(unsigned limit);
/* Relaxed admission (V107): accept the original multi-fragment TX/RX queue
   nodes in every scan (see coop_native_player_pending.c fragment_shape). */
void xcx_native_player_pending_set_fragments(int enabled);
/* Diagnostic only: why the last pending check on this thread refused, and the
   native ID/sequence involved (0 if none). Never authority. */
const char *xcx_native_player_pending_reason(uint64_t *native_id,unsigned *sequence);
/* Relaxed admission only (0 clears): the native ID of an object a world reset
   retired natively. Queue nodes that still carry this ID (the native
   retirement can leave records the bridge never framed, such as a deletion
   marker) are passed over by the queue scans instead of failing them; nodes
   of every other object keep the full shape, type and ownership checks. */
void xcx_native_player_pending_set_retired(uint64_t native_id);
/* Milestone 2: a dead shared natural enemy (kept, recent 16). */
void xcx_native_player_pending_set_dead(uint64_t native_id);
/* The retired identities collected by set_retired (every world reset of this
   session, oldest first up to 16). Returns the count copied. */
unsigned xcx_native_player_pending_retired_ids(uint64_t *out,unsigned capacity);
unsigned xcx_native_player_pending_retired_skips(void);
/* Diagnostic only: the raw prefix of the queue node that last failed a shape
   check (0 bytes if the last refusal was not a node shape). */
const unsigned char *xcx_native_player_pending_reason_node(unsigned *size);
/* V188: the original controller command pool (reset 0x45c91c) is a one-based
   stack of free node indices with free/used counts adding up to 256. Returns 1
   and the stack position of the next free node when a bounded call of needed
   (1-24) commands fits. Strict requires the drained pool (256 free, 0 used),
   as before; relaxed requires a consistent pool with enough free nodes. */
int xcx_native_player_pool_top(uint32_t free_count,uint32_t used_count,unsigned needed,int relaxed,unsigned *top);
#endif
