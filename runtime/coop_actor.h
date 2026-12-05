// Experimental adapter for the checked XCX DE 2.0.0 actor-update hook.
#pragma once
#include "cpu.h"

// Called on the original guest update thread during actor preparation, before
// the frame transform is copied. Locals are spilled first. Cpu is preserved.
void rt_coop_actor_tick(Cpu *c, uint64_t actor, float dt);

// Movement manager phase: after preparation/reset, before movement. Does not select a
// party master, camera or physical input source. Cpu is preserved.
void rt_coop_actor_pre_tick(Cpu *c, uint64_t actor, float dt);

// The checked native jump wrapper returned from publication. Edge 1 is start,
// 2 is release. Optional bounded capture is separate from diagnostic logging.
// No Cpu, input, guest calls or socket operations occur in this callback.
void rt_coop_actor_local_jump(uint64_t actor, int edge);
