/* Kill rewards in the shared world (V239).

   The original grants a kill's rewards on the game where the enemy actor dies:
   the enemy's death handler (0x1a4204) runs a credit preamble when the actor
   was in battle (actor +0xb6 bit 5) and the local combat manager participates
   ([[0x1d55678]]+0x2e8 != 0). It calls
     0x6a9c0(combat, exp, level)   experience, per character record (0x6b050)
     0x6b584(combat, points, 0)    class points, per character record (0x6bc70)
   then the money event and event 0x72 (the drop records, rolled locally).
   Both progression routines begin with the online-session term
   (0x46014c -> 0x45e710) and return at once while a session is ready
   (0x6aa00..0x6aa04, 0x6b5a0..0x6b5a8): in the original an online session meant
   a mission, whose rewards are given by the mission and not per kill. In this
   shared world the session is always up, so neither game granted experience
   or class points for a kill.

   Adapter (passthrough admission, both games): that one term reads "no
   session" when 0x45e710 is asked by those two routines (return addresses
   0x6aa04 and 0x6b5a8). Everything else of the routines is the original's:
   which characters receive how much, level-ups, the results display. Each
   game computes the rewards of its own party from the death of its own copy;
   nothing is copied between the games and no reward is created by us. Every
   other caller of 0x45e710 keeps the real session state.

   Readouts (read-only): the death handler's preamble inputs, the character
   records' level and experience before and after a grant (read from the
   records themselves, 0x34a8c0: [0x1dc1408] + index*0x7f8 + 0xf8), the drop
   event. */
#ifndef XCX_COOP_NATIVE_REWARDS_H
#define XCX_COOP_NATIVE_REWARDS_H
#include "cpu.h"
#include <stdint.h>

/* Pure decision: 1 = experience site, 2 = class point site, 0 = not ours. */
int xcx_native_rewards_session_site(uint64_t main,uint64_t lr);
/* From the 0x45e710 entry hook. Returns 1 when it answered (x0 = 0). */
int xcx_native_rewards_session_check(Cpu *c);
/* Read-only observers (hook points inside the original functions). */
int xcx_native_rewards_death_observe(Cpu *c);      /* 0x1a4204 */
int xcx_native_rewards_drop_observe(Cpu *c);       /* 0x1a59d4 */
int xcx_native_rewards_final_observe(Cpu *c);      /* 0x1a4164: event 0x2e case (V242 readout) */
int xcx_native_quest_broadcast_observe(Cpu *c);  /* 0xef690: "enemy defeated" broadcast to the managers (V249 readout) */
int xcx_native_quest_update_observe(Cpu *c);     /* 0xd0c30: the quest manager's pass over its running quests (V250 readout) */
int xcx_native_quest_kill_observe(Cpu *c);
int xcx_native_quest_copy_announce(Cpu *c);      /* 0x1a424c: the death handler's copy test before its broadcast (V251) */
int xcx_native_quest_copy_announce_allowed(uint32_t actor_flags,uint16_t battle_flags,unsigned participation);       /* 0xd58a0: the quest manager's receiver of that broadcast (V249 readout) */
int xcx_native_rewards_rate_observe(Cpu *c);       /* 0x1d32a4: adds to an enemy record's experience rate (V243 readout) */
#endif
