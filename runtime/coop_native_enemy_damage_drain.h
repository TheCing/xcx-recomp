#ifndef XCX_COOP_NATIVE_ENEMY_DAMAGE_DRAIN_H
#define XCX_COOP_NATIVE_ENEMY_DAMAGE_DRAIN_H
#include "cpu.h"
/* Unregistered peer2 original-pool handoff. The caller must retire its native
   session on -1. Zero leaves the source for the original mode-off discard;
   it is not a reliable retry or permission to send a partial record. */
int rt_native_enemy_damage_drain(Cpu *,uint64_t controller);
#endif
