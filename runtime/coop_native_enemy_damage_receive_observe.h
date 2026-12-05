#ifndef XCX_COOP_NATIVE_ENEMY_DAMAGE_RECEIVE_OBSERVE_H
#define XCX_COOP_NATIVE_ENEMY_DAMAGE_RECEIVE_OBSERVE_H
#include "cpu.h"
#include <stdint.h>
/* Diagnostic only. Existing factory hook supplies its real spilled arguments.
   The owner-thread tick separately observes later HP; it does not attribute a
   later HP delta to one queued job or authorize/consume any network record. */
void rt_native_enemy_damage_observe_job(uint64_t manager,uint64_t job,uint64_t sp,uint64_t fp);
void rt_native_enemy_damage_observe_tick(Cpu *);
#endif
