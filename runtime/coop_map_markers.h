#ifndef XCX_COOP_MAP_MARKERS_H
#define XCX_COOP_MAP_MARKERS_H
#include "cpu.h"
/* At the entry of the minimap updater that follows the party updater (x0 = the minimap HUD): the other player's
   party icon becomes a recolored player arrow turned with their facing (coop_map_markers.c). Always 0: the
   original goes on. */
int xcx_coop_map_markers_minimap(Cpu *c);
/* At the entry of the map view's per-frame update of the player's marker (main+0x7ac138, x0 = the map view): makes,
   moves, turns and colors one more marker of the same kind for the other player. Always 0. */
int xcx_coop_map_markers_map(Cpu *c);
/* plat_now_ms() of the last such update: the map screen is open while this is recent. 0 before the first. */
uint64_t xcx_coop_map_markers_map_seen_ms(void);
/* At the entry of the map view's marker clearing (main+0x7a6e10) and of its dtor (main+0x7a56d0), x0 = the view:
   releases that marker before the game lets go of the layout it hangs under. Always 0. */
int xcx_coop_map_markers_map_teardown(Cpu *c);
/* The session's tick (coop_native_world_follow.c): the map the other game's player is on (8 bytes, the game state
   block's map name), or NULL while it is not known. The map screen shows their marker only when it is this game's. */
void xcx_coop_map_markers_peer_map(const char *map);
/* This game's map name, 8 bytes with its zeros; 0 when it cannot be read. */
int xcx_coop_map_markers_own_map(char *map);
#endif
