/* Coordinated fast travel (milestone 3, V187).

   The game's fast travel is 0x562ba8(destination): 0x562be0 decides whether it
   is available and stores a reason, then the original warp 0x128bc0(destination,
   0) runs. The decision calls 0xf0b44, a list of "not now" conditions (menus,
   events, game over, battle state, scripted locks ...). One of them refuses
   while an original multiplayer session is ready (0x46014c -> 0x45e710 true,
   at 0xf0c08..0xf0c14): in the original game that session existed only for an
   online mission, which a fast travel would leave. In this shared world the
   session is always up, so the host could never fast travel ("Fast travel is
   not available right now").

   Adapter (solo fast travel): on the host and the guest, that one term reads
   "no session" when 0x45e710 is called from 0xf0b44 on behalf of 0x562be0
   (f0b44's saved return address 0x562cb8) or of the per-frame fast-travel
   state: 0x4162a8 stores 0xf0cb0() at field+0x210d0, which 0x562be0 requires,
   and 0xf0cb0 tail-calls 0xf0b44 (saved return address 0x4162dc). Return to
   Skell gets the same answer: 0xf16b0 calls 0xf0b44 at 0xf16bc (saved return
   address 0xf16c0); 0x4162a8 stores its result at field+0x210d1, which the
   main menu's Return to Skell row (0x837aa8, op 1) requires, and the action
   (0x41de78, then 0x130864, which moves the player to their Skell) asks it
   again. 0x3ffdf4, the other user of 0xf0b44, keeps the real session state.
   Every other condition of 0xf0b44, 0xf16b0 and 0x562be0 is unchanged, and
   every other caller of 0x45e710 sees the real session state.
   Each player's fast travel moves that player only: 0x128bc0 entered from
   0x562bd0 is logged, not sent. The world message still carries a travel
   (destination and sequence, host to guest), and the guest still issues the
   same original warp when one arrives; the host sends only a party fast
   travel, one its player chose or agreed to (coop_travel_request.c).
   Active with native_world_follow = 1 under relaxed or passthrough admission. */
#ifndef XCX_COOP_NATIVE_FAST_TRAVEL_H
#define XCX_COOP_NATIVE_FAST_TRAVEL_H
#include "cpu.h"
#include "coop_native_session_transport.h"
#include "coop_area_gate.h"
#include <stdint.h>

enum { XCX_FAST_TRAVEL_ARM_MS=2000 };   /* a destination present this long after start is a baseline */

/* Pure: 1 when this 0x45e710 call is the session term of the fast-travel
   availability check or of Return to Skell, on the host or the guest. lr is the call's return address, saved_lr the
   return address 0xf0b44 saved at its sp+0x18; main is the module base. */
int xcx_native_fast_travel_bypass(unsigned role,uint64_t main,uint64_t lr,uint64_t saved_lr);

typedef struct XcxNativeFastTravelFollow {
    uint64_t start_ms;
    uint16_t handled;
    unsigned requests;
} XcxNativeFastTravelFollow;
/* Pure guest decision: 1 when (sequence, id) is a new host fast travel to
   follow now. The first sequence seen within XCX_FAST_TRAVEL_ARM_MS of the
   first call is the host's history, not a travel to follow. */
int xcx_native_fast_travel_follow_decide(XcxNativeFastTravelFollow *,uint16_t sequence,uint64_t now_ms);

/* Hook callbacks (recomp/coop_hooks.py SESSION_SERVICE_SITES). */
int xcx_native_fast_travel_session_check(Cpu *c);   /* 0x45e710 entry */
int xcx_native_fast_travel_warp_observe(Cpu *c);    /* 0x128bc0 entry; never skips */
/* Host: the next original fast travel (0x128bc0 from 0x562bd0) is a party travel, sent for the guest to repeat;
   cancel takes that back when the travel did not start (coop_travel_request.c). */
void xcx_native_fast_travel_party_next(void);
void xcx_native_fast_travel_party_cancel(void);

/* V188 diagnostic, read-only (never skips): stages of the availability check
   0x562be0 and the conditions of 0xf0b44 it reached, logged with the result
   and the reason the game stored, whenever they change. */
int xcx_native_fast_travel_probe_562be0(Cpu *c);
int xcx_native_fast_travel_probe_562bfc(Cpu *c);
int xcx_native_fast_travel_probe_562c94(Cpu *c);
int xcx_native_fast_travel_probe_562cb4(Cpu *c);
int xcx_native_fast_travel_probe_562cb8(Cpu *c);
int xcx_native_fast_travel_probe_562cc4(Cpu *c);
int xcx_native_fast_travel_probe_562bbc(Cpu *c);
int xcx_native_fast_travel_probe_562d20(Cpu *c);
int xcx_native_fast_travel_probe_f0b70(Cpu *c);
int xcx_native_fast_travel_probe_f0b7c(Cpu *c);
int xcx_native_fast_travel_probe_f0b88(Cpu *c);
int xcx_native_fast_travel_probe_f0b94(Cpu *c);
int xcx_native_fast_travel_probe_f0b9c(Cpu *c);
int xcx_native_fast_travel_probe_f0ba4(Cpu *c);
int xcx_native_fast_travel_probe_f0bbc(Cpu *c);
int xcx_native_fast_travel_probe_f0c08(Cpu *c);
int xcx_native_fast_travel_probe_f0c18(Cpu *c);
int xcx_native_fast_travel_probe_f0c30(Cpu *c);
int xcx_native_fast_travel_probe_f0c44(Cpu *c);
int xcx_native_fast_travel_probe_f0c60(Cpu *c);
int xcx_native_fast_travel_probe_f0c68(Cpu *c);
int xcx_native_fast_travel_probe_f0c88(Cpu *c);
int xcx_native_fast_travel_probe_f0c74(Cpu *c);

/* V197 diagnostic (coordinated quest events): entry of the game's flag setter
   0xc94a0(type, index, value, notify). Logs each (type, index) whose value
   changes from the last one seen, with the caller, on either game. Read-only. */
int xcx_native_flag_observe(Cpu *c);

/* Session tick (from world follow): host publishes, guest follows. */
/* Pure: 1 when the guest's game can take the host's fast travel now: its own
   player is settled in the overworld or in an interior scene. V259 (user's
   V258 session: the host fast travelled into the BLADE Barracks, the guest
   followed, and the host's next fast travel out was never followed because
   only the overworld class counted). The original warp 0x128bc0 is the one the
   host's own map menu ran from inside the Barracks in that session. */
void xcx_native_fast_travel_join(Cpu *,uint64_t host_actor);
/* V441: the original coordinate travel to where own_actor stands (a world rebuild in place). 1 when requested. */
int xcx_native_fast_travel_here(Cpu *,uint64_t own_actor,const float last[4]);   /* last: x y z yaw (radians) used when there is no actor, or NULL */
int xcx_native_fast_travel_follow_ready(unsigned area_class);

/* Session tick (from world follow): host publishes, guest follows.
   area_class: settled area class of this game's player, 0 while unsettled. */
void xcx_native_fast_travel_tick(Cpu *c,XcxNativeSessionTransport *t,unsigned role,unsigned area_class);
/* V386: the guest travels to the host again after it has followed a host game over, once its own world reset
   (counted beyond after_rebinds) is complete. */
void xcx_native_fast_travel_join_again(int after_rebinds);   /* negative: at once */
/* V465, test aid only (test_travel_file in xcx.ini; see the .c file). Both games, once per session update. */
void xcx_native_test_travel_tick(Cpu *c,unsigned role);
unsigned long long xcx_test_travel_newest_serial(const char *text);   /* the highest serial of a test file's lines */
int xcx_native_test_close_stuck(void);   /* test aid: the "stuck" line of the test travel file */
#endif
