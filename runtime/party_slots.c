// Party entries held by a co-op add-on (docs/sim-online/coop.md "Held party entries").
//
// The game's party is four 8-byte entries at game data +0x1b5dc. A held entry belongs to the add-on whose session is
// on: no other code of ours puts a member there or writes it to the save's party list while it is held (keeping the
// game's own party changes off it is the holder's job). Which entries to hold, and who stands in each, is the add-on's
// choice; this layer doesn't know which entry is the local player, how many players a room has, or what an entry shows.
//   party_slot_hold(mask)    hold exactly the entries in mask (bits 0-3); a later call replaces the whole set. Before
//                            it returns, every listener hears each entry that left the set (0, lowest first), then
//                            each entry that joined it (1); entries in both sets are not announced. Holding claims an
//                            entry, it doesn't empty it: a listener that had put someone there takes them back when
//                            it hears 1. Listeners run on the thread that changed the set (for the release at the
//                            title, the one that reads the controller); one change and its calls finish before the
//                            next change starts, so they hear the changes in order. A listener must not hold or
//                            release entries itself.
//   party_slot_release()     no entry held (the session ended); listeners hear 0 for each.
//   party_slot_reserved(s)   entry s is held (a save write must skip it).
// Held entries end with the world: the first controller read after the game goes back to the title releases them all
// (the next save brings its own party; sim_online.c sim_online_poll). Entries held from then on stay held into the
// next world.
//
// Nothing here reads or writes game memory.
#include "host.h"
#include <stdint.h>

enum { LISTENERS_MAX = 4 };

static unsigned held_mask;   // bit s for each held entry s (0..PARTY_SLOTS-1)
static void (*listeners[LISTENERS_MAX])(int slot, int reserved);
static int listener_count;
static char lock;     // the listener list
static char change;   // one change of the held set and its listener calls at a time

static void take_lock(char *l) { while (__atomic_test_and_set(l, __ATOMIC_ACQUIRE)) {} }
static void give_lock(char *l) { __atomic_clear(l, __ATOMIC_RELEASE); }

static void tell(unsigned changed, int reserved) {
    int n = __atomic_load_n(&listener_count, __ATOMIC_ACQUIRE);
    for (int s = 0; s < PARTY_SLOTS; s++)
        if (changed & 1u << s)
            for (int i = 0; i < n; i++) listeners[i](s, reserved);
}

int party_slot_listen(void (*fn)(int slot, int reserved)) {
    if (!fn) return 0;
    take_lock(&lock);
    int ok = listener_count < LISTENERS_MAX;
    if (ok) {
        listeners[listener_count] = fn;
        __atomic_store_n(&listener_count, listener_count + 1, __ATOMIC_RELEASE);
    }
    give_lock(&lock);
    if (!ok) rt_log("party: no room for another listener (%d at most)", LISTENERS_MAX);
    return ok;
}

// Replace the held set with now: the entries that left are told first, then the ones that joined.
static void set_held(unsigned now, const char *why) {
    take_lock(&change);
    unsigned was = held_mask;
    __atomic_store_n(&held_mask, now, __ATOMIC_RELEASE);
    if (now != was) rt_log("party: entries held 0x%x (were 0x%x; %s)", now, was, why);
    tell(was & ~now, 0);
    tell(now & ~was, 1);
    give_lock(&change);
}

int party_slot_hold(unsigned mask) {
    if (mask >> PARTY_SLOTS) {
        rt_log("party: holding entries %#x refused (bits 0-%d only)", mask, PARTY_SLOTS - 1);
        return 0;
    }
    set_held(mask, "by the session's add-on");
    return 1;
}

void party_slot_release(void) { set_held(0, "released by the session's add-on"); }

int party_slot_reserved(int slot) { return slot >= 0 && slot < PARTY_SLOTS && (party_slots_reserved() & 1u << slot); }

unsigned party_slots_reserved(void) { return __atomic_load_n(&held_mask, __ATOMIC_ACQUIRE); }

void party_slots_reset(void) {
    if (party_slots_reserved()) set_held(0, "back at the title");
}
