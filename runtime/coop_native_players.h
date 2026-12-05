#ifndef XCX_COOP_NATIVE_PLAYERS_H
#define XCX_COOP_NATIVE_PLAYERS_H
#include "cpu.h"
void xcx_native_players_register(void);
/* The caller holds the native controller and enters its verified world stack.
   Return zero while player-owned resources require that controller to survive. */
int xcx_native_players_controller(Cpu *,uint64_t controller,unsigned role,int ready,int closing);
/* Relaxed world follow: this machine's completed world resets (rebinds),
   whether one is in progress, and when the latest one was first noticed
   (plat_now_ms, 0 if never). Read on the session owner thread. */
void xcx_native_players_world_state(unsigned *rebinds,int *resetting,uint64_t *reset_ms);
/* V284 (coop_native_presence.h): the session reports whether the own game has
   settled in the interior area class; 1 while the own objects carry state 2. */
void xcx_native_players_interior(int interior);
int xcx_native_players_away(void);
/* Read only: the local player's current HP (1 if known). */
int xcx_native_players_local_hp(int32_t *hp);
int xcx_native_players_paused_since(uint64_t when);
int xcx_native_players_live(void);
void xcx_native_players_actor(Cpu *,uint64_t actor,float dt);
int xcx_native_players_post_read(Cpu *);
/* V214: the local player's own Skell update while riding (coop_native_skell.c). */
void xcx_native_players_riding_tick(Cpu *,uint64_t skell_actor);
int xcx_native_players_resource_probe(Cpu *);
/* Optional publisher diagnostics and separately opted-in original-source
   status removal preservation. Hooks always return zero to resume native code. */
int xcx_native_players_property_before(Cpu *);
int xcx_native_players_property_delta_after(Cpu *);
int xcx_native_players_property_full_after(Cpu *);
#endif
