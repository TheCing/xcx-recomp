/* V209: the original multiplayer's Skell network object in the open world
   (docs/native-adapter-registry.md section 11).

   The original mission setup creates, right after each player's type-3
   object (online interface +0x218), that player's Skell object through
   interface +0x220 (0x446770 -> 0x443ae0, class vtable 0x1c553c8, type
   global 0x1d869ca) when the player has a Skell (0x16c23c..0x16c268). The
   open world has no mission setup, so the adapter supplies that one call with
   the same descriptor shape as our type-3 registration (two zero scalars,
   party slot 0 at +8, position +0x10, angles +0x20, +0x34 = 1) and then runs
   the object's own update (+0x40, 0x437af0) where it runs the player's.

   The receiver's original allocator builds the remote Skell object; its
   post-read (+0x50, 0x438580) posts creation event 0x4a for type 5 from the
   object's party slot. Like the remote player's object (slot normalization
   to 1 in the type-3 post-reader), the remote Skell object is mapped to party
   slot 1 there through its own setter 0x438378, before the original code
   posts the event. Everything else is the original code's. */
#ifndef XCX_COOP_NATIVE_SKELL_H
#define XCX_COOP_NATIVE_SKELL_H
#include "cpu.h"
#include <stdint.h>
#include <string.h>

/* Called by the players layer right after its own successful type-3
   publication update, under the same verified owner: registers the local
   Skell object once (when party slot 0 has a Skell actor), then runs its
   original update. role is the local peer (1 host, 2 guest). */
void xcx_native_skell_publish(Cpu *c,uint64_t online_interface,unsigned role);
/* V284 (coop_native_presence.h), called by the players layer under its
   ownership checks: sets the local Skell object's state through the original
   setter (leave: 2, else the state it had before); pair is guest memory for
   the object pair. Returns 0 when no local Skell object is registered. */
int xcx_native_skell_presence(Cpu *c,uint64_t online_interface,uint64_t pair,int leave);
/* 1 while the local Skell object's state block is marked changed. */
int xcx_native_skell_state_pending(void);
/* Every actor's update (coop_actor.c, with the players layer): attaches the
   local Skell object to the local Skell actor once (V212). */
void xcx_native_skell_actor(Cpu *c,uint64_t actor,float dt);
/* Hook at 0x438580 (Skell vtable +0x50). Always returns 0 (original runs). */
int xcx_native_skell_post_read(Cpu *c);
/* V260, pure: 1 when the owner's current Skell record (0x404 bytes, as
   0x34a830 fills it) differs from the copy the Skell object carries at
   object +0x218, in the parts the original setter 0x4380b8 copies: the 0x3d8
   bytes at +0x24 and the word at +0x3fc. */
static inline int xcx_native_skell_record_changed(const unsigned char *carried,const unsigned char *current) {
    return memcmp(carried+0x24,current+0x24,0x3d8) || memcmp(carried+0x3fc,current+0x3fc,4);
}
/* V283, pure: 1 when the two records differ in what the original receiver
   itself compares before it builds a Skell again (creation command 4,
   0x4618c0..0x461910): the three verdicts of its own comparison routines
   (0x461ad0 on +0x24, 0x461bc0 on +0x22c, 0x461cac on +0x364; 1 = equal), the
   byte at +0x3f4 and the frame word at +0x3f6. */
static inline int xcx_native_skell_appearance_changed(int parts_equal,int equipment_equal,int colours_equal,
                                                      const unsigned char *carried,const unsigned char *current) {
    return !parts_equal || !equipment_equal || !colours_equal || carried[0x3f4]!=current[0x3f4] ||
           memcmp(carried+0x3f6,current+0x3f6,2)!=0;
}
/* Pure: 1 when the two records differ in the Skell's wreck state, the byte at
   +0x3f9: 0 usable, 1 or 2 destroyed (written by 0x33e4c4 when the Skell is
   destroyed, together with the insurance count at +0x3f8). The original
   builds no Skell actor for a slot whose record has it set (0xf44a0 and
   0x12c150, both through the test 0x33e598), and the receiver's comparison
   above does not look at it. */
static inline int xcx_native_skell_wreck_state_changed(const unsigned char *carried,const unsigned char *current) {
    return carried[0x3f9]!=current[0x3f9];
}
/* V261: what the other game last reported about its own player (riding or on
   foot); the riding restore after a world reset follows it. */
void xcx_native_skell_teammate_riding(int riding);
/* V332: which of the other game's party slots 1 to 3 hold a member who rides (bit n = its slot n). */
void xcx_native_skell_teammate_riding_slots(unsigned mask);
int xcx_native_skell_teammate_place(float xyz[3]);   /* V456 */
int xcx_native_skell_own_place(float xyz[3]);        /* V456 */
void xcx_native_skell_event_record(uint64_t id,uint16_t event,uint16_t movement,uint64_t parameter);   /* V458 */
int xcx_native_skell_owner_slot_rides(int sender_slot);
int xcx_native_skell_creations_settled(Cpu *c);
int xcx_native_skell_slot_creation_settled(Cpu *c,unsigned slot);
/* Pure: 1 when the riding selector of party slot 1 is to be restored after a
   world reset: the other game reported that its player rides. Unknown or on
   foot restores nothing (the rebuilt party entry is on foot already). */
static inline int xcx_native_skell_restore_riding(int reported,int riding) {return reported && riding;}
/* V271: what the restore does with the other game's report (0 none yet, 1 on
   foot, 2 riding): wait for a report, drop the restore, or make it. */
enum { XCX_SKELL_RESTORE_WAIT=0, XCX_SKELL_RESTORE_DROP=1, XCX_SKELL_RESTORE_MAKE=2 };
static inline int xcx_native_skell_restore_verdict(unsigned report) {
    return !report?XCX_SKELL_RESTORE_WAIT:report==2?XCX_SKELL_RESTORE_MAKE:XCX_SKELL_RESTORE_DROP;
}
/* V218: the registered local Skell object's id, or 0. The original game
   publishes a driven Skell's own action records under this id. */
uint64_t xcx_native_skell_local_id(void);
#endif
