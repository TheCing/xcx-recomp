#ifndef XCX_COOP_NATIVE_ENEMY_SPAWN_OBSERVE_H
#define XCX_COOP_NATIVE_ENEMY_SPAWN_OBSERVE_H
#include "cpu.h"
/* Milestone 1 step 3 (read-only): who creates enemy actors. Every type-5
   actor comes from the local creator 0fcc90 (directly, or via 0fd4b4 for a
   type-4-bound one); the scripted spawn 384c60 picks between them with its
   network argument. Enabled by native_spawn_observe = 1; never changes the
   call (returns 0). */
int xcx_native_enemy_spawn_observe(Cpu *);  /* entry of 384c60 */
int xcx_native_enemy_create_observe(Cpu *); /* entry of 0fcc90 */
/* Step 3: 384bcc in f_384aa0, after the placement initialized its enemy (x24). */
int xcx_native_enemy_natural_created(Cpu *);
/* 384bac in f_384aa0: the placement path's call to 384c60 returned (x0 its enemy or 0). */
int xcx_native_enemy_spawn_returned(Cpu *);
/* Step 3: entry of the placement pop-in guard 37f104. */
int xcx_native_enemy_natural_pop_check(Cpu *);
/* V265, read-only: a requested spawner's request (entry of 3835a4), its state at
   its per-frame update (entry of 383e40) and the removal of one of its enemies
   (entry of 382ba0). Each returns 0. */
int xcx_native_spawner_request_observe(Cpu *);
int xcx_native_spawner_update_observe(Cpu *);
int xcx_native_spawner_removal_observe(Cpu *);
/* V319 read-only (runs native-auto-v315..v318: the other player's Skell and
   its companion's Skell were both given the heap group Doll02 on the guest):
   entry of 0xb3c54(table, index), the original's getter of a Doll heap group
   (four groups Doll00..Doll03 created at 0x1e4e30). Logs the index, the
   callers and the party table. */
int xcx_native_doll_heap_observe(Cpu *);
int xcx_native_party_state_observe(Cpu *);
int xcx_native_anim_play_observe(Cpu *);
int xcx_native_agent_stop_observe(Cpu *);
int xcx_native_object_setter_observe(Cpu *);
int xcx_native_object_sampler_observe(Cpu *);
int xcx_native_object_update_observe(Cpu *);
int xcx_native_part_setter_a_observe(Cpu *);
int xcx_native_part_setter_b_observe(Cpu *);
int xcx_native_part_setter_c_observe(Cpu *);
int xcx_native_anim_event_observe(Cpu *);
int xcx_opening_construct(Cpu *);
int xcx_opening_replace(Cpu *);
int xcx_opening_destroy(Cpu *);
int xcx_opening_delete(Cpu *);
int xcx_opening_update(Cpu *);
int xcx_opening_wrapper_release(Cpu *);
#endif
