/* An AI follower's models while a session is ready (V305).

   The original's party model code asks "is an online session ready"
   (0x45e710(0x46014c())) in three functions that take a party slot:

     0xc3b54(out, slot)  the name of the slot's character model
     0xc3fbc(out, slot)  the name of the slot's Skell model
     0xc5af0(.., slot)   the slot member's NPC form (its description is built
                         by 0x32a8a8 at 0xc5d5c with a heap id; a cutscene's
                         stand-in for the member is built from it)

   With a session ready the first two answer by the slot's party record mode
   (0x33ea54, record +0x12): bit 0, this game's own player: "myPc" / "myDoll";
   bit 5 (0x20), a human of another game: "netpc%06d" / "netdl%06d"; anything
   else: "neterrpc%06d" / "neterrdl%06d". The third returns at once. A mission's
   party holds humans only (the mission setup 0x16c000 enters every member with
   0x462c30: mode 5 or 0x20), so a follower in a session is an error case to the
   original, and it never prepares a follower's NPC form there.

   Our shared open world keeps the host's AI companions (mode bit 1, given by
   the party add 0x34c2a0) in the party while a session is ready. Automated
   runs of V288 to V301: at a cutscene's start the stand-in the original builds
   for the companion asks for its animation set with heap id 0 instead of the
   id the set was loaded with, and the original allocator reads a null heap.
   With the host's game alone and no session the same scene works.

   The adapter therefore answers "no session" to these three callers when,
   and only when, the slot they ask about holds a follower: the original then
   takes its ordinary, offline path for that member ("npcpc%06d" / "npcdl%06d"
   by character, the NPC form prepared). The local player and humans of other
   games keep the original's session answer; nothing else asks through here.

   native_follower_models = session in xcx.ini restores the original's session
   answer for followers (the behaviour of V304 and before). */
#ifndef XCX_COOP_NATIVE_FOLLOWER_MODELS_H
#define XCX_COOP_NATIVE_FOLLOWER_MODELS_H
#include <stdint.h>

/* The callers' return addresses (offsets in main) and the register that holds
   the party slot at the call: 0 = not one of them. */
static inline int xcx_native_follower_models_site(uint64_t main_base,uint64_t lr,unsigned *slot_register) {
    uint64_t at=lr-main_base;
    if(at==UINT64_C(0xc3b70) || at==UINT64_C(0xc3fd8)){*slot_register=19;return at==UINT64_C(0xc3b70)?1:2;}
    if(at==UINT64_C(0xc5b20)){*slot_register=21;return 3;}
    return 0;
}
/* A follower: party record mode with bit 1 and without the local player's
   bit 0 and the network human's bit 5. */
static inline int xcx_native_follower_mode(unsigned mode) {
    return (mode&2u) && !(mode&1u) && !(mode&0x20u);
}
static inline int xcx_native_follower_models_offline(int site,unsigned slot,int mode_readable,unsigned mode,int from_session) {
    return site && slot>=1 && slot<=3 && mode_readable && !from_session && xcx_native_follower_mode(mode);
}
#endif
