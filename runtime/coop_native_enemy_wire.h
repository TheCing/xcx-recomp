/* One isolated host enemy with opt-in bounded living HP reductions. */
#ifndef XCX_COOP_NATIVE_ENEMY_WIRE_H
#define XCX_COOP_NATIVE_ENEMY_WIRE_H
#include "cpu.h"
#include "coop_native_joint_packet.h"
#include "coop_native_enemy_spec.h"
int xcx_native_enemy_wire_enabled(void);
/* The current slot's shared enemy id (0 if none). */
uint64_t xcx_native_enemy_wire_id(void);
/* Forget the current slot's accepted enemy baseline (relaxed world rebind:
   the previous enemy object was unregistered by the native world reset). */
void xcx_native_enemy_wire_reset(void);
/* Milestone 1 step 2: the known shared enemy ids of all slots (host: each
   slot's own enemy; guest: each accepted baseline), in slot order. */
unsigned xcx_native_enemy_wire_ids(uint64_t ids[XCX_NATIVE_ENEMY_SLOTS]);
/* The slot of a shared enemy id, or -1. The guest assigns a free slot whose
   configured data id matches a new id's full record in the carrier. */
int xcx_native_enemy_wire_slot(uint64_t id,const XcxNativeJointPacket *);
/* Admission result of one carrier: one baseline per slot it names. */
typedef struct XcxNativeEnemyWireNext {
    uint64_t touched,records;                    /* slot masks, one bit per slot (64 slots, V270) */
    uint64_t id[XCX_NATIVE_ENEMY_SLOTS];
    XcxNativeEnemyBaseline slot[XCX_NATIVE_ENEMY_SLOTS];
} XcxNativeEnemyWireNext;
/* Before outbound admission, the owning flow must match each enemy record
   byte-for-byte to the pinned native TX queue. This module separately checks
   current owner/identity/HP and serialized spawn/value semantics.
   A validated constructor snapshot can establish a pending baseline; one
   strictly newer active snapshot rebases it without rewriting native bytes.
   Receiver actor creation must independently wait for complete active state.
   XCX_NATIVE_COMBAT=living permits reductions only after that full106381 HP
   baseline. Body HP stays at or above xcx_native_enemy_hp_floor() (80000 strict, 10000 relaxed) up to 106381 and never increases; three positive
   part HP values retain initial maxima and never increase. Outbound queued
   HP/parts must also be at least the corresponding newer live values.
   Native part identity, maxima and consumer effects remain separate guards.
   The default policy continues to require an undamaged enemy. */
int xcx_native_enemy_wire_admit(int outbound,uint64_t peer,const XcxNativeJointPacket *,XcxNativeEnemyWireNext *next);
/* Stable literal from the latest owner-thread admission attempt; no logging,
   native reads or mutation. Diagnostic only, never an authorization result. */
const char *xcx_native_enemy_wire_refusal(void);
/* V201: the last admission held a new host enemy until a guest slot takes it. */
int xcx_native_enemy_wire_holding_new(void);
int xcx_native_enemy_wire_commit(int outbound,const XcxNativeEnemyWireNext *);
/* Guest receive dispatch of every slot with records: phase 0 stages (all or
   none), phase 1 completes with the native dispatch outcome. */
int xcx_native_enemy_wire_dispatch(Cpu *,unsigned phase,int success,const XcxNativeEnemyWireNext *next);
#endif
