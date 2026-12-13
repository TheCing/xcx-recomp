// Host check of runtime/party_slots.c (party entries held by a co-op add-on): holding sets of entries, replacing and
// releasing them, the order listeners hear the changes in, refused masks, the listener limit, and the reset at the
// title. Run by tests/party_slots_test.py. No game files.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "../runtime/party_slots.c"

static char last_log[512];
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(last_log, sizeof last_log, fmt, ap);
    va_end(ap);
}

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s (log: %s)\n", __FILE__, __LINE__, #c, last_log); fails++; } } while (0)

// Every announcement in order, as slot * 2 + reserved, and whether the set already showed it when told.
static int said[32], said_n, matched = 1;
static void listener(int slot, int reserved) {
    if (said_n < 32) said[said_n++] = slot * 2 + reserved;
    if (party_slot_reserved(slot) != reserved) matched = 0;   // the set is updated before anyone hears of it
}
static int second;
static void listener2(int slot, int reserved) { (void)slot, (void)reserved, second++; }
static void clear(void) { said_n = 0, second = 0, matched = 1; }
static int heard(const int *want, int n) {
    if (said_n != n) return 0;
    for (int i = 0; i < n; i++)
        if (said[i] != want[i]) return 0;
    return 1;
}
#define HEARD(...) heard((const int[]){__VA_ARGS__}, (int)(sizeof((const int[]){__VA_ARGS__}) / sizeof(int)))

int main(void) {
    CHECK(party_slot_listen(listener) && party_slot_listen(listener2) && !party_slot_listen(NULL));

    // Nothing is held to begin with; a bit above 3 is refused and changes nothing.
    CHECK(party_slots_reserved() == 0 && !party_slot_reserved(0) && !party_slot_reserved(-1) && !party_slot_reserved(4));
    clear();
    CHECK(!party_slot_hold(0x10) && !party_slot_hold(0x1e) && party_slots_reserved() == 0 && said_n == 0);
    CHECK(strstr(last_log, "refused"));

    // One entry (0x8), two (0xC), three (0xE): exactly those, each announced once as it joins, lowest first.
    clear();
    CHECK(party_slot_hold(0x8) && party_slots_reserved() == 0x8 && HEARD(3 * 2 + 1));
    for (int s = 0; s < PARTY_SLOTS; s++) CHECK(party_slot_reserved(s) == (s == 3));
    clear();
    CHECK(party_slot_hold(0xC) && party_slots_reserved() == 0xC && HEARD(2 * 2 + 1));
    clear();
    CHECK(party_slot_hold(0xE) && party_slots_reserved() == 0xE && HEARD(1 * 2 + 1) && matched && second == 1);
    // The same set again tells nobody.
    clear();
    CHECK(party_slot_hold(0xE) && said_n == 0);

    // Replacing 0xE by 0x8: entries 1 and 2 leave (0, lowest first); 3 is in both and not announced.
    clear();
    CHECK(party_slot_hold(0x8) && party_slots_reserved() == 0x8 && HEARD(1 * 2 + 0, 2 * 2 + 0) && matched);
    // Replacing 0x8 by 0x3: entry 3 leaves first, then 0 and 1 join; entry 0 may be held too.
    clear();
    CHECK(party_slot_hold(0x3) && party_slots_reserved() == 0x3 && HEARD(3 * 2 + 0, 0 * 2 + 1, 1 * 2 + 1) && matched);

    // Release frees every held entry; with nothing held it tells nobody.
    clear();
    party_slot_release();
    CHECK(party_slots_reserved() == 0 && HEARD(0 * 2 + 0, 1 * 2 + 0));
    clear();
    party_slot_release();
    CHECK(said_n == 0);

    // The title releases every entry and tells the listeners; with nothing held it does nothing.
    party_slot_hold(0xE);
    clear();
    party_slots_reset();
    CHECK(party_slots_reserved() == 0 && HEARD(1 * 2 + 0, 2 * 2 + 0, 3 * 2 + 0) && strstr(last_log, "title"));
    clear();
    party_slots_reset();
    CHECK(said_n == 0);

    // Room for four listeners; a fifth is refused, and its caller is told.
    CHECK(party_slot_listen(listener2) && party_slot_listen(listener2) && !party_slot_listen(listener2));

    printf("%s: %d failed\n", fails ? "FAIL" : "ok", fails);
    return fails != 0;
}
