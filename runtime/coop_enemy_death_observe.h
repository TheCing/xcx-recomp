#ifndef XCX_COOP_ENEMY_DEATH_OBSERVE_H
#define XCX_COOP_ENEMY_DEATH_OBSERVE_H
#include <stdint.h>

/* Read-only normal-death experiment at the existing main+1edd94 prebattle
   hook. Requires COOP_ENEMY_DEATH_OBSERVE=1 and mode probe/host/client.
   Disabled callbacks do not read guest memory, time or thread identity.
   No Cpu, game dispatch, guest writes, input or network interface exists here.

   The current master settles an independent area gate. One selected living
   Mesgen (bank2 ordinal147/data2139/level28/max106381) is pinned by a complete
   identity scan on that enemy's own callback. Only the same generation and
   actor/battle/kind1 binding is subsequently sampled, including HP zero and
   native cleanup flags. Target selection changes are recorded, not followed.
   Changed master/party/area/binding, failed coherent reads or contention stop
   the stream permanently after pinning; no replacement is acquired.

   At most 1024 rows and 15 minutes after pinning. Critical death state is
   emitted immediately; HP/general queue health is emitted every 2000ms.
   Optional progression snapshots occur at binding, dead flag and termination.
   Effect0x56/0xbc records are double-read only for an emitted health/critical
   row; unreadable, changed, nonfinite or stale results are explicitly invalid.
   Their host float sums are diagnostic, not native-effect emulation.
   A prebattle
   snapshot can miss events enqueued and consumed between callbacks. Queue
   contents and flags are observations, not event receipts, completed death,
   kill attribution, progression or permission for a lethal HP operation. */
void rt_coop_enemy_death_observe_tick(uint64_t actor,float dt);
#endif
