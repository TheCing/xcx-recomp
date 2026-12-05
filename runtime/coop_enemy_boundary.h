/* Original read-only probe for the exact-build generic actor preparation hook. */
#ifndef XCX_COOP_ENEMY_BOUNDARY_H
#define XCX_COOP_ENEMY_BOUNDARY_H

#include <stdint.h>

/* Call only at the already exact-image-checked main+0x1edd94 hook, before its
   party-only filter. Pass the synchronized guest SP, FP, current LR and TLS
   scalars from that hook. No Cpu, native dispatch, memory write or networking API.
   Requires COOP_ENEMY_BOUNDARY=1 and mode probe/host/client. Disabled calls do
   not read guest memory, clock or thread identity, or produce output.

   The current slot-zero inner/master alone advances an independent area gate.
   A selected one-member enemy callback requires a positive dt, a master update
   no older than 250ms, unchanged current party/selection/generations, a fresh
   coherent area matching the settled outdoor gate, and exact observer guards.
   Enemy callbacks only check a copy of the gate; they cannot settle it.

   Work/output are bounded: <=32 identity scans total, >=1000ms apart; <=8 rows
   per binding and <=48 rows total, >=1000ms apart. Every emitted row uses a
   successful identity scan on that callback. Up to16 additional scope/rejection
   notices explain missing selection or guards without claiming valid evidence.
   State contention drops the
   observation and invalidates freshness on the next owned callback. Each valid
   row samples concrete movement/child routes, the handle-bank release callback,
   pending-cleanup byte, HP counter and master-getter initialization byte. These
   fields are repeated with the existing coherent-row checks. A bounded stack
   line follows at most 16 FP records within 64KiB above SP, with 8-byte FP alignment
   (this exact image uses FP=SP+8) and 16-byte SP alignment. It stops on non-main
   return addresses, invalid links, changed/unreadable records or its cap, and
   reports the stop reason. TLS is a scalar tag, not a verified thread ID.
   Current LR is not the saved caller return. Absence of observed races proves
   neither native serialization nor lifetime. All owner,
   callback and threshold values are diagnostic candidates, not permission to
   mutate, proof of exclusive thread ownership, or a loaded-world identity. */
void rt_coop_enemy_boundary_tick(uint64_t actor, float dt, uint64_t sp, uint64_t fp,
                               uint64_t lr, uint64_t guest_tls);

#endif
