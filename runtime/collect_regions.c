// Collectopedia pages for mod regions (docs/regions.md, "The Collectopedia"; notes in recomp/regions.py).
//
// The Collectopedia's By Region tab has a page per region whose collectibles ITM_CollectList holds: the menu builds
// its page list from the table's zoneID column (main+0x78ef90), but it drops a zone above 15 and keeps 16 at most,
// and it fills the pages' entries (the region's name and its banner picture's index) by hand for the five continents;
// the banner list (main+0x5d0d50..) does the same with the names, and draws one banner per mc_ListZone node its
// layout has. So a mod region (24..255) with collectibles gets:
// - a page slot: every zoneID the menu reads passes through region_collect_zone, which answers a free slot, 8..12,
//   for a mod region (slots 0..7 hold or sit between the continents, and the page list is sorted by slot). Slots are
//   given in the order the page list build (the first read of each) meets the regions, so pages follow the table.
//   Five, because the menu has room for 10 pages: their records (0x18 bytes each, menu+0xc88..0xd78) are what its
//   page reset (main+0x78f4d8) frees, and the page fill (main+0x792590) walks the first 10 of the list into a stack
//   array of 10; the five continents take the others;
// - an entry after the five: its name from the game's own region name (main+0x562460, which knows mod regions), its
//   picture the banner cell runtime/collect_sheets.c gives the region (its mod's banner, or the plain one). When no
//   mod.json names a mod region (a mod that writes the zoneID by hand), the sheet isn't grown and the entry takes index
//   5 + page, past the game's five cells: the game then draws its last banner, Cauldros' (seen in game);
// - a name in the banner list. The banner list is the game's list control (its count is the entries' count, set at
//   main+0x7916b4), which scrolls through more items than its layout's five banner nodes: no layout change.
// At the menu's other reads a zone above 15 with no page (a sixth mod region, any with the mod state off) reads as a
// zone the build didn't meet, which the game skips (no_page). With no mod region in the table, or with the mod state
// off, the game's five pages as they are.
#include "regions.h"
#include "collect_sheets.h"
#include "cpu.h"
#include "host.h"
#include "mod_state.h"
#include <string.h>

#define MAIN_BASE 0x7000000000ull
#define RW_NAME (MAIN_BASE + 0x562460)       // w0 = region, x8 = string out (0x30 bytes)
#define STR_FREE (MAIN_BASE + 0x926214)      // x0 = string
#define MENU_PUSH (MAIN_BASE + 0x7931f0)     // x0 = the entries vector, x1 = entry (0x48 bytes): copied in, grows it
#define BANNER_PUSH (MAIN_BASE + 0x5d2f20)   // x0 = the names vector, x1 = string: copied in, grows it
#define MENU_ENTRIES 0xd80u                  // the menu's page entries: begin, end, capacity
#define BANNER_NAMES 0x1a8u                  // the banner list's names: begin, end, capacity
#define ENTRY 0x48u
#define FIRST_SLOT 8u
#define SLOTS 5u                             // the menu's 10 pages less the game's five
#define MENU_ZONES 16u                       // the zones the menu's page list and zone table keep
#define MENU_PAGES 10u                       // the pages the menu has room for (page records, reset and fill)
#define FIRST_FAR 24u

// The menu's code runs these hooks, all on the game thread: no lock.
static uint32_t slot_region[FIRST_SLOT + SLOTS];   // page slot -> mod region (0: free)
static uint32_t logged_region[FIRST_SLOT + SLOTS]; // what the log last said for each slot (a line only on a change)
static uint32_t listed;                            // slots the last page list build met (bit per slot)
static uint32_t met;                               // zones 0..15 the last page list build met (bit per zone)
static uint32_t game_met;                          // zones 0..23 the game's own rows named at the last build
static uint32_t logged_pages = ~0u;                // the page count the log last said

void region_collect_list_begin(void) {
    memset(slot_region, 0, sizeof slot_region);
    listed = met = game_met = 0;
}

// A zone with no page: after the build the menu finds a row's page through a table of the 16 zones it keeps
// (menu+0xc3c, -1 for a zone without a page) and follows the page it names, so a zone above 15 read as it is would
// index past that table into the pages' own fields and send the game into a page that isn't there (seen: a crash
// reading a null vector at main+0x792590). A zone the build didn't meet has -1 there.
static uint64_t no_page(uint64_t value) {
    for (uint32_t z = 0; z < MENU_ZONES; z++)
        if (!((met | listed) & 1u << z)) return z;
    return value;   // every zone has a page (not with the game's five and five mod pages)
}

uint64_t region_collect_zone(uint64_t value, int listing, uint64_t row) {
    // By Category (main+0x792960) keeps the game's pages: anything else is no group there. Its count read skips a zone
    // whose table entry is -1 (no_page); its fill checks only that the zone lies between the page list's first and
    // last zone (menu+0xc80, 0xc84; the last is under 16) before it uses the table, so it gets 16
    if (listing == COLLECT_BY_CATEGORY || listing == COLLECT_CATEGORY_FILL) {
        uint64_t v = region_collect_zone(value, 0, row);
        return v < MENU_ZONES && met & 1u << v ? v : listing == COLLECT_BY_CATEGORY ? no_page(value) : MENU_ZONES;
    }
    uint32_t zone = (uint32_t)value & 0xff;
    // A zone under 24 is a page of the game's own: a mod row may put a collectible on a continent's page, but a zone no
    // game row names would make a page with no entry of its own, beyond the menu's 10 (the build reads the game's rows,
    // 1..MOD_COLLECT_GAME_ROWS, before the mods' rows, which come after them)
    if (zone < FIRST_FAR && row <= MOD_COLLECT_GAME_ROWS) {
        if (listing) game_met |= 1u << zone;
    } else if (zone < FIRST_FAR && !(game_met & 1u << zone)) {
        static uint32_t odd_logged;   // a line once per zone
        if (listing && !(odd_logged & 1u << zone)) {
            odd_logged |= 1u << zone;
            rt_log("collectopedia: row %llu names zoneID %u, neither a continent's nor a mod region's: no page for it",
                   (unsigned long long)row, zone);
        }
        return listing ? MENU_ZONES : no_page(value);   // the build drops a zone above 15
    }
    if (zone < MENU_ZONES) {
        if (listing) met |= 1u << zone;
        return value;
    }
    // with the mod state off a mod row's marks would be the game's flags (mod_state.c, mod_collect_flag): no page
    if (zone < FIRST_FAR || !mod_state_on()) return listing ? value : no_page(value);
    for (uint32_t s = FIRST_SLOT; s < FIRST_SLOT + SLOTS; s++)
        if (slot_region[s] == zone) {
            if (listing) listed |= 1u << s;
            return s;
        }
    // a region the page list didn't meet: the build drops a zone above 15 itself; the other reads get a zone with no
    // page
    if (!listing) return no_page(value);
    // a free slot no game zone uses (the build meets the game's rows first), while the pages stay within the menu's
    // room (a mod's edit of a game row can name a zone of its own)
    for (uint32_t s = FIRST_SLOT; s < FIRST_SLOT + SLOTS && __builtin_popcount(met | listed) < (int)MENU_PAGES; s++)
        if (!slot_region[s] && !(met & 1u << s)) {
            slot_region[s] = zone;
            listed |= 1u << s;
            if (logged_region[s] != zone) rt_log("collectopedia: region %u gets page slot %u", zone, s);
            logged_region[s] = zone;
            return s;
        }
    static uint8_t full_logged[32];   // a line once per region
    if (!(full_logged[zone >> 3] & 1u << (zone & 7))) {
        full_logged[zone >> 3] |= (uint8_t)(1u << (zone & 7));
        rt_log("collectopedia: region %u has no page: the menu's %u pages are taken", zone, MENU_PAGES);
    }
    return value;   // the build drops it; the other reads give it no page (no_page)
}

void region_collect_zone_call(Cpu *c, int listing, uint64_t row) {
    c->x[0] = region_collect_zone(c->x[0], listing, row);
}

// The guest registers as they were (the hooks run between two instructions of the game's function).
typedef struct { uint64_t x[31], sp; } Regs;
static void keep(const Cpu *c, Regs *r) { memcpy(r->x, c->x, sizeof r->x); r->sp = c->sp; }
static void put_back(Cpu *c, const Regs *r) { memcpy(c->x, r->x, sizeof r->x); c->sp = r->sp; }

// After the menu's fifth page entry: one per mod region page, in slot order (the page list's order).
void region_collect_entries(Cpu *c, uint64_t menu) {
    uint32_t pages = listed;
    if (!pages || !menu) return;
    Regs r;
    keep(c, &r);
    c->sp = (r.sp - 0x80) & ~15ull;
    uint64_t e = c->sp;   // the entry: {u64 0, u32 -1, string at +0x10, u64 picture index at +0x40}
    uint32_t k = 0;
    for (uint32_t s = FIRST_SLOT; s < FIRST_SLOT + SLOTS; s++) {
        if (!(pages & 1u << s)) continue;
        memset((void *)(uintptr_t)e, 0, ENTRY);
        ST32(e + 8, 0xffffffffu);
        c->x[8] = e + 0x10;
        rt_call(c, RW_NAME, 1, (uint64_t)slot_region[s]);
        int cell = collect_sheets_banner_cell(slot_region[s]);   // its banner, or the plain one
        ST64(e + 0x40, (uint64_t)(cell >= 0 ? (uint32_t)cell : COLLECT_GAME_BANNERS + k));
        rt_call(c, MENU_PUSH, 2, menu + MENU_ENTRIES, e);
        rt_call(c, STR_FREE, 1, e + 0x10);
        k++;
    }
    put_back(c, &r);
    if (k != logged_pages)
        rt_log("collectopedia: %u page(s) for mod regions after the game's %u", k, COLLECT_GAME_BANNERS);
    logged_pages = k;
}

// After the banner list's fifth name: one per mod region page.
void region_collect_names(Cpu *c, uint64_t list) {
    uint32_t pages = listed;
    if (!pages || !list) return;
    Regs r;
    keep(c, &r);
    c->sp = (r.sp - 0x80) & ~15ull;
    uint64_t str = c->sp;
    for (uint32_t s = FIRST_SLOT; s < FIRST_SLOT + SLOTS; s++) {
        if (!(pages & 1u << s)) continue;
        memset((void *)(uintptr_t)str, 0, 0x30);
        c->x[8] = str;
        rt_call(c, RW_NAME, 1, (uint64_t)slot_region[s]);
        rt_call(c, BANNER_PUSH, 2, list + BANNER_NAMES, str);
        rt_call(c, STR_FREE, 1, str);
    }
    put_back(c, &r);
}
