#ifndef XCX_COOP_NATIVE_ENEMY_ATTACK_OBSERVE_H
#define XCX_COOP_NATIVE_ENEMY_ATTACK_OBSERVE_H
#include "coop_native_combat_runtime.h"
/* Read-only boundaries inside the original script request and reserve path. */
int xcx_native_enemy_attack_request_observe(Cpu *);
int xcx_native_enemy_attack_reserve_observe(Cpu *);
#endif
