/* Online co-op: the game's own choice window, toast and map action for "Request fast travel"
   (coop_travel_request_ui.h).

   The choice window. The game asks its yes/no questions through one request object that it builds on the stack and
   hands to main+0x929fdc(manager, request); manager = *(*(main+0x1d54e40)), the object that also takes the toasts.
   The Online squad screen's input handler main+0x717460 is the model (its Create and Join questions): the request is
   +0x000 its vtable, *(main+0x1d5cf80) + 0x10
   +0x008 up to seven buttons of 0x68 bytes: +0x00 the label, +0x30 a second text the squad screen leaves empty,
          +0x60 a byte 0 and at +0x64 the word -1
   +0x2e0 the number of buttons
   +0x2e8 the question
   +0x318, +0x320 zero; +0x328 the bytes 1, 0, 1, 1; +0x32c zero.
   Every text is the game's 0x30-byte text variant: main+0x926058 makes it empty, main+0x9262cc(variant, C string)
   makes it hold a string (the Details screen's timer is filled the same way, runtime/native_ui_adapter.c
   details_status_apply), main+0x926214 releases it. A variant points at itself (+0x20) and the game copies the
   request when it takes it, so the request is built in place in our own memory and released after the call. The
   squad screen passes message ids instead (main+0x9262a0); with strings our words need no row of the game's tables.
   The answer is read as the squad screen reads it: main+0x92a0d4(manager) is 0 while the window is open, then the
   number of the button counted from 1, or -1 for B; main+0x92a0a4(manager) lets go of the window and its answer.

   The toast is the game's notice toast with our text in its row: runtime/native_ui_adapter.c rt_native_ui_toast_show.

   The map. The map screen's Fast Travel is the action main+0x7bb5a4(action object, destination), reached through
   the action object's vtable (slot at main+0x1c7a3f0) when the player confirms "A Fast Travel" on a site: it calls
   main+0x562ba8(destination, &reason) (the availability check main+0x562be0, then the original warp main+0x128bc0),
   and when that began it plays the confirm sound and sends the map screen its close event; when it was refused it
   shows the reason as a toast. xcx_coop_travel_ui_map_confirm sits at its entry.

   These are the game's own widgets, drawn by the game, as AGENTS.md asks for game screens. */
#include "coop_travel_request_ui.h"
#include "coop_map_markers.h"
#include "coop_native_fast_travel.h"
#include "cfg.h"
#include "host.h"
#include "input.h"
#include "input_map.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MAIN(x) (MOD_MAIN_BASE + UINT64_C(x))
#define HOST(x) ((uint64_t)(uintptr_t)(x))

int rt_native_ui_toast_show(Cpu *c, const char *text);   /* runtime/native_ui_adapter.c */
void rt_native_ui_toast_service(void);

static int rd(uint64_t p, void *out, size_t n) {
    return p >= 0x10000 && p < RT_ADDRESS_LIMIT && n <= RT_ADDRESS_LIMIT - p && plat_mem_read(p, out, n);
}
static uint64_t ptr(uint64_t p) { uint64_t v = 0; return rd(p, &v, 8) && v >= 0x10000 && !(v & 7) ? v : 0; }

/* A game call from the tick or a hook, with the registers and the host's float state put back after it. */
static uint64_t call(Cpu *c, uint64_t fn, int n, uint64_t a, uint64_t b) {
    Cpu saved = *c;
#if defined(__aarch64__)
    uint64_t fpcr = rt_get_fpcr(), fpsr = rt_get_fpsr();
#else
    unsigned mxcsr = __builtin_ia32_stmxcsr();
#endif
    c->sp = (c->sp - 0x100) & ~UINT64_C(15);   /* our own room below the caller's frame */
    uint64_t result = rt_call(c, fn, n, a, b);
    *c = saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr); rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return result;
}

static uint64_t call4(Cpu *c, uint64_t fn, uint64_t a, uint64_t b, uint64_t d, uint64_t e) {
    Cpu saved = *c;
#if defined(__aarch64__)
    uint64_t fpcr = rt_get_fpcr(), fpsr = rt_get_fpsr();
#else
    unsigned mxcsr = __builtin_ia32_stmxcsr();
#endif
    c->sp = (c->sp - 0x100) & ~UINT64_C(15);
    uint64_t result = rt_call(c, fn, 4, a, b, d, e);
    *c = saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr); rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return result;
}

/* Copies a guest C string of printable ASCII into out; 0 (out empty) when it is missing, empty, longer than cap - 1
   or holds anything else (a name in another script: the caller words its text without it). */
static int ascii_copy(uint64_t p, char *out, size_t cap) {
    char text[64] = {0};
    out[0] = 0;
    if (!p || cap < 2 || !rd(p, text, sizeof text - 1)) return 0;
    size_t n = strnlen(text, sizeof text);
    if (!n || n >= cap) return 0;
    for (size_t i = 0; i < n; i++) if (text[i] < 32 || text[i] > 126) return 0;
    memcpy(out, text, n + 1);
    return 1;
}

/* The name of a fast travel destination as the map shows it ("FN Site 103"). The destination is a row of
   FLD_SkipTravel. Names are rows of fieldnamelist_ms, whose name cell is the text; the table by name is main+0xc7554
   and a cell main+0x3ddfe4(table, column, row, type), with type 2 for a 16-bit number and 7 for text.
   - The map's place window (main+0x3868a0) names a row of FLD_Location by its Loc_name cell. The place's fast travel
     destination is its SkipTravel_id cell (main+0x387120), so the place is the first FLD_Location row with that
     destination. A table's rows run from the number at +0x10 of the table for the count at +0xc, as the place
     window walks them.
   - No such place: FLD_SkipTravel's own loc_name cell, the way the game's location banner gets it (main+0xcba08). For
     an FN site that is the landmark around it ("Green Threshold" for FN Site 103), so it comes second.
   The names are the main module's own strings, checked before use. */
enum { MAX_PLACE_ROWS = 4096 };
int xcx_coop_travel_ui_place_name(Cpu *c, unsigned destination, char *out, size_t cap) {
    static const struct { uint32_t at; const char *text; } names[] = {
        {0x17b4e8f, "FLD_SkipTravel"}, {0x177f349, "fieldnamelist_ms"}, {0x177706f, "loc_name"}, {0x17c9707, "name"},
        {0x178f84e, "FLD_Location"}, {0x17e68b0, "Loc_name"}, {0x17de0c8, "SkipTravel_id"}};
    if (!out || !cap) return 0;
    out[0] = 0;
    if (!c || !destination || destination > 0xffff) return 0;
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++)
        if (memcmp((const void *)(uintptr_t)(MOD_MAIN_BASE + names[i].at), names[i].text, strlen(names[i].text) + 1)) return 0;
    uint64_t list = call(c, MAIN(0xc7554), 1, MAIN(0x177f349), 0);
    if (!list) return 0;
    uint64_t places = call(c, MAIN(0xc7554), 1, MAIN(0x178f84e), 0);
    uint32_t first = 0, count = 0;
    if (places && plat_mem_read(places + 0x10, &first, 4) && plat_mem_read(places + 0xc, &count, 4) &&
        count <= MAX_PLACE_ROWS && first <= 0xffff)
        for (uint32_t row = first; row < first + count; row++) {
            if (((unsigned)call4(c, MAIN(0x3ddfe4), places, MAIN(0x17de0c8), row, 2) & 0xffff) != destination) continue;
            unsigned message = (unsigned)call4(c, MAIN(0x3ddfe4), places, MAIN(0x17e68b0), row, 2) & 0xffff;
            if (message && ascii_copy(call4(c, MAIN(0x3ddfe4), list, MAIN(0x17c9707), message, 7), out, cap)) return 1;
            break;
        }
    uint64_t travel = call(c, MAIN(0xc7554), 1, MAIN(0x17b4e8f), 0);
    if (!travel) return 0;
    unsigned message = (unsigned)call4(c, MAIN(0x3ddfe4), travel, MAIN(0x177706f), destination, 2) & 0xffff;
    if (!message) return 0;
    return ascii_copy(call4(c, MAIN(0x3ddfe4), list, MAIN(0x17c9707), message, 7), out, cap);
}

/* This game's player's name: the game data's avatar, *(main+0x1dc1408) + 0xf8, starts with it (at most 31 bytes; the
   online squad record main+0x4e742c copies it from there). */
int xcx_coop_travel_ui_own_name(char *out, size_t cap) {
    if (!out || !cap) return 0;
    out[0] = 0;
    uint64_t data = ptr(MAIN(0x1dc1408));
    return data ? ascii_copy(data + 0xf8, out, cap) : 0;
}

static uint64_t message_manager(void) {
    uint64_t holder = ptr(MAIN(0x1d54e40)), slot = holder ? ptr(holder) : 0;
    return slot;
}

/* ---- the pad while the window is up ----
   The game's choice window does not take the pad away from what is under it: each of the game's screens stops
   reading it by its own state while it waits for an answer (the squad screen's states 0xb and 0xe), and in the field
   nothing stops at all. With our window up over the field or the map the stick moved the cursor in the window, the
   map's cursor and the player's character at once, and B closed the window and the map. Much of the game reads the
   pad record directly (the player's movement among it), so there is no one function of the game to answer for.

   So while our window is up the game gets no input at all (runtime/input.c input_lease, renewed by the tick for
   LEASE_MS at a time, so it ends by itself when the tick stops; afterwards nothing until every button is released,
   so the A or B that answered the window does not reach the field), and the window gets the pad from us. Its input
   is main+0x8cd234: it calls the menus' two readers, main+0x40ba84(0) for the repeating presses (return address
   main+0x8cd24c) and then main+0x40b93c(0) for the new presses (return address main+0x8cd258), and acts on these
   bits: 0x1000 up, 0x4000 down (the stick's directions are 0x1000000 and 0x4000000), 4 A, 2 B (B stores -1, the
   answer main+0x92a0d4 reads). The hook at the entry of the two readers answers those two calls from the pad as
   the host reads it (input_poll_ui); every other caller, and every call while no window of ours is up, runs the
   original. A window is never left up longer than WINDOW_MAX_MS: then it is closed as if B had been pressed. */
enum { TICK_FRESH_MS = 1000, WINDOW_MAX_MS = 45000, LEASE_MS = 500, REPEAT_FIRST_MS = 400, REPEAT_NEXT_MS = 120 };
enum { PAD_B = 2, PAD_A = 4, PAD_UP = 0x1000, PAD_DOWN = 0x4000 };
static atomic_uint gate_on;                /* the serial of our window while it is up, 0 while none is */
static atomic_uint_fast64_t tick_ms;       /* the session's tick ran at this time */
static uint64_t window_opened_ms;
static unsigned window_serial;

static int tick_fresh(void) {
    uint64_t at = atomic_load_explicit(&tick_ms, memory_order_relaxed);
    return at && plat_now_ms() - at <= TICK_FRESH_MS;
}
static void gate_set(int on) {
    if (on && !++window_serial) window_serial = 1;
    atomic_store_explicit(&gate_on, on ? window_serial : 0, memory_order_release);
    input_lease(on ? plat_now_ns() + LEASE_MS * UINT64_C(1000000) : 0);
}

static uint32_t pad_now(void) {
    uint64_t b = 0; int32_t stick[4];
    input_poll_ui(&b, &stick[0], &stick[1], &stick[2], &stick[3]);
    return (b & (UINT64_C(1) << B_A) ? PAD_A : 0) | (b & (UINT64_C(1) << B_B) ? PAD_B : 0) |
           (b & (UINT64_C(1) << B_UP | UINT64_C(1) << B_SL_UP) ? PAD_UP : 0) |
           (b & (UINT64_C(1) << B_DOWN | UINT64_C(1) << B_SL_DOWN) ? PAD_DOWN : 0);
}

/* Entry of main+0x40b93c and main+0x40ba84. Only the window's update calls with these return addresses, once a
   frame each, the repeating presses first. What was held when the window opened counts only after its release. */
int xcx_coop_travel_ui_pad_reader(Cpu *c) {
    static struct { unsigned serial; int armed; uint32_t held, pressed, repeated; uint64_t repeat_ms; } pad;
    uint64_t lr = c->x[30];
    if (lr != MAIN(0x8cd24c) && lr != MAIN(0x8cd258)) return 0;
    unsigned serial = atomic_load_explicit(&gate_on, memory_order_acquire);
    if (!serial || !tick_fresh()) return 0;
    if (serial != pad.serial) { memset(&pad, 0, sizeof pad); pad.serial = serial; }
    if (lr == MAIN(0x8cd24c)) {
        uint32_t now = pad_now(), vertical = now & (PAD_UP | PAD_DOWN);
        uint64_t ms = plat_now_ms();
        if (!pad.armed) { pad.armed = !now; pad.held = now; pad.pressed = pad.repeated = 0; }
        else {
            pad.pressed = pad.repeated = now & ~pad.held;
            if (vertical && vertical == (pad.held & (PAD_UP | PAD_DOWN))) {
                if (ms >= pad.repeat_ms) { pad.repeated |= vertical; pad.repeat_ms = ms + REPEAT_NEXT_MS; }
            } else if (vertical) pad.repeat_ms = ms + REPEAT_FIRST_MS;
            pad.held = now;
        }
        c->x[0] = pad.repeated;
    } else c->x[0] = pad.pressed;
    return 1;
}

/* ---- the choice window ---- */
enum { BUTTONS_MAX = 3, REQUEST_BYTES = 0x340, BUTTON_BYTES = 0x68, VARIANT_BYTES = 0x30 };
enum { OWNER_NONE, OWNER_CALLER, OWNER_MAP };
static _Alignas(16) uint8_t request[REQUEST_BYTES];
static char question[XCX_TRAVEL_UI_TEXT_MAX + 1], labels[BUTTONS_MAX][XCX_TRAVEL_UI_LABEL_MAX + 1];
static int window_owner;   /* who opened the window that is up now */

static int text_ok(const char *s, size_t max, int lines) {
    size_t n = s ? strlen(s) : 0;
    if (!n || n > max) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (!(ch >= 0x20 && ch <= 0x7e) && !(lines && ch == '\n')) return 0;
    }
    return 1;
}

static void variant_text(Cpu *c, uint8_t *variant, const char *text) {
    (void)call(c, MAIN(0x926058), 1, HOST(variant), 0);
    if (text) (void)call(c, MAIN(0x9262cc), 2, HOST(variant), HOST(text));
}

/* Builds the request and hands it to the game. The texts are copied first: the variants point at our copies. */
static int window_open(Cpu *c, int owner, const char *text, const char *const *button, unsigned count) {
    if (window_owner != OWNER_NONE || count < 1 || count > BUTTONS_MAX || !text_ok(text, XCX_TRAVEL_UI_TEXT_MAX, 1)) return 0;
    for (unsigned i = 0; i < count; i++)
        if (!text_ok(button[i], XCX_TRAVEL_UI_LABEL_MAX, 0)) return 0;
    uint64_t manager = message_manager(), vtable_slot = ptr(MAIN(0x1d5cf80));
    if (!manager || !vtable_slot) return 0;
    snprintf(question, sizeof question, "%s", text);
    memset(request, 0, sizeof request);
    uint64_t vtable = vtable_slot + 0x10, n = count;
    memcpy(request, &vtable, 8);
    for (unsigned i = 0; i < count; i++) {
        uint8_t *b = request + 8 + i * BUTTON_BYTES;
        snprintf(labels[i], sizeof labels[i], "%s", button[i]);
        variant_text(c, b, labels[i]);
        variant_text(c, b + VARIANT_BYTES, NULL);
        memset(b + 0x64, 0xff, 4);
    }
    memcpy(request + 0x2e0, &n, 8);
    variant_text(c, request + 0x2e8, question);
    request[0x328] = 1; request[0x32a] = 1; request[0x32b] = 1;
    (void)call(c, MAIN(0x929fdc), 2, manager, HOST(request));
    (void)call(c, MAIN(0x926214), 1, HOST(request + 0x2e8), 0);
    for (unsigned i = 0; i < count; i++) {
        (void)call(c, MAIN(0x926214), 1, HOST(request + 8 + i * BUTTON_BYTES), 0);
        (void)call(c, MAIN(0x926214), 1, HOST(request + 8 + i * BUTTON_BYTES + VARIANT_BYTES), 0);
    }
    window_owner = owner;
    window_opened_ms = plat_now_ms();
    gate_set(1);
    return 1;
}

/* 0 while the window is open; else the button counted from 1, or -1 for B. The game lets go of the window. */
static int window_poll(Cpu *c) {
    uint64_t manager = message_manager();
    if (!manager) { window_owner = OWNER_NONE; gate_set(0); return -1; }   /* the game dropped its manager: no window is left */
    int answer = (int32_t)call(c, MAIN(0x92a0d4), 1, manager, 0);
    if (!answer && plat_now_ms() - window_opened_ms > WINDOW_MAX_MS) answer = -1;   /* left open too long: as B */
    if (!answer) return 0;
    (void)call(c, MAIN(0x92a0a4), 1, manager, 0);
    window_owner = OWNER_NONE;
    gate_set(0);
    return answer;
}

static void window_close(Cpu *c) {
    uint64_t manager = message_manager();
    if (manager) (void)call(c, MAIN(0x92a0a4), 1, manager, 0);
    window_owner = OWNER_NONE;
    gate_set(0);
}

int xcx_coop_travel_ui_ask(Cpu *c, const char *text, const char *first, const char *second) {
    const char *const button[2] = {first, second};
    if (!c || !window_open(c, OWNER_CALLER, text, button, 2)) return 0;
    rt_log("co-op travel ui: choice window opened (%zu characters)", strlen(text));
    return 1;
}

int xcx_coop_travel_ui_answer(Cpu *c) {
    if (!c || window_owner != OWNER_CALLER) return XCX_TRAVEL_UI_NONE;
    int answer = window_poll(c);
    if (!answer) return XCX_TRAVEL_UI_OPEN;
    rt_log("co-op travel ui: choice window answered %d", answer);
    return answer == 1 ? XCX_TRAVEL_UI_FIRST : answer == 2 ? XCX_TRAVEL_UI_SECOND : XCX_TRAVEL_UI_BACK;
}

void xcx_coop_travel_ui_withdraw(Cpu *c) {
    if (!c || window_owner != OWNER_CALLER) return;
    window_close(c);
    rt_log("co-op travel ui: choice window withdrawn");
}

int xcx_coop_travel_ui_toast(Cpu *c, const char *text) {
    if (!c) return -1;
    int shown = rt_native_ui_toast_show(c, text);
    if (shown == 1) rt_log("co-op travel ui: toast shown (%zu characters)", strlen(text));
    return shown;
}

/* ---- the map's Fast Travel ---- */
static uint64_t held_action;      /* the map's action object whose travel is held, 0 = none */
static uint64_t held_vtable;      /* its vtable word when it was held */
static unsigned held_destination;
static int passing;               /* our own call of the action: the hook lets it through */
static int party_waiting;         /* "with the party" was picked and not yet taken */
static unsigned party_destination;

/* The held action object belongs to the map screen: it is used only while that screen still runs (its view's
   per-frame update, coop_map_markers.c xcx_coop_map_markers_map, ran within MAP_OPEN_MS) and the object still looks
   as it did. A map the player closed meanwhile leaves the travel to the original's plain call. */
enum { MAP_OPEN_MS = 500 };
static int action_alive(void) {
    uint64_t vtable = 0, seen = xcx_coop_map_markers_map_seen_ms();
    return held_action && seen && plat_now_ms() - seen <= MAP_OPEN_MS && rd(held_action, &vtable, 8) && vtable == held_vtable &&
           ptr(held_action + 8);
}

int xcx_coop_travel_ui_map_confirm(Cpu *c) {
    if (!c || passing) return 0;
    if (!tick_fresh()) return 0;   /* no session, so no party to ask about: the map travels as it always does */
    if (window_owner != OWNER_NONE) { c->x[0] = 0; return 1; }   /* a question is up: this press is not a travel */
    uint64_t action = c->x[0];
    unsigned destination = (unsigned)(c->x[1] & 0xffff);
    static uint32_t reason;
    reason = 0;
    /* The original's own check first: a travel it would refuse is left to it, with its own reason toast. */
    if (!(call(c, MAIN(0x562be0), 2, destination, HOST(&reason)) & 1)) return 0;
    static const char *const button[3] = {"Travel alone", "Ask the party", "Cancel"};
    if (!window_open(c, OWNER_MAP, "Fast travel alone, or ask the party to come along?", button, 3)) return 0;
    held_action = action;
    held_vtable = 0;
    (void)rd(action, &held_vtable, 8);
    held_destination = destination;
    rt_log("co-op travel ui: map fast travel to destination %u held behind the choice window", destination);
    c->x[0] = 0;
    return 1;
}

int xcx_coop_travel_ui_party_choice(unsigned *destination) {
    if (!party_waiting) return 0;
    party_waiting = 0;
    if (destination) *destination = party_destination;
    return 1;
}

int xcx_coop_travel_ui_travel(Cpu *c, unsigned destination) {
    if (!c || !destination || destination > 0xffff) return 0;   /* the original takes 0 for a place too: never by mistake */
    int began;
    if (action_alive() && destination == held_destination) {
        uint64_t action = held_action;
        held_action = 0;
        passing = 1;
        began = (int)(call(c, MAIN(0x7bb5a4), 2, action, destination) & 1);
        passing = 0;
        rt_log("co-op travel ui: the map's own fast travel to destination %u %s", destination, began ? "began" : "was refused by the original");
    } else {
        static uint32_t reason;
        reason = 0;
        held_action = 0;
        began = (int)(call(c, MAIN(0x562ba8), 2, destination, HOST(&reason)) & 1);
        rt_log("co-op travel ui: fast travel to destination %u without the map %s (reason %u)", destination,
               began ? "began" : "was refused by the original", reason);
    }
    return began;
}

int xcx_coop_travel_ui_travel_held(Cpu *c, unsigned destination) {
    if (!c || !destination || !action_alive() || destination != held_destination) return 0;
    return xcx_coop_travel_ui_travel(c, destination);
}

static void map_tick(Cpu *c) {
    if (window_owner != OWNER_MAP) return;
    int answer = window_poll(c);
    if (!answer) return;
    unsigned destination = held_destination;
    if (answer == 1) {
        rt_log("co-op travel ui: map choice: alone, destination %u", destination);
        (void)xcx_coop_travel_ui_travel(c, destination);
    } else if (answer == 2) {
        party_waiting = 1;
        party_destination = destination;
        rt_log("co-op travel ui: map choice: with the party, destination %u", destination);
    } else {
        held_action = 0;
        rt_log("co-op travel ui: map choice: cancelled (answer %d)", answer);
    }
}

/* ---- Test aid ----
   A game started with test_travel_file = <path> (the file runtime/coop_native_fast_travel.c
   xcx_native_test_travel_tick reads) also takes these lines, once a second, each with a serial that must grow:
       <serial> ask <text>        the choice window with Yes and No ("\n" in the text is a line break)
       <serial> withdraw          closes it
       <serial> toast <text>      the toast
       <serial> party <id>        as if the player had picked "Ask the party" for fast travel destination <id> on
                                  the map (for destinations the test cannot reach by moving the map's cursor)
       <serial> places            logs every place of FLD_Location that has a fast travel destination, with its
                                  name (xcx_coop_travel_ui_place_name)
   The answer and an "Ask the party" pick belong to coop_travel_request.c, which reads them. Without the setting
   this does nothing. */
static void test_places(Cpu *c) {
    uint64_t places = call(c, MAIN(0xc7554), 1, MAIN(0x178f84e), 0);
    uint32_t first = 0, count = 0;
    if (memcmp((const void *)(uintptr_t)(MOD_MAIN_BASE + 0x178f84e), "FLD_Location", 13) ||
        memcmp((const void *)(uintptr_t)(MOD_MAIN_BASE + 0x17de0c8), "SkipTravel_id", 14) || !places ||
        !plat_mem_read(places + 0x10, &first, 4) || !plat_mem_read(places + 0xc, &count, 4) || count > MAX_PLACE_ROWS)
        return;
    for (uint32_t row = first; row < first + count; row++) {
        unsigned destination = (unsigned)call4(c, MAIN(0x3ddfe4), places, MAIN(0x17de0c8), row, 2) & 0xffff;
        char name[64];
        if (destination && xcx_coop_travel_ui_place_name(c, destination, name, sizeof name))
            rt_log("co-op travel ui: TEST AID place %u: destination %u \"%s\"", row, destination, name);
    }
}
static void test_tick(Cpu *c, unsigned role) {
    static const char *path; static int looked; static uint64_t last_ms; static unsigned long long handled;
    if (!looked) { looked = 1; path = cfg_get("XCX_TEST_TRAVEL_FILE"); }
    if (!path || !*path) return;
    uint64_t now = plat_now_ms();
    if (now - last_ms < 1000) return;
    last_ms = now;
    FILE *file = fopen(path, "rb");
    if (!file) return;
    char text[4096]; size_t n = fread(text, 1, sizeof text - 1, file); fclose(file); text[n] = 0;
    /* Lines left from an earlier run are skipped, as in coop_native_fast_travel.c xcx_native_test_travel_tick. */
    { static int primed; if (!primed) { primed = 1; handled = xcx_test_travel_newest_serial(text); return; } }
    for (char *line = text; line && *line;) {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        size_t len = strlen(line);
        if (len && line[len - 1] == '\r') line[len - 1] = 0;
        unsigned long long serial = 0; int at = 0; char word[16] = "";
        if (sscanf(line, "%llu %15s %n", &serial, word, &at) >= 2 && serial > handled) {
            char *rest = line + at;
            for (char *p = rest; (p = strstr(p, "\\n")) != NULL;) { *p = '\n'; memmove(p + 1, p + 2, strlen(p + 2) + 1); }
            int known = 1;
            if (!strcmp(word, "ask")) rt_log("co-op travel ui: TEST AID role %u request %llu: ask returned %d", role, serial, xcx_coop_travel_ui_ask(c, rest, "Yes", "No"));
            else if (!strcmp(word, "withdraw")) xcx_coop_travel_ui_withdraw(c);
            else if (!strcmp(word, "party")) { party_destination = (unsigned)strtoul(rest, NULL, 10); party_waiting = party_destination != 0; }
            else if (!strcmp(word, "places")) test_places(c);
            else if (!strcmp(word, "toast")) rt_log("co-op travel ui: TEST AID role %u request %llu: toast returned %d", role, serial, xcx_coop_travel_ui_toast(c, rest));
            else known = 0;
            if (known) handled = serial;
        }
        line = end ? end + 1 : NULL;
    }
}

void xcx_coop_travel_ui_tick(Cpu *c, unsigned role) {
    if (!c) return;
    atomic_store_explicit(&tick_ms, plat_now_ms(), memory_order_relaxed);
    if (window_owner != OWNER_NONE) input_lease(plat_now_ns() + LEASE_MS * UINT64_C(1000000));   /* the window keeps the pad */
    rt_native_ui_toast_service();
    map_tick(c);
    test_tick(c, role);
}
