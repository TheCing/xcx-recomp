// Where mod regions go in the panels' lists (runtime/region_order.c, docs/regions.md "Placing a region in the lists").
// A region in a mod's mod.json may name a neighbor: "after": "<spot>" or "before": "<spot>", where the spot is a game
// region's key (region_order_key_name), a region of the same mod by its name, or another mod's region as
// "<mod id>/<name>". Regions that name the same spot go in Mod priority order (highest first) and, within a mod, in
// mod.json order; a region placed next to a mod region goes right beside it, with that region's own neighbors.
// Regions without a place, or whose spot can't be found, go at the end in the same order (with whatever is placed next
// to them); regions in a circle (placed next to each other), and those placed next to one, go last.
#pragma once
#include <stdint.h>

// The game regions a region can be placed next to, in the order the full list (Region Intel) has them. Map Shortcuts'
// NLA Armory Alley counts as lying between the districts and BLADE Barracks.
enum {
    REGION_KEY_PRIMORDIA, REGION_KEY_NOCTILUM, REGION_KEY_OBLIVIA, REGION_KEY_SYLVALUM, REGION_KEY_CAULDROS,
    REGION_KEY_INDUSTRIAL, REGION_KEY_COMMERCIAL, REGION_KEY_RESIDENTIAL, REGION_KEY_UNDEVELOPED,
    REGION_KEY_ADMINISTRATIVE, REGION_KEY_ARMORY_ALLEY, REGION_KEY_BLADE_BARRACKS,
    REGION_ORDER_KEYS
};
// The key's name in mod.json ("cauldros", "blade-barracks", ...); NULL for a number out of range.
const char *region_order_key_name(int key);
// The key a name means, -1 when it is none of them.
int region_order_key(const char *name);

// One mod region, in Mod priority order (highest first), each mod's in its mod.json order.
typedef struct {
    const char *mod, *name;   // its mod's id and its name there
    const char *spot;         // its "after" or "before" value; NULL or "" for none
    int before;               // 1: "before" the spot
} RegionPlace;

// What region_order_resolve found for each region.
typedef struct {
    int rank;      // its place among the mod regions in the full list (0 first); -1: at the very end (see why)
    int key;       // the game region its chain of neighbors starts at; -1: the chain is at the end
    int before;    // 1: that chain hangs before the key
    int why;       // why it isn't beside the spot it named: 1 no such region, 2 in a circle of regions, 3 placed next
                   // to a circle, 4 no memory (0: it is, or it named none)
} RegionSpot;

// Works out the full order once. out[0..n) one per region.
void region_order_resolve(const RegionPlace *places, int n, RegionSpot *out);

// One panel's rows. keys[0..ngame): the panel's game entries in its own order, each its REGION_KEY_* or -1 for an entry
// no region is placed beside (Map Shortcuts' Skell). rows[] gets, in display order, each game entry (its index in keys)
// and each region (-1 - its index); the regions at the end come after the last game entry. A region whose key the panel
// doesn't show goes after the nearest game region before that key in the full list that the panel shows, else before
// the nearest one after it. Returns the rows written (at most cap).
int region_order_panel(const int *keys, int ngame, const RegionSpot *spots, int n, int *rows, int cap);
