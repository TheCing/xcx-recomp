#ifndef XCX_COOP_ENCOUNTER_RUNTIME_H
#define XCX_COOP_ENCOUNTER_RUNTIME_H
#include <stdint.h>
#include "cpu.h"

/* Opt-in, read-only FN112 encounter experiment. Called by the checked actor
   preparation hook; no guest functions, writes, HP updates or input injection. */
void rt_coop_encounter_tick(uint64_t actor, float dt);
/* Separate, default-off mesgen-v1 experiment. Only the matched enemy's own
   checked preparation callback may consume a previously validated proposal.
   Call before the read-only master tick; an absent ticket performs no reads. */
void rt_coop_encounter_native_tick(Cpu *cpu, uint64_t actor, float dt);
#endif
