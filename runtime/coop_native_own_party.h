/* V463: the guest's own party list survives a party change it makes while connected.

   Found by play (campaign QA 2026-11-29, Chapter 1, Lin; docs/campaign-qa-playthrough.md F9). The story opens
   the Active Members screen on each game and demands that Lin is added. The guest added Lin. Its next save then
   held the party Vale, (empty), Lin, (empty): Elma was gone from the guest's own save. Loaded again, that game
   has no follower in the second slot, never reports "offline party ready", and the two players cannot start
   co-op again until the guest repairs its party by hand.

   The original: a game's party list is in its save data (save +0x1b5dc, four entries of 8 bytes; 0x34c570
   rebuilds the four party records from it at load). The Active Members screen writes that list from the four
   live party records when it is left. In the original no party record is ever another game's member while that
   screen is open (in a mission the main menu's party entries do not exist), so every record is this game's own.

   Here, while connected, the guest's live records for the host's members are network copies (record mode 0x20:
   the host's companions and the host's character). The original screen writes "nobody" for such a slot, which
   deletes the member this game had there before the session (user directive 2026-11-24: the guest's own party
   stays in its save and is restored when it leaves).

   The adapter (guest only, while connected): it remembers the guest's own list as it was before the session and
   after every change. When the list changes, each slot whose live record was a network copy at the update before the change gets its remembered
   entry back, unless the same entry now stands in another slot (the player moved that member). Every other slot
   keeps what the original wrote. Nothing is taken from the host; no other save data is touched.
   native_own_party = original leaves the list as the original writes it.

   The helper is pure, for tests/coop_native_own_party_check.c. */
#ifndef XCX_COOP_NATIVE_OWN_PARTY_H
#define XCX_COOP_NATIVE_OWN_PARTY_H
#include <stdint.h>
#include <string.h>

enum { XCX_OWN_PARTY_SLOTS=4, XCX_OWN_PARTY_ENTRY=8, XCX_OWN_PARTY_BYTES=XCX_OWN_PARTY_SLOTS*XCX_OWN_PARTY_ENTRY };

/* list: the list as the original has just written it; kept: the guest's own list as remembered; network[i]: 1
   when slot i's live party record is a network copy. Writes the merged list to out and returns the number of
   slots that got their remembered entry back. Slot 0 is this game's own player and is never changed. */
static inline unsigned xcx_native_own_party_merge(const unsigned char list[XCX_OWN_PARTY_BYTES],const unsigned char kept[XCX_OWN_PARTY_BYTES],
                                                  const int network[XCX_OWN_PARTY_SLOTS],unsigned char out[XCX_OWN_PARTY_BYTES]) {
    unsigned restored=0;
    memcpy(out,list,XCX_OWN_PARTY_BYTES);
    for(unsigned i=1;i<XCX_OWN_PARTY_SLOTS;i++) {
        const unsigned char *mine=kept+i*XCX_OWN_PARTY_ENTRY;
        if(!network[i] || !memcmp(out+i*XCX_OWN_PARTY_ENTRY,mine,XCX_OWN_PARTY_ENTRY))continue;
        int elsewhere=0;
        for(unsigned k=0;k<XCX_OWN_PARTY_SLOTS;k++)
            if(k!=i && !memcmp(out+k*XCX_OWN_PARTY_ENTRY,mine,XCX_OWN_PARTY_ENTRY))elsewhere=1;
        if(elsewhere)continue;
        memcpy(out+i*XCX_OWN_PARTY_ENTRY,mine,XCX_OWN_PARTY_ENTRY);restored++;
    }
    return restored;
}

#ifndef XCX_NATIVE_OWN_PARTY_PURE
/* Once per session update on both games (coop_native_world_follow.c); connected = the session is attached. */
void xcx_native_own_party_tick(unsigned role,int connected);
#endif
#endif
