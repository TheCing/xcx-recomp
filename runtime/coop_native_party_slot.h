/* Which party slot another game's character takes on this game (V288).

   The original gives every human of a session a party slot (the mission setup
   takes the local one from the session, 0xed6dc -> controller+0x92b8) and
   enters a received character with 0x462c30(slot, data, 0): mode 0x20 in the
   party record of that slot. In a mission the four slots hold humans only. In
   our shared open world the local party also holds AI companions (party
   record mode with bit 1, set by the party add 0x34c2a0), so a received
   character needs a slot of this game's party.

   Builds up to V287 always took slot index 1 and retired the companion
   there. A human should take a slot that holds nobody before it displaces a
   companion (user directive 2026-11-24), and later builds need a slot for
   every further received character (a host's companion, a third and fourth
   human). The choice is a pure function of the original party table:

     handle  party entry +0 of the slot (0x1df58d0 + 0xc + 0x14*slot)
     mode    party record byte +0x12 (0 = no member)
     state   backing record byte +0x78 (0 = no member)
     skell   party entry +4

   Slot 0 is this game's own player and is never chosen. `taken` marks slots
   this adapter already holds for another received character.

   native_remote_slot = free in xcx.ini selects the new choice; without it the
   slot is index 1 as before, because until a host's companion is published a
   companion left standing would act on its own game only. */
#ifndef XCX_COOP_NATIVE_PARTY_SLOT_H
#define XCX_COOP_NATIVE_PARTY_SLOT_H
#include <stdint.h>

#define XCX_PARTY_SLOTS 4u
static inline int xcx_native_party_slot_empty(uint32_t handle,uint8_t mode,uint8_t state,uint32_t skell) {
    return !handle && !mode && !state && !skell;
}
/* Returns the slot index (1 to 3), or 0 when every slot other than the local
   player's is already held for a received character. */
static inline unsigned xcx_native_party_slot_choose(const uint32_t handle[XCX_PARTY_SLOTS],const uint8_t mode[XCX_PARTY_SLOTS],
        const uint8_t state[XCX_PARTY_SLOTS],const uint32_t skell[XCX_PARTY_SLOTS],unsigned taken,int prefer_free) {
    if(prefer_free)
        for(unsigned i=1;i<XCX_PARTY_SLOTS;i++)
            if(!(taken&(1u<<i)) && xcx_native_party_slot_empty(handle[i],mode[i],state[i],skell[i]))return i;
    /* No free slot: the first companion slot not yet held, lowest first (the
       slot of V287 and before when nothing is held). */
    for(unsigned i=1;i<XCX_PARTY_SLOTS;i++)if(!(taken&(1u<<i)))return i;
    return 0;
}
/* V375 (user 2026-11-25: if the other player takes a free slot, the 4th if
   possible): the highest slot that holds nobody and is not taken; when there
   is none, the ordinary choice above. */
static inline unsigned xcx_native_party_slot_choose_last(const uint32_t handle[XCX_PARTY_SLOTS],const uint8_t mode[XCX_PARTY_SLOTS],
        const uint8_t state[XCX_PARTY_SLOTS],const uint32_t skell[XCX_PARTY_SLOTS],unsigned taken) {
    for(unsigned i=XCX_PARTY_SLOTS-1;i>=1;i--)
        if(!(taken&(1u<<i)) && xcx_native_party_slot_empty(handle[i],mode[i],state[i],skell[i]))return i;
    return xcx_native_party_slot_choose(handle,mode,state,skell,taken,0);
}
/* Use the host object's slot even when the guest has an offline follower
   there. Only an already claimed network slot needs a local remapping. */
static inline unsigned xcx_native_companion_slot_choose(int sender_slot, unsigned taken,
        const uint32_t handle[XCX_PARTY_SLOTS], const uint8_t mode[XCX_PARTY_SLOTS],
        const uint8_t state[XCX_PARTY_SLOTS], const uint32_t skell[XCX_PARTY_SLOTS]) {
    if (sender_slot > 0 && sender_slot < (int)XCX_PARTY_SLOTS && !(taken & (1u << sender_slot)))
        return (unsigned)sender_slot;
    return xcx_native_party_slot_choose(handle,mode,state,skell,taken,1);
}
#endif
