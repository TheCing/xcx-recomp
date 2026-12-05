/* Relaxed world follow: when the host's own game returns it to a landmark (a
   host-only game over), the guest's world is otherwise left behind. The host
   announces each completed native world reset as a generation number on the
   paired transport; the guest then issues the same original full-reset request
   the host's game-over handler issued (1231e0 with request word 0), so the
   game's own cleanup and reload (ecaf0 -> ecf90) rebuild the guest's world.
   The guest never resets merely because the host is downed: only a completed
   host reset that ended the host's game over is announced (V263; before, every
   host reset was, which also pulled the guest through the host's quest scenes). A guest that reset
   on its own around the same time (a party wipe) is not reset again.
   Opt-in: native_world_follow = 1 with native_admission = relaxed. */
#ifndef XCX_COOP_NATIVE_WORLD_FOLLOW_H
#define XCX_COOP_NATIVE_WORLD_FOLLOW_H
#include "cpu.h"
#include "coop_native_session_transport.h"
#include <stdint.h>

enum {
    XCX_WORLD_FOLLOW_ARM_MS=2000,     /* host generation present this long after start is a baseline, not a reset */
    XCX_WORLD_FOLLOW_GRACE_MS=6000,   /* time for the guest's own reset to begin (party wipe) */
    XCX_WORLD_FOLLOW_RECENT_MS=20000  /* a guest reset noticed this close before the notice counts as followed */
};
typedef enum XcxWorldFollowDecision {
    XCX_WORLD_FOLLOW_NONE=0,     /* nothing new */
    XCX_WORLD_FOLLOW_WAIT,       /* new host generation; waiting for the guest's own reset */
    XCX_WORLD_FOLLOW_ALREADY,    /* the guest reset too (party wipe): nothing to do */
    XCX_WORLD_FOLLOW_REQUEST     /* issue the native full-reset request now */
} XcxWorldFollowDecision;
typedef struct XcxNativeWorldFollow {
    uint64_t start_ms,notice_ms;
    uint32_t handled,pending;
    unsigned rebinds_at_notice,requests,skipped;
} XcxNativeWorldFollow;

/* Pure guest decision, no native access. now_ms and local_reset_ms come from
   the same monotonic clock (local_reset_ms 0 = never). Each host generation
   yields at most one REQUEST or ALREADY. */
XcxWorldFollowDecision xcx_native_world_follow_decide(XcxNativeWorldFollow *,uint32_t host_generation,
    unsigned local_rebinds,int local_resetting,uint64_t local_reset_ms,uint64_t now_ms);

/* Pure host rule (V263): nonzero while the host's own game over is under way,
   so that the world reset that ends it is the one announced to the guest.
   Bit 0: the host's player has no HP or the original game-over machine is in
   its sequence (state 4, see coop_native_world_follow.c countdown_tick).
   Cleared when the player stands again outside a reset and that machine is
   in neither its waiting state 3 nor state 4 (Help Up).
   V386 (user's V385 session native-manual-v385-newgame-20261125-224452969-
   33108: the host waited out its 30 s countdown, the machine went from 3 to
   0 with HP still 0, HP came back before the players layer counted the
   reset, the latch was cleared in between and the reset was taken for a
   quest scene: "did not follow a game over ... the guest keeps its world").
   Bit 1: the machine was seen waiting (state 3) with no HP. Bit 2: the game
   over is certain, either state 4 was seen or the wait ended with HP still
   0 (Help Up raises HP while the machine waits); from then on the value is
   kept whatever HP does, until the caller consumes it at the reset. */
static inline int xcx_native_world_follow_gameover_latch(int latched,int hp_known,int hp,
    int state_known,unsigned state,int resetting) {
    if(latched&4)return latched;
    if(state_known && state==4)return latched|1|4;
    if(hp_known && hp==0) {
        if(state_known && state==3)return latched|1|2;
        if((latched&2) && state_known)return latched|1|4;
        return latched|1;
    }
    if(hp_known && hp>0 && !resetting && state_known && state!=3 && state!=4)return 0;
    return latched;
}

/* Session owner thread, once per session tick while gameplay is live.
   Host: announces its completed reset count. Guest: follows. */
/* area_class: the settled area class of this game's player (coop_area_gate.h), 0 while unsettled. */
void xcx_native_world_follow_tick(Cpu *,XcxNativeSessionTransport *,unsigned role,unsigned area_class);

/* Spectator countdown (opt-in native_world_spectator = 1): see
   coop_native_world_follow.c countdown_tick. Runs inside the tick. */
/* The original full world reset (1231e0, request word 0), as the game-over
   handler issues it. Step 3: the host requests it once after the session is
   up so the native placement spawner respawns every natural enemy while
   sharing is possible; the guest follows. */
void xcx_native_world_request_reset(Cpu *c);
#endif
