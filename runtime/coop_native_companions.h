/* The host's AI companions, shared with the other game (V307).

   Original (docs/native-party-architecture-20261124.md). A network player
   object (class 0x1c55b88, type 3) carries its party slot (+0x1d8, 0x43e4c0)
   and a character data block (0x43e708); the character actor that holds it
   (+0x1c8) feeds it, the object's update 0x43e140 publishes what changed, and
   on the receiving game the creation event 0x4a (type 3) builds an actor for
   the object in the object's party slot and enters the character with
   0x462c30(slot, data, 0) (party record mode 0x20). The original creates such
   an object for each game's own player only (0x16c218, with the avatar's data
   from 0x34a700); it never publishes an AI follower, because a mission's party
   holds humans only.

   Adapter boundary: the party slot and actors for the other game's objects.
   Host, for each party slot that holds an AI follower (record mode bit 1):
     - one call of the original creation 0x446720 with that slot in the
       descriptor (the call the mission setup makes for the player);
     - one call of the original character data setter (interface +0xb0,
       0x449710, type 3) with the slot's own character block, the first 0x348
       bytes of its backing record, in place of the avatar's;
     - the attach of the object to the follower's actor
       (coop_native_player_binding.c, the same protocol as for the player);
     - the object's own update 0x43e140 once per session update, as for the
       player's object.
   The follower's AI, Arts, animation, damage and death stay the original's on
   the host; what the other game sees leaves through the original's publisher.

   Guest, for each further type-3 object of the host (an object whose slot as
   sent is not 0, the sender's own player being slot 0 in our sessions):
     - a party slot of this game chosen from the party table
       (coop_native_party_slot.h), a slot that holds nobody first, else one of
       this game's own companions, which is retired for the session and
       restored afterwards by coop_native_player_slot.c;
     - the object's slot set to it with the original setter 0x43e4c0 before the
       original posts its events;
     - the original creation event, once (0x445f80(interface, 0x4a, 3, 1, object)).

   native_companions = off in xcx.ini switches both sides off (V306 behaviour). */
#ifndef XCX_COOP_NATIVE_COMPANIONS_H
#define XCX_COOP_NATIVE_COMPANIONS_H
#include "cpu.h"
#include <stdint.h>

/* Pure decisions (tests/coop_native_companions_check.c). */
/* Host: a slot's member is published when it is a follower, its actor exists
   and the slot is not the one the other game's player holds here. */
static inline int xcx_native_companion_published(unsigned slot,unsigned remote_slot,unsigned mode,int actor_present) {
    return slot>=1 && slot<=3 && slot!=remote_slot && (mode&2u) && !(mode&1u) && !(mode&0x20u) && actor_present;
}
/* Guest: a received type-3 object is a companion of the other game when it is
   that peer's, is not the object of that game's player, and either is already
   known here or still carries a sender slot other than 0. */
static inline int xcx_native_companion_received(int from_other_peer,int is_remote_player,int known,int slot_as_read) {
    return from_other_peer && !is_remote_player && (known || (slot_as_read>=1 && slot_as_read<=3));
}

/* Host: called from the local player's publication, same owner and tick. */
void xcx_native_companions_publish(Cpu *c,uint64_t online_interface,unsigned role);
/* Host: called from the per-actor hook (the follower's own update). */
void xcx_native_companions_actor(Cpu *c,uint64_t actor,float dt);
/* Guest: called from the player object's post-read hook before the remote
   player's identity terms. Returns 1 when the object is a companion's and has
   been handled (the caller then returns without its own checks). */
int xcx_native_companions_post_read(Cpu *c,uint64_t object,uint64_t remote_player_id,unsigned other_peer,unsigned remote_player_slot);
/* Guest: called from the remote player flow's tick with the same owner; the
   other game's player must hold its slot (reserved) before a companion's is
   taken. capacity_ok is the flow's command capacity answer for one creation. */
void xcx_native_companions_tick(Cpu *c,uint64_t controller,uint64_t online_interface,uint32_t master_handle,
                                int player_slot_reserved,unsigned remote_player_slot,int capacity_ok,unsigned world_rebinds,
                                int player_ready,int host_party_join);
/* Guest: this game's party slot for the other game's companion that stands in
   that game's slot `sender_slot`; 0 when there is none (yet). The companion's
   Skell object carries the same sender slot (coop_native_skell.c). */
unsigned xcx_native_companions_local_slot(int sender_slot);
/* Host: the network ids of the follower objects and follower Skell objects
   this game published; returns how many were written (at most max). */
unsigned xcx_native_companions_source_ids(uint64_t *out,unsigned max);
/* Host: whether this network id is the object of one of this game's followers (the character, not its Skell). */
int xcx_native_companions_is_follower_character(uint64_t id);
int xcx_native_companions_is_follower_skell(uint64_t id);
/* The slots this game holds for the other game's companions, as a bit mask. */
unsigned xcx_native_companions_slots(void);
unsigned xcx_native_companions_reserved_slots(void);
/* V364: the party slot whose member 0xf17b8 is asking about, from the return
   address (offset in main) of its call of 0x1f8254; -1 for every other caller. */
static inline int xcx_native_member_free_slot(uint64_t return_offset) {
    return return_offset==0xf180c?0:return_offset==0xf1858?1:return_offset==0xf18a4?2:return_offset==0xf18f0?3:-1;
}
/* V364: whether the host answers "free" for that member in place of the
   original: only on the host (role 1), only for a slot other than its own
   player's, and only while the slot's record mode is 0x20, the other
   player's character. Companions, the host's own character, an unreadable
   record, the guest's game and native_active_members = original all leave
   the original's answer. */
static inline int xcx_native_member_free_answered(int slot,unsigned role,int setting_on,int readable,unsigned mode) {
    return setting_on && role==1 && slot>=1 && slot<=3 && readable && mode==0x20;
}
/* V362: entry hook of the original 0x1f8254; answers only 0xf17b8's question about the other player's character, on the host. */
int xcx_native_companions_member_free(Cpu *c);
/* V374 experiment: entry hook of the original 0x43e670 (a player object's movement input setter). */
int xcx_native_companions_follower_input(Cpu *c);
/* V430: the behaviour tasks' movement call 0x1ee8ec for the copy of the other game's follower. */
int xcx_native_companions_behaviour_move(Cpu *c);
int xcx_native_companions_skell_event(Cpu *c);   /* V448, read-only */
int xcx_native_companions_skell_local_event(Cpu *c);   /* V451 */
int xcx_native_companions_copy_target(Cpu *c);   /* V454 */
/* Entry hook of the original 0x248b30 (an action object's request post): leaves out a post into a full request list. */
int xcx_native_companions_request_guard(Cpu *c);
#endif
