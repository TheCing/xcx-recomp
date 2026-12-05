/* V284: a player who is not in the shared world (the BLADE Barracks: area
   class 2, where the session's gameplay() is false and nothing is published)
   tells the other game so with the original's own object state.

   Original, read in the code: a network object carries a state word (+0x64,
   in the state block +0x70). The owner sets it through the online interface
   (+0x78 = 0x447610(interface, type, object pair, state), which marks the
   block changed). The receiving game's object update posts event 0x4a with
   the state as selector when it differs from the last posted one (player
   0x43e244..0x43e358, Skell 0x437c1c..0x437d30). Selector 2 retires the actor
   the object holds (player executor 0x46146c at 0x4614cc, Skell executor
   0x4617ec at 0x461844, both through 0x45f660 -> 0x1ef7e0); selector 1 builds
   it. The original sets state 2 for the own player and Skell in 0x130340
   (0x130444, 0x1304a8).

   A mission never has two players in different maps, so nothing sets the
   state there. The adapter sets 2 once the own game has settled in the
   interior and the state the object had before once gameplay is live again.
   Everything the other game then does is the original's. */
#ifndef XCX_COOP_NATIVE_PRESENCE_H
#define XCX_COOP_NATIVE_PRESENCE_H

enum { XCX_NATIVE_PRESENCE_GONE_STATE = 2 };
enum XcxNativePresenceStep {
    XCX_NATIVE_PRESENCE_KEEP = 0,
    XCX_NATIVE_PRESENCE_LEAVE = 1,   /* set state 2 on the own objects */
    XCX_NATIVE_PRESENCE_RETURN = 2   /* set the state they had before */
};
/* Pure. away: state 2 is set at present; ready: the session's gameplay is
   live; interior: the own game has settled in the interior area class. While
   neither holds (a transition, a loading screen) nothing changes. */
static inline int xcx_native_presence_step(int away,int ready,int interior) {
    if(ready)return away?XCX_NATIVE_PRESENCE_RETURN:XCX_NATIVE_PRESENCE_KEEP;
    return interior && !away?XCX_NATIVE_PRESENCE_LEAVE:XCX_NATIVE_PRESENCE_KEEP;
}
/* Pure: 0 when the owner's replicated state says its actor is gone. The
   receiver's request for the Skell's creation event after a world reset
   (V219) waits for it: the original would retire that Skell at once. */
static inline int xcx_native_presence_shown(unsigned state) {return state!=XCX_NATIVE_PRESENCE_GONE_STATE;}
#endif
