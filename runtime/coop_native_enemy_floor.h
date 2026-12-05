/* Lowest enemy body HP that native combat admission accepts while shared
   enemy death is not implemented: no admitted message may carry the shared
   enemy to its death. Strict builds keep the original 80000. The relaxed
   experiment (native_admission = relaxed) lowers it to 10000 so players can
   fight long enough to test defeat and revival. */
#ifndef XCX_COOP_NATIVE_ENEMY_FLOOR_H
#define XCX_COOP_NATIVE_ENEMY_FLOOR_H
#include "cfg.h"
#include "coop_native_enemy_spec.h"
#include <stdint.h>
#include <string.h>
/* Milestone 1: for another shared enemy the floor is relative to its bound
   maximum (relaxed 10%, strict 75%; at least 1); the default Tyrant keeps
   10000/80000. While the maximum is unknown the floor is unreachable. */
/* Milestone 2: a shared natural enemy may die. Its death, fade, retirement
   and type-4 unregistration are the game's own; no floor applies. */
/* Passthrough (experimental): no floor for any shared enemy; every death is
   the game's own. */
static inline int xcx_native_enemy_death_allowed(void) {
    const char *v=cfg_get("XCX_NATIVE_ADMISSION");
    return xcx_native_enemy_slot_natural() || (v && !strcmp(v,"passthrough"));
}
static inline int32_t xcx_native_enemy_hp_floor(void) {
    if(xcx_native_enemy_death_allowed())return 0;
    const char *v=cfg_get("XCX_NATIVE_ADMISSION");
    int relaxed=v && (!strcmp(v,"relaxed")||!strcmp(v,"passthrough"));
    if(xcx_native_enemy_spec_default())return relaxed ? 10000 : 80000;
    int32_t max=xcx_native_enemy_spec_max_hp();
    if(!max)return INT32_MAX;
    int32_t floor=relaxed ? max/10 : (int32_t)((int64_t)max*3/4);
    return floor>0 ? floor : 1;
}
#endif
