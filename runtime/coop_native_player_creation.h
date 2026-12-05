/* V285: when the adapter posts the teammate's creation event.

   Until V284 the creation waited for our own carrier parser to have read a
   whole player record (its baseline). Since V256 that parser only observes:
   a carrier it cannot read is passed on and the original reader builds the
   player object from it all the same. When the first whole record was such a
   carrier (three automated sessions, first record of 1230 bytes with two
   status rows), the baseline was never set, because the original sends the
   whole record once, and the session had no teammate for its whole length.

   The original has no such condition. Its player object update posts event
   0x4a with the object's state word (+0x64) as selector when that state
   differs from the last posted one (0x43e244..0x43e358); the state arrives
   through the original reader with the state block. The adapter posts that
   event itself only because the character goes into a borrowed party slot
   (coop_native_player_slot.c), so its condition is now the original's: the
   original's player object exists and carries a state.

   native_player_creation = parser in xcx.ini restores the earlier condition. */
#ifndef XCX_COOP_NATIVE_PLAYER_CREATION_H
#define XCX_COOP_NATIVE_PLAYER_CREATION_H

/* Pure. object_present: the original reader built the other player's object
   and the adapter holds it; object_state: its state word +0x64 (0 before the
   state block arrived); parser_baseline: our parser has read a whole record;
   from_parser: the earlier condition was asked for. */
static inline int xcx_native_player_creation_due(int object_present,unsigned object_state,int parser_baseline,int from_parser) {
    if(!object_present)return 0;
    return from_parser?parser_baseline!=0:object_state!=0;
}
#endif
