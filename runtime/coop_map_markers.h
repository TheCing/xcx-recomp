#ifndef XCX_COOP_MAP_MARKERS_H
#define XCX_COOP_MAP_MARKERS_H
#include "cpu.h"
/* At the entry of the minimap updater that follows the party updater (x0 = the minimap HUD): the other player's
   party icon becomes a recolored player arrow turned with their facing (coop_map_markers.c). Always 0: the
   original goes on. */
int xcx_coop_map_markers_minimap(Cpu *c);
#endif
