/* Bounded, opt-in lifecycle evidence. No native calls or guest writes. */
#ifndef XCX_COOP_NATIVE_WORLD_OBSERVE_H
#define XCX_COOP_NATIVE_WORLD_OBSERVE_H
#include "cpu.h"
void xcx_native_world_observe_tick(Cpu *,uint64_t controller,unsigned role);
int xcx_native_world_request_observe(Cpu *);
int xcx_native_world_consume_observe(Cpu *);
int xcx_native_world_cleanup_observe(Cpu *);
int xcx_native_world_ready_observe(Cpu *);
int xcx_native_world_transition_a_observe(Cpu *);
int xcx_native_world_transition_b_observe(Cpu *);
#endif
