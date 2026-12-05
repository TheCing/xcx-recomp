/* Validation-only admission for one original owner-directed damage frame. */
#ifndef XCX_COOP_NATIVE_COMBAT_H
#define XCX_COOP_NATIVE_COMBAT_H
#include <stddef.h>
#include <stdint.h>

enum { XCX_NATIVE_COMBAT_FRAME_SIZE=72,
       XCX_NATIVE_COMBAT_SEND=1, XCX_NATIVE_COMBAT_RECEIVE=2,
       XCX_NATIVE_COMBAT_PRE_DISPATCH=3 };
typedef struct XcxNativeCombatFrame {
    uint64_t target_id,source_id;
    uint32_t float_bits[3],control;
    int32_t amount;
} XcxNativeCombatFrame;
/* Two players and up to four shared enemies (milestone 1 step 2). */
#define XCX_NATIVE_COMBAT_COUNTER_PREFIX 18
typedef struct XcxNativeCombatContext {
    uint64_t child,child_control,local_peer,sender_peer;
    uint16_t sequence;
    unsigned phase,retained_queue;
    /* Scratch prefix of earlier admitted fresh frames in this one incoming
       carrier. Never native state, delivery history, or a persistent ledger.
       RECEIVE/PRE restart from zero; SEND/retained contexts leave it zero. */
    unsigned counter_prefix_count;
    uint64_t counter_prefix_ids[XCX_NATIVE_COMBAT_COUNTER_PREFIX];
    int32_t counter_prefix_delta[XCX_NATIVE_COMBAT_COUNTER_PREFIX];
    /* Complete fresh host-enemy damage frames already admitted in this
       carrier, for one exact guest target. The native queued-job sum is
       sampled separately; this scratch value is never a reservation. */
    uint64_t damage_prefix_target,damage_prefix_amount;
    unsigned damage_prefix_count;
} XcxNativeCombatContext;

/* No native reads or authority are implied by successful decoding. The exact
   channel0/subtype0 envelope contains one category2/subtype6 body. Opaque
   native header/control/padding bytes remain unchanged. */
int xcx_native_combat_frame_decode(const void *,size_t,XcxNativeCombatFrame *);

/* The callback is read-only and may run repeatedly for the same sequence.
   It must verify actual retained player/enemy IDs, owner/lifecycle/context,
   queue capacity and permitted controls. It must not consume a ticket, call
   native code, or infer delivery. retained_queue identifies a native TX
   entry awaiting ACK; its old amount is not a new damage authorization.
   Native reliable sequence handling, not this callback, suppresses replay.
   The owning callback must not reacquire locks held by its caller. */
typedef int (*XcxNativeCombatAuthority)(void *,const XcxNativeCombatContext *,
    const XcxNativeCombatFrame *,const unsigned char *frame,size_t);
/* Default is disabled. Register before starting the native transport; clear
   before releasing callback state. Concurrent/reentrant calls fail closed. */
int xcx_native_combat_set_authority(XcxNativeCombatAuthority,void *);
int xcx_native_combat_admit(const XcxNativeCombatContext *,const void *,size_t);
#endif
