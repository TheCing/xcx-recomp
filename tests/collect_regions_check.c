// runtime/collect_regions.c on its own, for tests/collect_regions_test.py: the Collectopedia's page slots for mod
// regions, and the page entries and banner names added after the game's five. The game's functions the hooks call
// (the region name, the two vector pushes, the string free) and the banner sheet's cells are the test's, and record
// what they were given. No game files.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "../runtime/collect_regions.c"

static int fails, logs;
#define CHECK(x, ...) do { if (!(x)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

void rt_log(const char *fmt, ...) { (void)fmt; logs++; }
static int state_on = 1;
int mod_state_on(void) { return state_on; }

// runtime/collect_sheets.c's banner cell: -1 (no mod.json names a mod region) unless the test gives one.
static int banner_of[256];
int collect_sheets_banner_cell(uint32_t region) { return region < 256 && banner_of[region] ? banner_of[region] : -1; }

// What the hooks pushed: an entry's region (the name the name function wrote) and picture index, a banner name's
// region.
typedef struct { uint64_t vec; uint32_t region; uint64_t picture; } Push;
static Push pushed[32];
static int npushed, names, frees, others;

uint64_t rt_call(Cpu *c, uint64_t fn, int n, ...) {
    va_list ap;
    va_start(ap, n);
    uint64_t a[8] = {0};
    for (int i = 0; i < n && i < 8; i++) a[i] = va_arg(ap, uint64_t);
    va_end(ap);
    if (fn == RW_NAME) {   // the name string: the region in its first word
        names++;
        ST32(c->x[8], (uint32_t)a[0]);
    } else if ((fn == MENU_PUSH || fn == BANNER_PUSH) && npushed < 32) {
        int entry = fn == MENU_PUSH;
        uint64_t str = entry ? a[1] + 0x10 : a[1];
        pushed[npushed++] = (Push){a[0], LD32(str), entry ? LD64(a[1] + 0x40) : ~0ull};
        if (entry) CHECK(LD32(a[1] + 8) == 0xffffffffu && LD64(a[1]) == 0, "the entry's head is the game's");
    } else if (fn == STR_FREE) {
        frees++;
    } else {
        others++;
    }
    c->x[0] = 0x5a5a;   // the guest's functions leave registers changed
    c->x[8] = 0x5a5a;
    return c->x[0];
}

static uint64_t stack[256];
static Cpu fresh(void) {
    Cpu c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < 31; i++) c.x[i] = 0x1000u + (uint64_t)i;
    c.sp = (uint64_t)(uintptr_t)(stack + 256);
    return c;
}

static int same_regs(const Cpu *a, const Cpu *b) { return !memcmp(a->x, b->x, sizeof a->x) && a->sp == b->sp; }

// A page list build: its entry, then one read per collectible row of the zones given.
static void build(const uint32_t *zones, int n, uint64_t *out) {
    region_collect_list_begin();
    for (int i = 0; i < n; i++) out[i] = region_collect_zone(zones[i], 1, 1);
}

int main(void) {
    uint64_t got[16];

    // the game's zones pass as they are, at the build and at every other read; no mod region: nothing added
    const uint32_t game_zones[] = {1, 2, 3, 4, 5, 0, 15, 23};
    build(game_zones, 8, got);
    for (int i = 0; i < 8; i++)
        CHECK(got[i] == game_zones[i], "zone %u read as %llu", game_zones[i], (unsigned long long)got[i]);
    CHECK(region_collect_zone(5, 0, 1) == 5, "a continent at a cell read");
    Cpu c = fresh(), before = c;
    region_collect_entries(&c, 0x7000);
    region_collect_names(&c, 0x8000);
    CHECK(!npushed && !names && !frees && same_regs(&c, &before), "no mod region: the game's five pages only");

    // mod regions get slots 8.. in the order the build meets them; a row read again keeps its slot
    const uint32_t mod_zones[] = {2, 30, 30, 26, 3, 30, 26};
    build(mod_zones, 7, got);
    CHECK(got[0] == 2 && got[4] == 3, "continents unchanged among mod regions");
    CHECK(got[1] == 8 && got[2] == 8 && got[5] == 8, "region 30 -> slot 8 (got %llu)", (unsigned long long)got[1]);
    CHECK(got[3] == 9 && got[6] == 9, "region 26 -> slot 9 (got %llu)", (unsigned long long)got[3]);
    // the menu's other reads (cells, percents, rewards) answer the slot
    CHECK(region_collect_zone(30, 0, 1) == 8 && region_collect_zone(26, 0, 1) == 9, "cell reads answer the slots");
    // a region the build didn't meet reads, at the other reads, as a zone it didn't meet either (no page): read as it
    // is, it would index past the menu's 16-zone table
    CHECK(region_collect_zone(40, 0, 1) == 0, "a region the page list didn't meet: zone 0, which it didn't meet (got %llu)",
          (unsigned long long)region_collect_zone(40, 0, 1));
    CHECK(region_collect_zone(0x100 + 30, 0, 1) == 8, "only the zone byte counts");
    // the call hook form: the getter's result in x0
    c = fresh();
    c.x[0] = 26;
    region_collect_zone_call(&c, 0, 1);
    CHECK(c.x[0] == 9, "the call hook puts the slot in x0");

    // after the fifth entry: one entry per page in slot order, picture 5 + page; registers as they were
    npushed = names = frees = 0;
    c = fresh(), before = c;
    region_collect_entries(&c, 0x7000);
    CHECK(npushed == 2 && names == 2 && frees == 2, "two pages: %d pushes, %d names, %d frees", npushed, names, frees);
    CHECK(pushed[0].vec == 0x7000 + MENU_ENTRIES && pushed[0].region == 30 && pushed[0].picture == 5,
          "page 1: region %u picture %llu", pushed[0].region, (unsigned long long)pushed[0].picture);
    CHECK(pushed[1].region == 26 && pushed[1].picture == 6, "page 2: region %u picture %llu", pushed[1].region,
          (unsigned long long)pushed[1].picture);
    CHECK(same_regs(&c, &before), "the guest registers are put back after the entries");
    npushed = names = frees = 0;
    region_collect_names(&c, 0x8000);
    CHECK(npushed == 2 && pushed[0].vec == 0x8000 + BANNER_NAMES && pushed[0].region == 30 && pushed[1].region == 26,
          "banner names in page order");
    CHECK(frees == 2 && same_regs(&c, &before), "names: strings freed, registers put back");

    // the same table again (the menu opened again): the same slots, and no log line
    logs = 0;
    build(mod_zones, 7, got);
    npushed = 0;
    c = fresh();
    region_collect_entries(&c, 0x7000);
    CHECK(got[1] == 8 && got[3] == 9 && npushed == 2 && logs == 0, "a repeated build: slots %llu, %llu, %d log line(s)",
          (unsigned long long)got[1], (unsigned long long)got[3], logs);

    // with the banner sheet's cells: each page shows its region's cell (a mod's banner, or the plain one)
    banner_of[30] = 7, banner_of[26] = 5;
    npushed = 0;
    c = fresh();
    region_collect_entries(&c, 0x7000);
    CHECK(npushed == 2 && pushed[0].picture == 7 && pushed[1].picture == 5, "pictures %llu, %llu: the banner cells",
          (unsigned long long)pushed[0].picture, (unsigned long long)pushed[1].picture);
    memset(banner_of, 0, sizeof banner_of);

    // with the mod state off: a mod region gets no slot (its marks would be the game's flags), the game drops it
    state_on = 0;
    build(mod_zones, 7, got);
    CHECK(got[1] == 30 && got[3] == 26 && got[0] == 2, "mod state off: regions read as they are (%llu, %llu)",
          (unsigned long long)got[1], (unsigned long long)got[3]);
    CHECK(region_collect_zone(30, 0, 1) == 0, "mod state off: a mod region has no page at the other reads");
    npushed = 0;
    c = fresh(), before = c;
    region_collect_entries(&c, 0x7000);
    CHECK(!npushed && same_regs(&c, &before), "mod state off: no page added");
    state_on = 1;

    // a zone 16..23 has no page either; the answer is the lowest zone the build didn't meet (a build meeting zone 0
    // moves it to 1)
    CHECK(region_collect_zone(20, 0, 1) == 0, "zone 20 at a cell read: no page");
    const uint32_t with0[] = {0, 2, 30};
    build(with0, 3, got);
    CHECK(region_collect_zone(40, 0, 1) == 1, "zone 0 met: the no-page zone is 1 (got %llu)",
          (unsigned long long)region_collect_zone(40, 0, 1));

    // a mod row (past the game's 300) on a continent's page stays there; a mod row naming a zone under 24 that no game
    // row names gets no page (a page of its own would have no entry and could pass the menu's 10), one log line a zone
    {
        region_collect_list_begin();
        for (uint32_t z = 1; z <= 5; z++) region_collect_zone(z, 1, z);
        logs = 0;
        uint64_t on_continent = region_collect_zone(2, 1, 301), odd = region_collect_zone(6, 1, 302);
        uint64_t odd_slot = region_collect_zone(9, 1, 303), again = region_collect_zone(6, 1, 304);
        uint64_t far = region_collect_zone(77, 1, 305);
        CHECK(on_continent == 2, "a mod row on a continent's page (got %llu)", (unsigned long long)on_continent);
        CHECK(odd == 16 && odd_slot == 16 && again == 16, "zones 6 and 9 of mod rows: dropped (%llu, %llu)",
              (unsigned long long)odd, (unsigned long long)odd_slot);
        CHECK(far == 8, "a mod region still gets slot 8 (got %llu)", (unsigned long long)far);
        CHECK(logs == 3, "a line for zone 6, one for zone 9, one for region 77's slot (%d)", logs);
        uint64_t odd_read = region_collect_zone(6, 0, 302);
        CHECK(odd_read == 0, "zone 6 of a mod row at a cell read: no page (got %llu)", (unsigned long long)odd_read);
        CHECK(region_collect_zone(2, 0, 301) == 2, "a mod row on a continent's page at a cell read");
    }

    // By Category keeps the game's pages: its count read gets a zone with no page for anything else, its fill (which
    // only checks the zone against the page list's first..last) gets 16, past any last
    {
        region_collect_list_begin();
        for (uint32_t z = 1; z <= 5; z++) region_collect_zone(z, 1, z);
        region_collect_zone(2, 1, 301);
        region_collect_zone(30, 1, 302);   // slot 8
        uint64_t cont = region_collect_zone(3, COLLECT_BY_CATEGORY, 4);
        uint64_t on_cont = region_collect_zone(2, COLLECT_CATEGORY_FILL, 301);
        uint64_t mod = region_collect_zone(30, COLLECT_BY_CATEGORY, 302);
        uint64_t mod_fill = region_collect_zone(30, COLLECT_CATEGORY_FILL, 302);
        uint64_t far_fill = region_collect_zone(40, COLLECT_CATEGORY_FILL, 303);
        CHECK(cont == 3 && on_cont == 2, "By Category: continents and a mod row on one stay (%llu, %llu)",
              (unsigned long long)cont, (unsigned long long)on_cont);
        CHECK(mod == 0, "By Category's count: a mod region reads as a zone with no page (got %llu)",
              (unsigned long long)mod);
        CHECK(mod_fill == 16 && far_fill == 16, "By Category's fill: 16 (%llu, %llu)", (unsigned long long)mod_fill,
              (unsigned long long)far_fill);
    }

    // a mod's edit of a game row can name a zone of its own (here 8 and 9): slots skip those, and the pages stop at 10
    {
        region_collect_list_begin();
        const uint32_t game[] = {1, 2, 3, 4, 5, 8, 9};
        for (int i = 0; i < 7; i++) region_collect_zone(game[i], 1, (uint64_t)i + 1);
        uint64_t a = region_collect_zone(30, 1, 301), b = region_collect_zone(31, 1, 302);
        uint64_t d = region_collect_zone(32, 1, 303), e = region_collect_zone(33, 1, 304);
        CHECK(a == 10 && b == 11 && d == 12, "slots 10, 11, 12 (8 and 9 are game zones): %llu %llu %llu",
              (unsigned long long)a, (unsigned long long)b, (unsigned long long)d);
        CHECK(e == 33, "the eleventh page: none (got %llu)", (unsigned long long)e);
    }

    // a later build starts over: the order follows the table again
    const uint32_t swapped[] = {26, 30};
    build(swapped, 2, got);
    CHECK(got[0] == 8 && got[1] == 9, "a new build gives slots afresh (got %llu, %llu)", (unsigned long long)got[0],
          (unsigned long long)got[1]);

    // five mod region pages at most (the menu has room for 10); the rest are left out, a log line each, and read as a
    // zone with no page at the other reads
    uint32_t many[10];
    for (int i = 0; i < 10; i++) many[i] = 30 + (uint32_t)i;
    logs = 0;
    build(many, 10, got);
    for (int i = 0; i < 5; i++) CHECK(got[i] == 8 + (uint64_t)i, "region %u -> slot %d", many[i], 8 + i);
    for (int i = 5; i < 10; i++)
        CHECK(got[i] == many[i], "region %u: no slot (got %llu)", many[i], (unsigned long long)got[i]);
    CHECK(logs == 5 + 5, "a line per slot given and one per region left without a page (%d)", logs);
    CHECK(region_collect_zone(35, 0, 1) == 0 && region_collect_zone(31, 0, 1) == 9,
          "the sixth: no page; the second: slot 9");
    CHECK(region_collect_zone(13, 0, 1) == 13, "a zone below 16 passes as it is");
    logs = 0;
    build(many, 10, got);
    CHECK(logs == 0, "the same regions again: no line (%d)", logs);
    npushed = 0;
    c = fresh();
    region_collect_entries(&c, 0x7000);
    CHECK(npushed == 5 && pushed[4].region == 34 && pushed[4].picture == 9, "five pages");
    CHECK(!others, "no other guest function called");

    printf("%s: %d failure(s)\n", fails ? "FAIL" : "OK", fails);
    return fails != 0;
}
