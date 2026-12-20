// XCX_ENEMIES_WHILE_MOVING: enemies that come in range appear while the player keeps moving (1), or only once the
// player stops, as in the game (0).
//
// The game's enemy spawner manager adds no spawner to its active list while the enemies of another one are leaving,
// and a moving player always leaves some behind, so the enemies ahead wait until the player stops and then appear all
// at once. Set "enemypop" (recomp/patches-upd.txt, where the two branches are described) lets new spawners join while
// others are leaving. After every present rt_enemy_pop_update turns the set on or off to match the menu: the next list
// update, a few times a second, follows it. How many enemies exist at once stays bounded by the game's own cap.
#include "cfg.h"
#include "host.h"

static int enemy_pop_set = -2;

// 1 when this build has the enemypop patch set (the 2.0.0 update): the menu greys the row out otherwise.
int rt_enemy_pop_available(void) {
    if (enemy_pop_set == -2) enemy_pop_set = rt_patch_set("enemypop");
    return enemy_pop_set >= 0;
}

static int enemy_pop_applied = -1;   // the state of the set, -1 before the first update

// At boot and after every present: the value of XCX_ENEMIES_WHILE_MOVING, applied when it changed.
void rt_enemy_pop_update(void) {
    if (!rt_enemy_pop_available()) return;
    int on = cfg_bool("XCX_ENEMIES_WHILE_MOVING");
    if (on == enemy_pop_applied) return;
    rt_patch_switch(enemy_pop_set, on);
    enemy_pop_applied = on;
    rt_log("enemies: %s", on ? "appear while the player moves" : "the game's: new ones wait while others leave");
}
