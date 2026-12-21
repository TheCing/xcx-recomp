#ifndef XCX_COOP_NATIVE_ENEMY_RECEIVE_H
#define XCX_COOP_NATIVE_ENEMY_RECEIVE_H
#include "cpu.h"
#include "coop_native_enemy_packet.h"
#include "coop_native_enemy_terminal_binding.h"
/* Isolated guest receiver. The caller independently admits all wire values,
   exact ACK history and host identity before the dispatch bracket. */
void xcx_native_enemy_receive_register(void);
int xcx_native_enemy_receive_controller(Cpu *,uint64_t controller,unsigned role,int ready,int closing);
/* After a session, before the modules' state is put back: releases the references the close kept. */
void xcx_native_enemy_receive_release_kept(Cpu *);
void xcx_native_enemy_receive_actor(Cpu *,uint64_t actor,float dt);
int xcx_native_enemy_receive_prepare(uint64_t native_id,uint32_t *map);
/* Literal first failure from the most recent prepare call, or "none".
   A not-yet-initialized receiver preserves its last initialization failure. */
const char *xcx_native_enemy_receive_prepare_refusal(void);
/* Relaxed admission: the host enemy identity this guest retired after the
   host replaced it (0 if none). */
uint64_t xcx_native_enemy_receive_retired_id(void);
/* V193: every host enemy id this guest retired (up to XCX_NATIVE_RETIRED_IDS). */
unsigned xcx_native_enemy_receive_retired_ids(uint64_t *ids,unsigned capacity);
/* The host, with native_guest_enemies = share: whether a living copy of one of the guest's enemies (slots 48 to 63)
   with this data id stands within radius metres (ground plane) of a place. */
int xcx_native_enemy_receive_guest_copy_near(unsigned data,const float xyz[3],float radius);
/* V195: a ready copy of a host enemy with this data id, not bound before,
   nearest to xyz within 150 m (V198; 8 m in V195-V197); 0 if none. The guest's own placement spawn of a
   scripted quest enemy is answered with it (see coop_native_enemy_spawn_observe.c). */
uint64_t xcx_native_enemy_receive_bind_placement(uint16_t data,const float xyz[3]);
uint64_t xcx_native_enemy_receive_placement_copy(uint16_t data,const float xyz[3]);
/* V202 diagnostic: handle of the ready copy nearest the guest's player; 0 if none. */
uint32_t xcx_native_enemy_receive_nearest_handle(void);
/* V196 hook, entry of 0x384f70: skips the placement setup for a bound copy. */
int xcx_native_enemy_receive_placement_setup(Cpu *c);
/* Milestone 2: 1 when the host's removal of id may pass inbound. */
int xcx_native_enemy_receive_natural_removal(uint64_t id);
/* Milestone 2: natural enemies whose death this guest followed (recent 16). */
int xcx_native_enemy_receive_natural_dead_id(uint64_t id);
unsigned xcx_native_enemy_receive_natural_dead_ids(uint64_t *ids,unsigned capacity);
/* Milestone 1 step 2: the current slot's received (or dispatching) host enemy id, 0 if free. */
uint64_t xcx_native_enemy_receive_slot_id(void);
/* V182: the guest's own attack at this host enemy left through the combat
   drain; the copy's slot completes the native battle relationship once. */
void xcx_native_enemy_receive_engage(uint64_t id);
/* V266: the guest received the host's battle start record (event 0x14) of this host enemy; if the copy
   is not there or not ready yet, the same record is posted to it once it is (coop_native_enemy_receive.c). */
void xcx_native_enemy_receive_battle_start(uint64_t id,uint16_t movement,uint64_t parameter);
int xcx_native_enemy_receive_dispatch(Cpu *,uint64_t native_id,unsigned phase,int success,const XcxNativeEnemyBaseline *next);
int xcx_native_enemy_receive_post_read(Cpu *);
/* Entry guard for original1feaf0, before any remote HP/appendage consumption. */
int xcx_native_enemy_receive_component(Cpu *);
#endif
