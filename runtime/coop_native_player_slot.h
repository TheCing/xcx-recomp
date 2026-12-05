/* One temporary companion-slot reservation for the local native session. */
#ifndef XCX_COOP_NATIVE_PLAYER_SLOT_H
#define XCX_COOP_NATIVE_PLAYER_SLOT_H
#include "cpu.h"
#include <stdatomic.h>

typedef int (*XcxNativeSlotRead)(uint64_t,void *,size_t);
typedef uint64_t (*XcxNativeSlotResolve)(uint32_t);
enum XcxNativePlayerSlotPhase {
    XCX_NATIVE_SLOT_UNUSED=0, XCX_NATIVE_SLOT_RETIRING_OFFLINE=1,
    XCX_NATIVE_SLOT_RESERVED=2, XCX_NATIVE_SLOT_RETIRING_REMOTE=3,
    XCX_NATIVE_SLOT_RESPAWN_PENDING=4, XCX_NATIVE_SLOT_RESTORED=5,
    XCX_NATIVE_SLOT_UNCERTAIN=6, XCX_NATIVE_SLOT_REFUSED=7
};
typedef struct XcxNativePlayerSlotState {
    /* Zero initialize once. A refused/uncertain attempt is never retried. */
    atomic_uint busy,contended;
    uint32_t phase,closing,master_handle,old_handle,remote_handle,restored_handle;
    uint32_t guard_reported; /* At most one detailed view/surroundings refusal. */
    /* World rebind (relaxed mode): a world reset rebuilds slot1 from the
       network character record (backing state 4) written by the earlier
       remote creation. Set before begin to accept that record. */
    uint32_t accept_network_record;
    /* V288: the party slot index this reservation works on (1 to 3; 0 means
       1, the slot of every build up to V287), set by the caller before
       begin; empty = the slot held nobody when it was reserved, so release
       clears it with the original 0x34c4f0 and respawns nobody. */
    uint32_t index,empty;
    uint32_t old_children[2],remote_children[2];
    /* V206: slot1's Skell (party entry +4, the "doll" handle read by
       0x1f2728 through 0x174828) as found at begin; 0 = none. It is not
       retired or changed and must stay the same while the slot is held. */
    uint32_t secondary_handle;
    uint64_t owner_thread,guest_tls,world,characters,persistent,master,old_actor;
    uint64_t remote_actor,remote_object,remote_control,scratch;
    uint8_t backing[4][0x748],party[32],modes[4][3];
    float position[3],yaw;
    const char *reason;
} XcxNativePlayerSlotState;

/* Call only from the verified serialized ordinary controller/world owner,
   with a fresh settled area and positive/unpaused native update. The caller
   owns that admission decision on EVERY call; these helpers do not establish
   worker exclusion. Read/resolve callbacks are read-only and cannot call guest
   code. Current master must remain the same slot0 generation and world.

   begin backs up the four character backing records and saved descriptors,
   then requests ordinary retirement of ONLY an offline slot1 actor and up to
   two verified leaf type7 equipment children with that exact parent handle.
   poll waits for generation invalidation AND native party handle clearing,
   and equipment generations before original34c4f0(1,0). It never erases a
   generation/party record itself.
   On return1 with phase RESERVED, the caller may create its remote slot1 actor.

   release accepts the caller-retained exact remote holder, or all zeros if no
   remote actor was created. Call before unregistering the remote object. It
   requests ordinary retirement once; poll waits before original appearance
   restoration and12be18(slot1,position,focus0,mainQueue0,yaw). The latter copies
   two work records; the ordinary engine executes them. Special126c48 behavior
   must be inactive (original c96d0(1,0x7fb4) predicate false at authorization).
   Success is reported
   only after a NEW offline slot1 generation appears. Other slots/saved party
   must remain unchanged. Restored slot1 names must match through a bounded NUL
   at the same position; only their unused primary0x40/secondary0x20 tails are
   ignored, matching native strcpy semantics. All other bytes remain strict.
   No live model construction is replaced here.

   All calls preserve Cpu/FP state. Return1 means the requested phase is ready,
   0 waiting/disabled, -1 guard refusal (reason set), -2 uncertain after a native
   operation. No direct actor/party/character stores, no timeout frees/retries.
   State and scratch must outlive all calls; uncertain scratch stays retained. */
/* The party slots (bits 1..3) that reservations hold at the moment; a
   reservation's surroundings check leaves the others' slots out. */
void xcx_native_player_slot_claimed(unsigned mask);
int xcx_native_player_slot_begin(int enabled,XcxNativePlayerSlotState *,Cpu *,
    uint32_t master_handle,XcxNativeSlotRead,XcxNativeSlotResolve);
int xcx_native_player_slot_poll(int enabled,XcxNativePlayerSlotState *,Cpu *,
    XcxNativeSlotRead,XcxNativeSlotResolve);
int xcx_native_player_slot_release(int enabled,XcxNativePlayerSlotState *,Cpu *,
    uint32_t remote_handle,uint64_t remote_object,uint64_t remote_control,
    XcxNativeSlotRead,XcxNativeSlotResolve);
#endif
