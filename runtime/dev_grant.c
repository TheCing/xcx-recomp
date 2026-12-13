// Dev grant (test hook): gives a loaded save what a mission's event scripts would give, mostly through the game's
// own functions (XCX_DEV_GRANT=<file>), so a test that needs a Skell, Skell flight, an item, gear or a story scene
// can start from any save.
// A test key (runtime/cfg_rows/test_game_state.inc, docs/testing.md): environment only, no xcx.ini key, no menu
// entry. XCX DE 2.0.0 only: it runs from the frame update hook that recomp/dev_warp.py adds for that build alone.
//
// It changes the running game only. Nothing here writes a file; what it grants reaches a save only when the game
// saves (a plan's or the player's own save), which is how a test makes a save that has a Skell. tools/run_game.py runs
// on a copy of the profile, so the player's own saves are never touched.
//
// The file has one grant per line, run in order; '#' starts a comment. Most call the function behind a script native,
// the way the event scripts reach it (fuel <amount> and equip are data writes), and each is logged with what the game
// reports or holds afterwards:
//   skell <preset> [owner] [fill]  doll.present's work (main+0x3e0d70: owner, DEF_DlList row, fill): builds a Skell from
//                                  the preset row, puts it in the first free hangar slot and assigns it to the owner
//                                  (0 = Cross, as every script passes); fill 1 (the default) tops up its fuel, 0 not. Checked:
//                                  the call's result and one more hangar record in use (60 at most).
//   item <type> <id> [count]       fld.addItem's per-item call (main+0x13f594: type, id, result, notify), count times
//                                  (1 to 999), without the pick-up notice. Checked: the call's result, each time.
//   status <NAME> <id> <value>     evt_status.set's work (main+0x3025a0: name, id, value -> 1 when done): the named
//                                  setters the event scripts use, such as MONEY, ITM_PRECIOUS or RELATE (capitals,
//                                  digits and _). Logged: the setter's result (1 done, 0 it asked to be called again);
//                                  it says done for a name it does not have too, so a test checks the state it sets
//                                  (XCX_SAVE_META).
//   flight                         Skell flight: 1-bit flag 35344 set through the game's flag setter (main+0xc94a0: bits,
//                                  index, value, notify; what fld.setFlag1 calls), as the field script does after the
//                                  story gives flight. Checked: the flag read back from the store.
//   ride <jump id> [mode]          fld.reqMapJumpAndRideDoll's call (main+0x131358: jump id, mode; 1 when not given): a
//                                  map jump that lands the player seated in their Skell (jump 1000 lands in the
//                                  Hangar). Checked: the field goes down for the load and comes back (asked once more
//                                  when no load starts within DOWN_MS); the grants after it wait for that.
//   skell <preset> <owner> <fill> 0  the same, then the copies of the preset's parts that the call also puts in the
//                                  item box taken back out, so a save whose item box is written line by line gets no
//                                  extras. Logged: how many copies were taken out.
//   fuel full | fuel <amount>      full: fld.dollFuelFull's call (main+0x12f834: party slot, amount in s0) for the four
//                                  party slots, with the native's amount (the gauge stops at the frame's maximum). That
//                                  call only queues an event for the Skell's actor, so an amount is written instead:
//                                  the fuel field (+0x3FC) of every Skell in the hangar, a data write that does not
//                                  check the frame's maximum. Logged: how many Skells got it.
//   equip <who> <type> <id>        gear on a character (0 = Cross, else the member's pc_id): the newest item of that
//                                  type and id in the item box (grant it first with an item line) copied into the
//                                  character's slot for the type, as the equipment menu leaves it (slot record: id,
//                                  serial << 6 | type, the item's own fields). Ground gear only: types 1..5 armor (the
//                                  AMR_PcList slot), 6 and 7 weapons. A data write, not a game function; the class's
//                                  own limits are not checked. Logged: equipped, or not in the item box.
//   event <scene>                  plays a story or mission scene script (xsCCSSnnnn, qev...) the way a chapter's field
//                                  script does (fld.startEvent, playEvent, waitEvent, endEvent). The scene runs for
//                                  real: what it writes is the game's own doing. Later lines wait until it ends, at
//                                  most EVENT_MAX_MS, and then until the field has been up for READY_MS (a scene that
//                                  ends in a load), at most RIDE_MS (else the lines after it are left out); one that
//                                  changes nothing in the flag store for EVENT_IDLE_MS never started (its own
//                                  conditions do not hold) and is given up. Logged: ended, NOT ended within the limit,
//                                  or given up, with the time. A scene played far from its own story point can leave a
//                                  state the story never reaches, and some crashed played one after another from an
//                                  earlier point: play each from the point just before it.
//   chaptertitle <text id> [frames]  the chapter title card, as the story shows it on taking a chapter's mission:
//                                  menu.openChapterTitle's call (main+0x932db4: the menu object at main+0x1dc1410,
//                                  text id, s0 = fade 0), held for frames of 1/60 s (wall time, default 150, up to
//                                  36000), then menu.closeChapterTitle's (main+0x932e84). Text ids 1000 + 10 *
//                                  chapter + 1 (1001 the prologue .. 1121 chapter 12). Later lines wait.
// XCX_DEV_GRANT_LOADS=<n> starts the list the n-th time the field comes up instead of the first (a plan that saves
// and loads that save again before the grants).
// Flags, mission states and the story value are XCX_DEV_STATE's (runtime/dev_state.c); a test can use both files.
//
// When: once per run, after the first save load (the n-th with XCX_DEV_GRANT_LOADS), once the player has been in the
// field for READY_MS (as dev_warp.c waits); the calls run on the game thread from the frame update hook (dev_warp.c
// rt_dev_warp_frame, behind TEST_HOOKS_ON()), at most FRAME_CALLS of the game's calls a frame. From the start of the list to its end (a ride
// landed included) dev_warp's requests are held (dev_warp_hold), so a plan's warp or jump waits and no move meets a
// grant. Loading a save again in the same run does not repeat them, so a save made after the grants and loaded again
// shows what the save kept. Each grant is logged with its check.
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "dev_warp.h"
#include "flag_store.h"
#include "host.h"
#include "platform/platform.h"
#include "test_hooks.h"

#define MAIN 0x7000000000ull
#define F_PRESENT (MAIN + 0x3e0d70)     // (owner, preset, fill) -> 1 when a Skell was added
#define F_ADD_ITEM (MAIN + 0x13f594)    // (type, id, u32 *result, notify) -> 1 when added
#define F_RIDE (MAIN + 0x131358)        // (jump id, mode)
#define F_STATUS_SET (MAIN + 0x3025a0)  // (const char *name, id, value) -> 1 when done
#define F_FLAG_SET (MAIN + 0xc94a0)     // (bits, index, value, notify)
#define FLIGHT_FLAG 35344u              // 1-bit: Skells can fly
#define HANGAR 0xC35Cu                  // game data + this: the Skell hangar, HANGAR_SLOTS records of HANGAR_REC bytes;
#define HANGAR_SLOTS 60u                // a record is in use when its model name (+0xC) is set
#define HANGAR_REC 0x400u
#define POLL_MS 50
#define READY_MS 3000     // the player in the field this long after a load before the grants (dev_warp.c's wait)
#define RIDE_MS 30000     // a ride's load gives up after this (a plan line waits up to 60 s for the grants)
#define DOWN_MS 10000     // ... and asks once more when no load has started by then
#define MAX_GRANTS 4096   // a whole item box written back line by line
#define FRAME_CALLS 256   // game calls per frame at most (one item line of up to 999 runs whole)

// fuel, equip, event, chaptertitle
#define F_FUEL_ADD (MAIN + 0x12f834)    // (party slot 0..3, s0 = amount)
#define CHAR_BASE 0xB0u                 // the character table: 23 entries of CHAR_SIZE (0 Cross, then pc_id)
#define CHAR_SIZE 0x7F8u
#define EQUIP_SLOTS 0xC8u               // in a character entry: the equipment slot records, EQUIP_REC bytes each
#define EQUIP_REC 0x34u
#define BOX_REC 0x40u                   // a gear entry in the item box; BOX_COUNT per list
#define BOX_COUNT 999u
#define SKELL_BOX 0x1B600u              // the Skell armor and weapon gear lists, one after the other
#define SKELL_BOX_LEN (2u * BOX_COUNT * BOX_REC)
// event <scene>: what the field scripts' fld.startEvent / playEvent / waitEvent / endEvent natives do (main+0x3ed560,
// 0x3ed600, 0x3ed7a0, 0x3ed700): the field's event requester (a static object, pointer at the GOT entry EVT_OBJ_GOT,
// its init guard at EVT_GUARD_GOT) gets start (main+0xcc988), play (main+0xcc800: object, 2, scene name, 7), then is
// asked each frame whether the scene still runs (main+0xcc998: object, 2 -> bit 0 while busy), then end
// (main+0xcc990).
#define EVT_GUARD_GOT (MAIN + 0x1d55e80)
#define EVT_OBJ_GOT (MAIN + 0x1d55e88)
#define EVT_VTBL_GOT (MAIN + 0x1d55e98)
#define F_GUARD_ACQ (MAIN + 0x1732080)
#define F_GUARD_REL (MAIN + 0x1732090)
#define F_SUB_INIT (MAIN + 0xcbf68)
#define F_EVT_START (MAIN + 0xcc988)
#define F_EVT_PLAY (MAIN + 0xcc800)
#define F_EVT_BUSY (MAIN + 0xcc998)
#define F_EVT_END (MAIN + 0xcc990)
#define MENU_OBJ (MAIN + 0x1dc1410)     // chaptertitle: holds the menu object's pointer (as the natives read it)
#define F_CHAPTER_OPEN (MAIN + 0x932db4)  // (menu, text id, s0 = fade)
#define F_CHAPTER_CLOSE (MAIN + 0x932e84) // (menu, s0 = fade)
#define EVENT_MAX_MS 240000u
#define EVENT_IDLE_MS 60000u

enum { G_SKELL = 1, G_ITEM, G_STATUS, G_FLIGHT, G_RIDE, G_FUEL, G_EQUIP, G_EVENT, G_CHAPTER };
typedef struct { int kind; uint32_t a, b, c; char name[24]; float f; uint32_t d; } Grant;   // f: fuel; d: skell's 4th

static Grant grants[MAX_GRANTS];
static int ngrants, next_grant;
static char file[1024];
// go: the thread sets it once the field is ready; the frame hook runs grants until the list ends (0) or a ride waits
// for its load (0, riding 1: the thread sets go again once the field is back).
static volatile int go, riding;
static int holding;   // the thread holds dev_warp's requests for the whole list (0: XCX_DEV_WARP is set, rides left out)

static int rd(uint64_t a, void *out, uint64_t n) { return a && a < RT_ADDRESS_LIMIT && plat_mem_read(a, out, n); }

static uint64_t rd64(uint64_t a) {
    uint64_t v = 0;
    return rd(a, &v, 8) ? v : 0;
}

static int field_up(void) {
    float p[3];
    return dev_warp_player_pos(p) && dev_warp_zone();
}

// A whole number, decimal or 0x hex, up to 32 bits; no sign (a leading 0 is not octal).
static int number(const char *s, uint32_t *out) {
    char *end;
    int hex = s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
    const char *d = hex ? s + 2 : s;
    if (hex && d[0] == '0' && (d[1] == 'x' || d[1] == 'X')) return 0;   // strtoull would take a second 0x
    if (*d < '0' || *d > '9') {
        if (!hex || !((*d >= 'a' && *d <= 'f') || (*d >= 'A' && *d <= 'F'))) return 0;
    }
    unsigned long long v = strtoull(d, &end, hex ? 16 : 10);
    if (*end || v > 0xFFFFFFFFull) return 0;
    *out = (uint32_t)v;
    return 1;
}

// A named setter's name as the game's table writes them: capitals, digits and _, up to 23 characters.
static int name_ok(const char *s) {
    size_t n = strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_");
    return n && !s[n] && n < sizeof grants[0].name;
}

static int parse(const char *path) {
    uint64_t size = 0;
    char *s = (char *)plat_file_read(path, &size);   // with a NUL after the last byte
    if (!s) return rt_log("dev_grant: cannot read %s", path), 0;
    int line_no = 0, bad = 0;
    char *start = s;
    if ((uint8_t)s[0] == 0xEF && (uint8_t)s[1] == 0xBB && (uint8_t)s[2] == 0xBF) start += 3;   // a UTF-8 BOM
    for (char *line = start, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        line_no++;
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\r' || line[len - 1] == ' ' || line[len - 1] == '\t')) line[--len] = 0;
        char copy[512], *tok[5], *save = NULL;
        snprintf(copy, sizeof copy, "%s", line);
        int n = 0;
        for (char *t = strtok_r(copy, " \t\r", &save); t; t = strtok_r(NULL, " \t\r", &save)) {
            if (n == 5) {   // more words than any line has
                n = 6;
                break;
            }
            tok[n++] = t;
        }
        if (!n) continue;
        Grant g = {0};
        if (!strcmp(tok[0], "event") || !strcmp(tok[0], "fuel")) {   // words, not numbers
            float amount = 0;
            char *e = NULL;
            if (n == 2 && !strcmp(tok[0], "event") && strlen(tok[1]) < sizeof g.name) {
                g = (Grant){.kind = G_EVENT};
                snprintf(g.name, sizeof g.name, "%s", tok[1]);
            } else if (n == 2 && !strcmp(tok[1], "full")) {
                g = (Grant){.kind = G_FUEL, .a = 1};
            } else if (n == 2 && isdigit((unsigned char)tok[1][0]) && strspn(tok[1], "0123456789.") == strlen(tok[1]) &&
                       (amount = strtof(tok[1], &e), !*e) && amount < 1e9f) {
                g = (Grant){.kind = G_FUEL, .f = amount};
            }
            if (!g.kind) {
                rt_log("dev_grant: %s:%d: not understood: %s", path, line_no, line);
                bad++;
                continue;
            }
            if (ngrants == MAX_GRANTS) {
                rt_log("dev_grant: %s: more than %d grants, the rest are left out", path, MAX_GRANTS);
                break;
            }
            grants[ngrants++] = g;
            continue;
        }
        // the numbers after the word (after the name for status); any that is not one fails the line
        uint32_t v[4] = {0};
        int first = !strcmp(tok[0], "status") ? 2 : 1, nums = n > 5 ? -1 : n - first;
        int ok = nums >= 0 && (nums <= 3 || (nums == 4 && !strcmp(tok[0], "skell")));   // skell's fourth value
        for (int i = 0; ok && i < nums; i++) ok = number(tok[first + i], &v[i]);
        if (!ok || strlen(line) >= sizeof copy) {
            // not understood
        } else if (!strcmp(tok[0], "skell") && nums == 4 && v[0] && v[0] <= 0xFFFF && v[1] <= 22 && v[2] <= 1 &&
                   v[3] <= 1) {   // d 0 takes the parts back out of the item box
            g = (Grant){G_SKELL, v[0], v[1], v[2], .d = v[3]};
        } else if (!strcmp(tok[0], "equip") && nums == 3 && v[0] <= 22 && v[1] >= 1 && v[1] <= 7 && v[2] &&
                   v[2] < 0x2000) {
            g = (Grant){G_EQUIP, v[0], v[1], v[2]};
        } else if (!strcmp(tok[0], "chaptertitle") && (nums == 1 || nums == 2) && v[0] >= 1000 && v[0] < 2000 &&
                   (nums < 2 || v[1] <= 36000)) {
            g = (Grant){G_CHAPTER, v[0], nums == 2 ? v[1] : 150};
        } else if (!strcmp(tok[0], "status") && nums == 2 && name_ok(tok[1])) {
            g = (Grant){G_STATUS, v[0], v[1]};
            snprintf(g.name, sizeof g.name, "%s", tok[1]);
        } else if (!strcmp(tok[0], "skell") && nums >= 1 && nums <= 3 && v[0] && v[0] <= 0xFFFF &&
                   (nums < 2 || v[1] <= 22) && (nums < 3 || v[2] <= 1)) {
            g = (Grant){G_SKELL, v[0], v[1], nums >= 3 ? v[2] : 1, .d = 1};
        } else if (!strcmp(tok[0], "item") && nums >= 2 && v[0] <= 0xFF && v[1] && v[1] <= 0xFFFF &&
                   (nums < 3 || (v[2] && v[2] <= 999))) {
            g = (Grant){G_ITEM, v[0], v[1], nums >= 3 ? v[2] : 1};
        } else if (!strcmp(tok[0], "flight") && !nums) {
            g = (Grant){G_FLIGHT};
        } else if (!strcmp(tok[0], "ride") && (nums == 1 || nums == 2) && v[0] && v[0] <= 0xFFFF &&
                   (nums < 2 || (v[1] && v[1] <= 0xFF))) {
            g = (Grant){G_RIDE, v[0], nums == 2 ? v[1] : 1};
        }
        if (!g.kind) {
            rt_log("dev_grant: %s:%d: not understood: %s", path, line_no, line);
            bad++;
            continue;
        }
        if (ngrants == MAX_GRANTS) {
            rt_log("dev_grant: %s: more than %d grants, the rest are left out", path, MAX_GRANTS);
            break;
        }
        grants[ngrants++] = g;
    }
    free(s);
    rt_log("dev_grant: %s: %d grants%s", path, ngrants, bad ? ", some lines not understood" : "");
    return ngrants > 0;
}

static uint64_t scratch(void) {   // guest memory for a call's name or result; process lifetime
    static uint64_t b;
    if (!b) b = (uint64_t)(uintptr_t)mem_kernel_alloc(0x40, 16);
    return b;
}

// Hangar records in use, or -1 when the game data cannot be read.
static int skells_owned(void) {
    uint64_t gd = rd64(MAIN + GAME_DATA);
    if (!gd) return -1;
    int n = 0;
    for (uint32_t k = 0; k < HANGAR_SLOTS; k++) {
        uint8_t name0;
        if (!rd(gd + HANGAR + (uint64_t)k * HANGAR_REC + 0xC, &name0, 1)) return -1;
        n += name0 != 0;
    }
    return n;
}

// A 1-bit value of the flag store, or -1 when the store cannot be read (flag_store.h).
static int flag1(uint32_t index) {
    uint32_t word = 0;
    uint64_t store = rd64(rd64(rd64(MAIN + STORE_PTR) + 8));
    if (!store || !rd(store + (index / 32) * 4u, &word, 4)) return -1;
    return (int)(word >> (index % 32) & 1);
}

// ---- fuel, equip, event, chaptertitle
// Ground gear in the item box: the list that holds a type, and the character's slot for it (the equipment menu's order:
// the two weapons, then body, head, right arm, left arm, legs).
static uint32_t box_list(uint32_t type) { return type <= 5 ? 0x3A980u : type == 6 ? 0x4A340u : 0x59D00u; }
static const int8_t equip_slot[8] = {-1, 3, 2, 4, 5, 6, 0, 1};

static const char *equip(uint32_t who, uint32_t type, uint32_t id) {
    uint64_t gd = rd64(MAIN + GAME_DATA);
    if (!gd) return "no game data";
    uint64_t list = gd + box_list(type), best = 0;
    uint32_t best_serial = 0;
    for (uint32_t i = 0; i < BOX_COUNT; i++) {
        uint64_t e = list + (uint64_t)i * BOX_REC;
        uint32_t w = LD32(e), serial = LD32(e + 8);
        if ((w & 0x1fff) == id && ((w >> 13) & 0x3f) == type && (w >> 19) && serial >= best_serial) {
            best = e;
            best_serial = serial;
        }
    }
    if (!best) return "not in the item box (grant it first)";
    uint64_t slot = gd + CHAR_BASE + (uint64_t)who * CHAR_SIZE + EQUIP_SLOTS + (uint64_t)equip_slot[type] * EQUIP_REC;
    ST32(slot, id);
    ST32(slot + 4, best_serial << 6 | type);
    memcpy((void *)(uintptr_t)(slot + 8), (const void *)(uintptr_t)(best + 0xc), EQUIP_REC - 8);
    return "equipped";
}

static int fuel_set(float amount) {
    uint64_t gd = rd64(MAIN + GAME_DATA);
    int n = 0;
    for (uint32_t k = 0; gd && k < HANGAR_SLOTS; k++) {
        uint64_t r = gd + HANGAR + (uint64_t)k * HANGAR_REC;
        if (!*(const uint8_t *)(uintptr_t)(r + 0xC)) continue;
        uint32_t bits;
        memcpy(&bits, &amount, 4);
        ST32(r + 0x3FC, bits);
        n++;
    }
    return n;
}

static void fuel_add(Cpu *c, float amount) {
    for (uint64_t slot = 0; slot < 4; slot++) {
        uint32_t bits;
        memcpy(&bits, &amount, 4);
        c->v[0] = bits;
        rt_call(c, F_FUEL_ADD, 1, slot);
    }
}

static uint64_t evt_object(Cpu *c) {
    uint64_t guard = LD64(EVT_GUARD_GOT), obj = LD64(EVT_OBJ_GOT);
    if (!(__atomic_load_n((uint8_t *)(uintptr_t)guard, __ATOMIC_ACQUIRE) & 1) &&
        (uint32_t)rt_call(c, F_GUARD_ACQ, 1, guard)) {
        ST64(obj + 136, 0ull);
        ST64(obj + 144, 0ull);
        ST64(obj, LD64(EVT_VTBL_GOT) + 0x10);
        for (uint64_t o = 0x98; o <= 0xf8; o += 0x18) rt_call(c, F_SUB_INIT, 1, obj + o);
        rt_call(c, F_GUARD_REL, 1, guard);
    }
    return obj;
}

// An event or a chapter title card, one frame of it: 1 when done. playEvent then marks the calling script as waiting
// and runs the script scheduler (main+0x2d0430); from this hook that re-enters the script machine and crashes, so the
// field takes the request on its own. A scene the requester takes but never starts (its own conditions do not hold)
// keeps it busy and changes nothing: given up after EVENT_IDLE_MS without a change in the flag store.
static int step_multi(Cpu *c, const Grant *g) {
    static int running;
    static uint64_t since;
    uint64_t now = plat_now_ms();
    if (g->kind == G_CHAPTER) {
        uint64_t menu = rd64(MENU_OBJ);
        if (!menu) return running = 0, rt_log("dev_grant: chaptertitle %u: no menu object", g->a), 1;
        if (!running) {
            c->v[0] = 0;
            rt_call(c, F_CHAPTER_OPEN, 2, menu, (uint64_t)g->a);
            running = 1, since = now;
            rt_log("dev_grant: chaptertitle %u: shown, held %u/60 s", g->a, g->b);
            return 0;
        }
        if (now - since < (uint64_t)g->b * 1000 / 60) return 0;
        c->v[0] = 0;
        rt_call(c, F_CHAPTER_CLOSE, 1, menu);
        running = 0;
        rt_log("dev_grant: chaptertitle %u: closed", g->a);
        return 1;
    }
    uint64_t obj = evt_object(c);
    static uint8_t at_start[STORE_SIZE], cur[STORE_SIZE];
    static int have_start, changed;
    if (!running) {
        static uint64_t buf;
        if (!buf) buf = (uint64_t)(uintptr_t)mem_kernel_alloc(0x40, 16);   // the scene name, kept while it plays
        if (!buf) return rt_log("dev_grant: event %s: no guest memory", g->name), 1;
        memcpy((void *)(uintptr_t)(buf + 0x10), g->name, sizeof g->name);
        rt_call(c, F_EVT_START, 1, obj);
        rt_call(c, F_EVT_PLAY, 4, obj, 2ull, buf + 0x10, 7ull);
        running = 1, since = now, have_start = 0;
        rt_log("dev_grant: event %s: started", g->name);
        return 0;
    }
    uint64_t store = rd64(rd64(rd64(MAIN + STORE_PTR) + 8));
    if (!have_start) {
        have_start = store && rd(store, at_start, STORE_SIZE);
        changed = 0;
    }
    if (!changed && have_start && now - since >= 1000 && store && rd(store, cur, STORE_SIZE))
        changed = memcmp(cur, at_start, 0x6800) != 0;   // not the 32-bit values: clocks run there
    int idle = !changed && now - since >= EVENT_IDLE_MS;
    int busy = rt_call(c, F_EVT_BUSY, 2, obj, 2ull) & 1, late = now - since >= EVENT_MAX_MS;
    if (busy && !late && !idle) return 0;
    rt_call(c, F_EVT_END, 1, obj);
    running = 0;
    rt_log("dev_grant: event %s: %s after %llu ms", g->name,
           idle ? "did not play (nothing changed), given up"
                : busy ? "NOT ended within the limit, ended by the grant" : "ended",
           (unsigned long long)(now - since));
    return 1;
}

static void grant_one(Cpu *c, const Grant *g) {
    if (g->kind == G_SKELL) {
        static uint8_t box_before[SKELL_BOX_LEN];   // d 0: the box's Skell gear lists before the call
        uint64_t gd = rd64(MAIN + GAME_DATA);
        int keep = !g->d && gd && rd(gd + SKELL_BOX, box_before, SKELL_BOX_LEN);
        int before = skells_owned();
        uint32_t r = (uint32_t)rt_call(c, F_PRESENT, 3, (uint64_t)g->b, (uint64_t)g->a, (uint64_t)g->c);
        int after = skells_owned();
        int ok = (r & 1) && before >= 0 && after == before + 1;
        rt_log("dev_grant: skell %u (owner %u%s): %s (the game says %u; hangar %d -> %d of %u)", g->a, g->b,
               g->c ? ", fuel filled" : "", ok ? "added" : "NOT added", r & 1, before, after, HANGAR_SLOTS);
        int taken = 0;
        for (uint32_t k = 0; keep && k < 2u * BOX_COUNT; k++) {
            uint64_t e = gd + SKELL_BOX + (uint64_t)k * BOX_REC;
            uint32_t was;
            memcpy(&was, box_before + k * BOX_REC, 4);
            if (!(was & 0x7ffff) && (LD32(e) & 0x7ffff)) {
                memset((void *)(uintptr_t)e, 0, BOX_REC);
                taken++;
            }
        }
        if (keep) rt_log("dev_grant: skell %u: %d part copies taken out of the item box", g->a, taken);
    } else if (g->kind == G_FUEL) {
        if (g->a) {
            fuel_add(c, 1e12f);
            rt_log("dev_grant: fuel: full");
        } else {
            rt_log("dev_grant: fuel: %.0f in %d Skells", (double)g->f, fuel_set(g->f));
        }
    } else if (g->kind == G_EQUIP) {
        rt_log("dev_grant: equip %u type %u id %u: %s", g->a, g->b, g->c, equip(g->a, g->b, g->c));
    } else if (g->kind == G_ITEM) {
        uint64_t res = scratch();
        uint32_t added = 0;
        for (uint32_t k = 0; res && k < g->c; k++) {
            ST32(res, 0u);
            added += (uint32_t)(rt_call(c, F_ADD_ITEM, 4, (uint64_t)g->a, (uint64_t)g->b, res, 0ull) & 1);
        }
        rt_log("dev_grant: item type %u id %u: %s, %u of %u added", g->a, g->b, added == g->c ? "added" : "NOT all added",
               added, g->c);
    } else if (g->kind == G_STATUS) {
        uint64_t buf = scratch();
        if (!buf) {
            rt_log("dev_grant: status %s %u %u: NOT done (no guest memory for the name)", g->name, g->a, g->b);
            return;
        }
        memcpy((void *)(uintptr_t)buf, g->name, sizeof g->name);
        uint32_t r = (uint32_t)rt_call(c, F_STATUS_SET, 3, buf, (uint64_t)g->a, (uint64_t)g->b);
        rt_log("dev_grant: status %s %u %u: %s", g->name, g->a, g->b,
               r & 1 ? "done (the setter's word)" : "NOT done (the setter asked to be called again)");
    } else if (g->kind == G_FLIGHT) {
        int before = flag1(FLIGHT_FLAG);
        rt_call(c, F_FLAG_SET, 4, 1ull, (uint64_t)FLIGHT_FLAG, 1ull, 1ull);
        int after = flag1(FLIGHT_FLAG);
        rt_log("dev_grant: flight: flag 1:%u %d -> %d, %s", FLIGHT_FLAG, before, after,
               after == 1 ? "Skells can fly" : "NOT set");
    } else if (g->kind == G_RIDE) {
        rt_call(c, F_RIDE, 2, (uint64_t)g->a, (uint64_t)g->b);
        rt_log("dev_grant: ride: map jump %u, mode %u asked for; waiting for the load", g->a, g->b);
    }
}

// Called from the game's frame update hook (dev_warp.c rt_dev_warp_frame), behind TEST_HOOKS_ON(). Everything the
// game's functions may change is put back for the update.
void dev_grant_frame(Cpu *c) {
    if (!__atomic_load_n(&go, __ATOMIC_ACQUIRE)) return;
    uint64_t x[19], lr = c->x[30];
    __uint128_t v[32];
    memcpy(x, c->x, sizeof x);
    memcpy(v, c->v, sizeof v);
    // A scene ended at scene_end: the next lines wait until the field has been up for READY_MS (a scene that ends in a
    // load takes the field down a moment later), at most RIDE_MS; then the rest of the list is left out.
    static uint64_t scene_end, up_since;
    if (scene_end) {
        uint64_t now = plat_now_ms();
        if (!field_up()) up_since = 0;
        else if (!up_since) up_since = now;
        if (up_since && now - up_since >= READY_MS) {
            scene_end = up_since = 0;
        } else if (now - scene_end >= RIDE_MS) {
            rt_log("dev_grant: field not back %u s after the scene, the %d grants after it are left out",
                   RIDE_MS / 1000, ngrants - next_grant);
            scene_end = up_since = 0;
            next_grant = ngrants;
        } else {
            return;
        }
    }
    int wait = 0, held = 0;
    uint32_t calls = 0;   // the game's functions called this frame: a long list goes on over the next frames
    while (next_grant < ngrants && !wait && !held && calls < FRAME_CALLS) {
        const Grant *g = &grants[next_grant++];
        calls += g->kind == G_ITEM ? g->c : 1;
        if (g->kind == G_EVENT || g->kind == G_CHAPTER) {   // a frame of it; later lines wait
            if (!step_multi(c, g)) next_grant--;
            else if (g->kind == G_EVENT) scene_end = plat_now_ms() | 1;
            held = 1;   // the field takes a frame back before the next grant
            continue;
        }
        if (g->kind == G_RIDE && !holding) {   // no warp may meet the ride's map jump
            rt_log("dev_grant: ride %u: XCX_DEV_WARP is set (its warp after the load would meet it), ride left out",
                   g->a);
            continue;
        }
        grant_one(c, g);
        wait = g->kind == G_RIDE;
    }
    memcpy(c->x, x, sizeof x);
    memcpy(c->v, v, sizeof v);
    c->x[30] = lr;
    if (!wait && (next_grant < ngrants || scene_end)) return;   // more next frame (or a scene's field to wait for)
    if (wait) __atomic_store_n(&riding, 1, __ATOMIC_RELEASE);
    else rt_log("dev_grant: %d grants of %s done", ngrants, file);
    __atomic_store_n(&go, 0, __ATOMIC_RELEASE);
}

// Waits until the field has been up for READY_MS; with away set, first until it has gone (a load). 0 after limit_ms.
static int wait_field(int away, uint64_t limit_ms) {
    uint64_t start = plat_now_ms(), ready_since = 0;
    for (;; plat_sleep_ms(POLL_MS)) {
        uint64_t now = plat_now_ms();
        if (limit_ms && now - start >= limit_ms) return 0;
        int up = field_up();
        if (away) {
            if (!up) away = 0;
            continue;
        }
        if (!up) ready_since = 0;
        else if (!ready_since) ready_since = now;
        else if (now - ready_since >= READY_MS) return 1;
    }
}

// The list, from the frame hook, a ride's load at a time.
static void run_list(void) {
    for (int again = 0;;) {
        __atomic_store_n(&go, 1, __ATOMIC_RELEASE);
        while (__atomic_load_n(&go, __ATOMIC_ACQUIRE)) plat_sleep_ms(POLL_MS);
        if (!__atomic_exchange_n(&riding, 0, __ATOMIC_ACQ_REL)) return;
        uint64_t asked = plat_now_ms();
        // A load starts within a second of the jump. Once in 14 rides (PC B) the game took the call and started none;
        // the field stayed as it was: ask once more.
        int down = 0;
        while (!(down = !field_up()) && plat_now_ms() - asked < DOWN_MS) plat_sleep_ms(POLL_MS);
        if (!down && !again && !(down = !field_up())) {   // looked at once more: a load that starts just now is this one
            rt_log("dev_grant: ride: the game started no load within %d s (zone %u); asked again", DOWN_MS / 1000,
                   dev_warp_zone());
            again = 1, next_grant--;   // go is 0: the frame hook runs the ride again once go is set
            continue;
        }
        again = 0;
        if (!down) {
            rt_log("dev_grant: ride: NOT landed: the game started no load, asked twice; the grants after it are left out");
            return;
        }
        if (!wait_field(0, RIDE_MS)) {
            rt_log("dev_grant: ride: NOT landed: the field was not back within %d s; the grants after it are left out",
                   RIDE_MS / 1000);
            return;
        }
        rt_log("dev_grant: ride: landed in zone %u, %.1f s after the jump", dev_warp_zone(),
               (plat_now_ms() - asked) / 1000.0);
        if (next_grant >= ngrants) {
            rt_log("dev_grant: %d grants of %s done", ngrants, file);
            return;
        }
    }
}

static void grant_thread(void *arg) {
    (void)arg;
    // The field up and no move of dev_warp's under way, then its requests held until the list is done (a plan's warp,
    // jump or spot waits), so no move meets a grant or a ride's map jump.
    // XCX_DEV_GRANT_LOADS=<n>: the n-th time the field comes up (a plan that saves and loads that save again)
    const char *l = test_key("XCX_DEV_GRANT_LOADS");
    uint32_t loads = 1;
    if (l && *l && (!number(l, &loads) || !loads || loads > 100)) {
        rt_log("dev_grant: XCX_DEV_GRANT_LOADS=%s is not a count from 1 to 100; the first load is taken", l);
        loads = 1;
    }
    for (uint32_t i = 1; i < loads; i++) {   // each earlier load: the field up, then gone again
        wait_field(0, 0);
        rt_log("dev_grant: load %u of %u seen (zone %u); waiting for the next", i, loads, dev_warp_zone());
        while (field_up()) plat_sleep_ms(POLL_MS);
    }
    int h;
    for (;;) {
        wait_field(0, 0);
        if ((h = dev_warp_hold())) break;
        plat_sleep_ms(POLL_MS);   // a warp asked for meanwhile: let it land, then the field again
    }
    holding = h > 0;
    rt_log("dev_grant: the field is up (zone %u), granting%s", dev_warp_zone(),
           holding ? "" : " (XCX_DEV_WARP is set: its warps are not held, rides are left out)");
    run_list();
    if (holding) dev_warp_release();
}

void test_dev_grant_init(void) {
    const char *f = test_key("XCX_DEV_GRANT");
    if (!f || !*f || !strcmp(f, "0")) return;
    if (!dev_warp_available()) {
        rt_log("dev_grant: XCX_DEV_GRANT needs the 2.0.0 game, ignored");
        return;
    }
    if (strlen(f) >= sizeof file) {
        rt_log("dev_grant: the XCX_DEV_GRANT path is over %d characters, ignored", (int)sizeof file - 1);
        return;
    }
    snprintf(file, sizeof file, "%s", f);
    if (!parse(file)) return;
    if (!plat_thread_spawn(grant_thread, NULL, "dev_grant", 0)) rt_log("dev_grant: no thread, nothing granted");
}
