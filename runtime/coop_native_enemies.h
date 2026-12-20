#ifndef XCX_COOP_NATIVE_ENEMIES_H
#define XCX_COOP_NATIVE_ENEMIES_H
#include "cpu.h"
#include "coop_native_enemy_packet.h"
#include "coop_native_enemy_terminal_binding.h"
typedef struct XcxNativeEnemyWireSnapshot {
    uint64_t id;
    int32_t hp,max_hp;
    unsigned char initial[XCX_NATIVE_ENEMY_VALUES],current[XCX_NATIVE_ENEMY_VALUES];
} XcxNativeEnemyWireSnapshot;
int xcx_native_enemies_wire_snapshot(XcxNativeEnemyWireSnapshot *);
/* Default-off, one host-owned scripted enemy. No remote packet admission or HP writes. */
void xcx_native_enemies_register(void);
/* Relaxed admission: the identity of the last enemy a world reset retired on
   this host (0 if none). Acknowledgements still in flight for it stay ours. */
uint64_t xcx_native_enemies_retired_id(void);
/* V181: read-only battle-state probe of both humans (logs on change). */
void xcx_native_battle_probe(unsigned role);
/* V202 diagnostic: AI owner of the nearest shared enemy/copy, logged on change. */
void xcx_native_ai_watch(unsigned role,uint32_t handle);
uint32_t xcx_native_enemies_nearest_handle(void);
/* Milestone 2: 1 for a shared natural enemy of this host that died (recent 16). */
/* V272: slots that hold a shared enemy, fresh or not. */
unsigned xcx_native_enemies_shared_present(void);
int xcx_native_enemies_natural_dead_id(uint64_t id);
unsigned xcx_native_enemies_natural_dead_ids(uint64_t *ids,unsigned capacity);
/* V166: the host's original removal of a dead natural enemy was framed
   outbound (sequence), and the guest acknowledged it. */
void xcx_native_enemies_natural_removal_sent(uint64_t id,uint16_t sequence);
void xcx_native_enemies_natural_removal_acknowledged(uint64_t id,uint16_t sequence);
/* Keep the controller and local player alive until this returns quiet on close. */
int xcx_native_enemies_controller(Cpu *,uint64_t controller,unsigned role,int ready,int closing);
void xcx_native_enemies_actor(Cpu *,uint64_t actor,float dt);
/* Living+spawn host diagnostics at original entries; always continue native code. */
int xcx_native_enemies_retire_observe(Cpu *);
int xcx_native_enemies_unregister_observe(Cpu *);
int xcx_native_enemies_fade_observe(Cpu *);
/* Post4c3a8 result only, before original cached-result store at4bd1c. */
int xcx_native_enemies_release_observe(Cpu *);
/* Complete the native party relationship for the two owned human players. */
int xcx_native_enemies_engagement(Cpu *);
/* Milestone 1 step 3: natural placement spawns. natural_spawn (at the
   f_384c60 entry from the placement path): 0 unchanged, 1 share (set the
   network argument), 2 turn away (null actor). natural_created (after the
   placement initialized its enemy): queue a shared actor for adoption. */
int xcx_native_enemies_natural_spawn(Cpu *);
/* The guest is in a session (its own placements are turned away) or not (they are the game's own). */
void xcx_native_enemies_guest_joined(int joined);
int xcx_native_enemies_guest_in_session(void);
int xcx_native_enemies_natural_created(Cpu *);
/* The table of local placements is carried across session_state's restore (see the definitions):
   take before it, put after it. */
void *xcx_native_enemies_placements_take(void);
void xcx_native_enemies_placements_put(void *taken);
/* At the entry of f_fcc90: the local path's data id and scale (late join). */
int xcx_native_enemies_natural_create(Cpu *);
/* Natural enemies the host refused to adopt and retired natively. */
unsigned xcx_native_enemies_rejected_ids(uint64_t *ids,unsigned capacity);
/* At the entry of the placement pop-in guard 37f104: 1 (returns 0, allowed)
   only for the placement the host is retrying itself. */
int xcx_native_enemies_natural_pop_check(Cpu *);
#endif
