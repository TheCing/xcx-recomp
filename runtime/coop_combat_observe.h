/* Default-off capture of one ordinary native damage job before queue transfer. */
#ifndef XCX_COOP_COMBAT_OBSERVE_H
#define XCX_COOP_COMBAT_OBSERVE_H
#include <stdint.h>
/* Existing checked master-preparation callback establishes a short same-thread
   area/party lease. These functions never dispatch native code or write guest
   memory. The factory callback borrows scalar addresses only, never Cpu. */
void rt_coop_combat_observe_tick(uint64_t actor,float dt);
void rt_coop_combat_observe_job(uint64_t manager,uint64_t job,uint64_t sp,uint64_t fp);
#endif
