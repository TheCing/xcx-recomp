#ifndef XCX_COOP_NATIVE_ENEMY_DAMAGE_OBSERVE_H
#define XCX_COOP_NATIVE_ENEMY_DAMAGE_OBSERVE_H
#include "cpu.h"
/* Native456b78 entry. Bounded exact enemy-to-guest publication observation;
   always zero, with no authority, native calls or game-state writes. */
int xcx_native_enemy_damage_publish_observe(Cpu *);
#endif
