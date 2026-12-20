/* Online co-op: the other human players on the field minimap, drawn as the game's own player arrow in their own
   color and turned with their facing.

   The minimap already gives every party member but the leader an icon: its party updater (main+0x87fe00, called by
   the per-frame icon pass main+0x87e9ec with x0 = the minimap HUD object) walks party slots 0..3, skips the leader
   (HUD+0x1d8), keeps the slots whose party entry has +0xdb6 set, and keeps a pointer to one 0x90-byte record for each in the
   vector HUD+0x9e0..+0x9e8 (main+0x87fffc loads each element as a pointer): +0x80 the entry's id (+0xdc4), +0x78 the icon object (class ctor main+0x689574, "mc_IconQuest").
   The other player holds one of those slots here (coop_native_player_flow.c, xcx_native_player_flow_slot), so the
   game already places, moves and removes an icon for them. This file runs right after that updater (the site is the
   entry of the next updater, main+0x883220, with the same x0) and changes only that one icon:

   - its picture: the pattern of the pane "rect_IconQuest" under "mc_IconQuest" (main+0x55fec0), which the icon's
     ctor sets to 3, the party dot; pattern 0 is the player arrow. (The icon object's +0x40 method, which the ctor
     gives main+0x564724(3), is not the picture: main+0x915448 stores it in the root node's +0xe8, the draw order
     that main+0xa25664 hands to the draw call.)
   - its angle: main+0x688f58, the icon object's rotation in degrees (the generic one, which the game never calls for
     party icons), from the slot's party entry +0xd70 (the facing the party refresh main+0x416e98 derives from the
     actor, the same value the leader's arrow reads);
   - its color: the icon's multiply color (node+0x120, main+0xa1cec4) and additive color (node+0x130,
     main+0xa1cecc), written every frame because the party updater's alpha write (main+0x55f7d4) writes the whole
     multiply color each frame.

   Node fields, per buffer slot (node + slot*0x40): +0x100 position, +0x108 rotation, +0x10c scale (the icon's
   +0x28 method, main+0x688fa8), +0x114 a second pair that main+0x87fe00 sets to 0.5, 0.5 (the icon's +0x30 method,
   main+0x688ff8; not the scale), +0x120 multiply color, +0x130 additive color.

   The map screen draws no party members, so there the other player gets a marker of their own, built the way the
   game builds the player's (xcx_coop_map_markers_map, below).

   This is the game's own widget drawn by the game, as AGENTS.md asks for game screens: nothing is drawn by the host. */
#include "coop_map_markers.h"
#include "host.h"
#include "layout.h"
#include "coop_native_player_flow.h"
#include "platform/platform.h"
#include "coop_native_session_transport.h"
#include <stdatomic.h>
#include <string.h>
#define MAIN(x) (MOD_MAIN_BASE + UINT64_C(x))


static int rd(uint64_t p, void *out, size_t n) {
    return p >= 0x10000 && p < RT_ADDRESS_LIMIT && n <= RT_ADDRESS_LIMIT - p && plat_mem_read(p, out, n);
}
static uint64_t ptr(uint64_t p) { uint64_t v = 0; return rd(p, &v, 8) && v >= 0x10000 && !(v & 7) ? v : 0; }

/* A game call from the hook, with the registers and the host's float state put back after it. f, when not NULL,
   holds the s0..s3 arguments. */
static uint64_t call(Cpu *c, uint64_t fn, int n, uint64_t a, uint64_t b, uint64_t d, const float *f, int nf) {
    Cpu saved = *c;
#if defined(__aarch64__)
    uint64_t fpcr = rt_get_fpcr(), fpsr = rt_get_fpsr();
#else
    unsigned mxcsr = __builtin_ia32_stmxcsr();
#endif
    for (int i = 0; i < nf; i++) { uint32_t bits; memcpy(&bits, &f[i], 4); c->v[i] = bits; }
    c->sp = (c->sp - 0x100) & ~UINT64_C(15);   // our own room below the caller's frame
    uint64_t result = rt_call(c, fn, n, a, b, d);
    *c = saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr); rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return result;
}

/* The same for a game function that returns a struct through x8. */
static uint64_t call8(Cpu *c, uint64_t fn, uint64_t x8, uint64_t a, uint64_t b) {
    uint64_t keep = c->x[8];
    c->x[8] = x8;
    uint64_t result = call(c, fn, 2, a, b, 0, NULL, 0);
    c->x[8] = keep;
    return result;
}

/* Each other player's color by the party slot they hold here: orange, green, magenta (multiply, then additive). */
static const float MULTIPLY[4][4] = {{1, 1, 1, 1}, {0.15f, 0.35f, 0.25f, 1}, {0.2f, 0.9f, 0.25f, 1}, {0.75f, 0.2f, 0.9f, 1}};
static const float ADD[4][3] = {{0, 0, 0}, {0.85f, 0.45f, 0.0f}, {0.05f, 0.25f, 0.0f}, {0.35f, 0.0f, 0.35f}};

static uint64_t party_entry(unsigned slot) {
    uint64_t holder = ptr(MAIN(0x1d55158));             // the GOT entry main+0x87fe2c reads: the party list's owner
    uint64_t owner = holder ? ptr(holder) : 0;
    return owner && slot < 4 ? owner + 0x1d240 + (uint64_t)slot * 0xdd0 : 0;
}

int xcx_coop_map_markers_minimap(Cpu *c) {
    static uint64_t styled_icon;     // the icon object last given the arrow picture
    static unsigned reports;
    unsigned slot = xcx_native_player_flow_slot();
    uint64_t hud = c->x[0], entry = party_entry(slot);
    if (!slot || slot > 3 || !hud || !entry) return 0;
    uint8_t present = 0; uint16_t id = 0; float yaw = 0, pos[3] = {0}, origin[2] = {0};
    if (!rd(entry + 0xdb6, &present, 1) || !rd(entry + 0xdc4, &id, 2) || !rd(entry + 0xd70, &yaw, 4) ||
        !rd(entry + 0xd50, pos, sizeof pos) || !rd(hud + 0x160, origin, sizeof origin)) return 0;
    /* The record for this slot. The id alone is not enough: it reads 0 at times, and more than one member could hold
       the same id. So the record must also be where this slot's member stands: this frame the party updater copied
       the entry's position (+0xd50) into the record's +0x40..+0x48 and took HUD+0x160/+0x164 off x and z
       (main+0x880038..0x880078), and this hook runs right after it. */
    uint64_t begin = ptr(hud + 0x9e0), end = ptr(hud + 0x9e8), icon = 0;
    unsigned count = begin && end > begin && end - begin <= 8 * 16 ? (unsigned)((end - begin) / 8) : 0;
    for (unsigned i = 0; i < count; i++) {
        uint64_t record = ptr(begin + 8 * (uint64_t)i);
        uint16_t rid = 0; float at[3];
        if (!record || !rd(record + 0x80, &rid, 2) || rid != id || !rd(record + 0x40, at, sizeof at)) continue;
        float dx = at[0] - (pos[0] - origin[0]), dz = at[2] - (pos[2] - origin[1]);
        if (dx * dx + dz * dz < 0.01f) { icon = ptr(record + 0x78); break; }
    }
    /* One line whenever what the hook sees changes, so a test shows each step without flooding the log. */
    static unsigned last_state = ~0u;
    unsigned state = slot | present << 2 | count << 3 | (icon != 0) << 8;
    if (state != last_state && reports < 64) {
        last_state = state;
        reports++;
        rt_log("co-op map: minimap slot %u present %u id %u yaw %.0f; %u party icons; %s", slot, present, id, yaw,
               count, icon ? "the other player's icon found" : "no icon for them");
    }
    if (!icon) return 0;
    /* The picture: the pattern of the pane "rect_IconQuest" under "mc_IconQuest", set the way the icon's ctor
       (main+0x689574) sets the party one (pattern 3): main+0x55f050 makes the handle of the named child (result
       through x8), main+0x55fec0 sets the pattern of the named pane under it. */
    /* Once per icon, and again every second: the game may tear an icon down and make a new one at the same
       address (main+0x87fe00 does when the party changes), and that one starts with the party dot again. */
    static uint64_t styled_ms;
    uint64_t now = plat_now_ms();
    if ((icon != styled_icon || now - styled_ms >= 1000) && rt_dispatch_lookup(MAIN(0x55fec0))) {
        uint64_t sub = c->sp - 0x60;
        memset((void *)(uintptr_t)sub, 0, 16);
        (void)call8(c, MAIN(0x55f050), sub, icon + 8, MAIN(0x17b5951));          // "mc_IconQuest"
        (void)call(c, MAIN(0x55fec0), 3, sub, MAIN(0x17b9c1c), 0, NULL, 0);        // "rect_IconQuest", pattern 0: the arrow
        if (icon != styled_icon) rt_log("co-op map: the other player's minimap icon shows the player arrow");
        styled_ms = now;
    }
    /* The icon pane's node, as main+0x688f58 finds it: main+0x55f20c on the object's handle at +8. */
    uint64_t node = rt_dispatch_lookup(MAIN(0x55f20c)) ? call(c, MAIN(0x55f20c), 1, icon + 8, 0, 0, NULL, 0) : 0;
    if (node) {
        uint64_t holder = c->sp - 0x40, color = c->sp - 0x30;   // free stack above call()'s own room
        {   /* every frame: the game's own alpha write (main+0x55f7d4) rewrites the whole color */
            memcpy((void *)(uintptr_t)holder, &node, 8);
            memcpy((void *)(uintptr_t)color, MULTIPLY[slot], 16);
            (void)call(c, MAIN(0xa1cec4), 2, holder, color, 0, NULL, 0);
            memcpy((void *)(uintptr_t)holder, &node, 8);
            memcpy((void *)(uintptr_t)color, ADD[slot], 12);
            (void)call(c, MAIN(0xa1cecc), 2, holder, color, 0, NULL, 0);
        }
        float angle = yaw;
        (void)call(c, MAIN(0x688f58), 1, icon, 0, 0, &angle, 1);
    }
    styled_icon = icon;
    return 0;
}

/* The other human player on the map screen.

   The map view (the object every screen with the big map embeds; its dtor is main+0x7a56d0) keeps the player's
   marker in a fixed 0xa0-byte slot at view+0x770, built once by main+0x7abec0(view, &world position, s0 = facing):
   slot+0x30 a counted copy of the marker layout (main+0x919480(parent = [view+0xc0]+0x110, template =
   [view+0xc0]+0x58)), slot+0x60 the icon object over it (ctor main+0x6739f4, "mc_IconMap"), slot+0x40/+0x48 the
   world x and z less the map's origin (view+0xb0/+0xb4), slot+0x10 the same point in map pixels: view+0x90/+0x94
   (the map's size in pixels) over view+0xa0/+0xa4 (its size in world units), times the offset, plus half the pixel
   size. Each frame main+0x7ab570 calls main+0x7ac138(view), which asks the scroll layer at view+0x4f0 where that
   point is on screen under the present pan and zoom and moves the icon there, less half the layout's size.

   The view has no party markers and no spare slot, so this file keeps one more marker of the same kind beside it:
   the same layout copy and icon class, made with the game's own calls and held in host memory (the game's code
   reads host pointers as they are). It is made and moved at the entry of main+0x7ac138, and released at the entry
   of the view's two teardown paths, before the game lets go of the parent layout: main+0x7a6e10, which clears
   every marker of a view, and the dtor main+0x7a56d0. The marker is not entered in the scroll layer's list
   (main+0x557498), which is what the map cursor snaps to: main+0x556490 turns a map point into a screen point
   without an entry.

   The icon has two turning panes under "mc_IconMap": "rect_IconMapOn" (the icon's +0x20 method, main+0x673a70),
   which the game turns with the player's facing, and "rect_Img01" (main+0x673c3c), which it turns with the camera
   (main+0x563018). The other player's camera is not known here, so both get their facing. The colors are the
   minimap's. */
static struct {
    uint64_t view;                    // the map view the marker belongs to, 0 when there is none
    _Alignas(16) uint8_t slot[0xa0];  // only +0x30, the layout copy: what main+0x6737d4 and main+0x673814 read
    _Alignas(16) uint8_t icon[0x40];  // the icon object main+0x6739f4 constructs (0x30 bytes)
    _Alignas(16) uint8_t point[0x20]; // the map point as main+0x556490 reads it: +0 x, +4 y, +0x1c scale
    _Alignas(16) uint64_t cell[2];    // results, and the node holder of the color and layout calls
    _Alignas(16) float value[4];
} marker;
#define HOST(x) ((uint64_t)(uintptr_t)(x))

static const uint32_t MAP_CALLS[] = {0x919480, 0x55ee9c, 0x6739f4, 0x673ac8, 0x673724, 0x673a70, 0x673c3c, 0x6736cc,
                                     0x556490, 0x673814, 0x6737d4, 0x55f16c, 0xa1cec4, 0xa1cecc};

static void map_release(Cpu *c, const char *why) {
    if (!marker.view) return;
    /* The icon object owns nothing (its dtor main+0x676774 only resets vtables); the layout copy is all there is
       to give back, the way the game's own teardown does it (main+0x6737d4: one count less, destroyed at 0). */
    (void)call(c, MAIN(0x6737d4), 1, HOST(marker.slot), 0, 0, NULL, 0);
    memset(marker.slot, 0, sizeof marker.slot);
    memset(marker.icon, 0, sizeof marker.icon);
    marker.view = 0;
    rt_log("co-op map: the other player's map screen marker is released (%s)", why);
}

/* The node of a named pane under the icon's "mc_IconMap" part, as main+0x673a70 finds it. */
static uint64_t map_pane(Cpu *c, uint64_t name) {
    uint64_t pane = call(c, MAIN(0x55f16c), 2, HOST(marker.icon) + 0x20, name, 0, NULL, 0);
    return pane ? ptr(pane + 0x38) : 0;
}

/* The other player's map, from the session thread; read by the game thread here. */
static char peer_map[XCX_NATIVE_AREA_BYTES];
static atomic_flag peer_lock = ATOMIC_FLAG_INIT;
static int peer_known;

void xcx_coop_map_markers_peer_map(const char *map) {
    while (atomic_flag_test_and_set_explicit(&peer_lock, memory_order_acquire)) {}
    peer_known = map != NULL;
    if (map) memcpy(peer_map, map, sizeof peer_map);
    atomic_flag_clear_explicit(&peer_lock, memory_order_release);
}

/* The game state block main+0x1f97d90 holds the present map's name at +0x148 ("ma0201"; runtime/state_log.c). */
int xcx_coop_map_markers_own_map(char *map) {
    char name[XCX_NATIVE_AREA_BYTES] = {0};
    if (!rd(MAIN(0x1f97d90) + 0x148, name, sizeof name) || name[0] != 'm' || name[1] != 'a') return 0;
    name[sizeof name - 1] = 0;
    memcpy(map, name, sizeof name);
    return 1;
}

/* 1 when the other game has told which map its player is on and it is this game's. */
static int same_map(void) {
    char mine[XCX_NATIVE_AREA_BYTES], theirs[XCX_NATIVE_AREA_BYTES];
    while (atomic_flag_test_and_set_explicit(&peer_lock, memory_order_acquire)) {}
    int known = peer_known;
    memcpy(theirs, peer_map, sizeof theirs);
    atomic_flag_clear_explicit(&peer_lock, memory_order_release);
    theirs[sizeof theirs - 1] = 0;
    int own = xcx_coop_map_markers_own_map(mine), same = known && own && !memcmp(mine, theirs, sizeof mine);
    static int last = -1; static unsigned reports;
    if (same != last && reports < 32) {
        last = same; reports++;
        rt_log("co-op map: the map screen marker %s: this map %s, the other player's %s", same ? "may show" : "is hidden",
               own ? mine : "unknown", known ? theirs : "not received");
    }
    return same;
}

/* When the map view last ran its per-frame update, so another file can tell that the map screen is open now
   (coop_travel_request_ui.c holds the map's Fast Travel action only while it is). 0 before the first. */
static atomic_uint_fast64_t map_seen_ms;
uint64_t xcx_coop_map_markers_map_seen_ms(void) { return atomic_load_explicit(&map_seen_ms, memory_order_relaxed); }

int xcx_coop_map_markers_map(Cpu *c) {
    static int checked, usable;
    uint64_t view = c->x[0];
    atomic_store_explicit(&map_seen_ms, plat_now_ms(), memory_order_relaxed);
    if (!checked) {
        checked = usable = 1;
        for (unsigned i = 0; i < sizeof MAP_CALLS / sizeof *MAP_CALLS; i++)
            if (!rt_dispatch_lookup(MOD_MAIN_BASE + MAP_CALLS[i])) usable = 0;
        if (!usable) rt_log("co-op map: a map screen routine is missing; no marker for the other player there");
    }
    if (!usable || !view || (marker.view && marker.view != view)) return 0;   // one marker, on the view that made it
    unsigned slot = xcx_native_player_flow_slot();
    uint64_t entry = party_entry(slot), holder = ptr(view + 0xc0);
    uint8_t present = 0; float yaw = 0, pos[3] = {0}, map[10] = {0}, scale = 1, depth = 0;
    /* map[0..1] the map's size in pixels (view+0x90), map[4..5] in world units (+0xa0), map[8..9] its origin (+0xb0). */
    int want = slot >= 1 && slot <= 3 && entry && holder && rd(entry + 0xdb6, &present, 1) && present &&
               rd(entry + 0xd70, &yaw, 4) && rd(entry + 0xd50, pos, sizeof pos) && rd(view + 0x90, map, sizeof map) &&
               rd(holder + 0x888, &scale, 4) && rd(holder + 0x88c, &depth, 4) &&
               ptr(view + 0x7a0) && ptr(view + 0x800) &&        // the player's own marker stands: this map is theirs
               same_map() &&                                    // and the other player is on it too
               map[4] > 0 && map[5] > 0;
    float x = 0, y = 0;
    if (want) {   /* the game's own sum for the player (main+0x7ac04c..0x7ac0ac); it runs past the pixel size */
        x = map[0] / map[4] * (pos[0] - map[8]) + map[0] * 0.5f;
        y = map[1] / map[5] * (pos[2] - map[9]) + map[1] * 0.5f;
        /* Mira is one world with one set of coordinates (every continent is the map "ma9990"), so a player on
           another continent lands outside this continent's map picture, in their true direction from it. The
           marker stands only on the picture, with a tenth of its size to spare: the game's own sum for the player
           runs a little past the edge (4322 on a map 4098 pixels high was seen). */
        if (x < -0.1f * map[0] || x > 1.1f * map[0] || y < -0.1f * map[1] || y > 1.1f * map[1]) want = 0;
    }
    if (!want) { map_release(c, "the other player is gone, in another area or off this continent's map, or the player's own marker is gone"); return 0; }
    if (!marker.view) {
        uint64_t parent = ptr(holder + 0x110), template = ptr(holder + 0x58);
        if (!parent || !template) return 0;
        marker.cell[0] = 0;
        (void)call8(c, MAIN(0x919480), HOST(marker.cell), parent, template);    // the copy, with one count: ours
        uint64_t layout = marker.cell[0];
        if (!layout) return 0;
        memset(marker.slot, 0, sizeof marker.slot);
        memcpy(marker.slot + 0x30, &layout, 8);
        marker.view = view;
        uint64_t x3 = c->x[3];
        c->x[3] = 0;   // main+0x55ee9c(handle, layout, 0, 0): the handle of the whole layout
        (void)call(c, MAIN(0x55ee9c), 3, HOST(marker.cell), layout, 0, NULL, 0);
        c->x[3] = x3;
        (void)call(c, MAIN(0x6739f4), 2, HOST(marker.icon), HOST(marker.cell), 0, NULL, 0);
        float half[2] = {0.5f, 0.5f}, size[2] = {scale, scale};
        (void)call(c, MAIN(0x673ac8), 1, HOST(marker.icon), 0, 0, half, 2);
        (void)call(c, MAIN(0x673724), 1, HOST(marker.icon), 0, 0, size, 2);
        rt_log("co-op map: the other player (party slot %u) has a marker on the map screen", slot);
    }
    /* Every frame: where the point is on screen now, the facing, and the colors. */
    memset(marker.point, 0, sizeof marker.point);
    float one = 1;
    memcpy(marker.point, &x, 4); memcpy(marker.point + 4, &y, 4); memcpy(marker.point + 0x10, &depth, 4);
    marker.point[0x14] = 1; marker.point[0x16] = 1; memcpy(marker.point + 0x1c, &one, 4);
    (void)call8(c, MAIN(0x556490), HOST(marker.value), view + 0x500, HOST(marker.point));
    float at[2] = {marker.value[0], marker.value[1]};
    (void)call(c, MAIN(0x673814), 2, HOST(marker.slot), HOST(marker.value), 0, NULL, 0);
    at[0] -= marker.value[0] * 0.5f; at[1] -= marker.value[1] * 0.5f;
    (void)call(c, MAIN(0x6736cc), 1, HOST(marker.icon), 0, 0, at, 2);
    (void)call(c, MAIN(0x673a70), 1, HOST(marker.icon), 0, 0, &yaw, 1);
    (void)call(c, MAIN(0x673c3c), 1, HOST(marker.icon), 0, 0, &yaw, 1);
    static const uint32_t PANES[] = {0x17bdd51, 0x17bdd60};   // "rect_IconMapOn", "rect_Img01"
    for (unsigned i = 0; i < 2; i++) {
        uint64_t node = map_pane(c, MOD_MAIN_BASE + PANES[i]);
        if (!node) continue;
        marker.cell[0] = node; memcpy(marker.value, MULTIPLY[slot], 16);
        (void)call(c, MAIN(0xa1cec4), 2, HOST(marker.cell), HOST(marker.value), 0, NULL, 0);
        marker.cell[0] = node; memcpy(marker.value, ADD[slot], 12);
        (void)call(c, MAIN(0xa1cecc), 2, HOST(marker.cell), HOST(marker.value), 0, NULL, 0);
    }
    return 0;
}

int xcx_coop_map_markers_map_teardown(Cpu *c) {
    if (marker.view && marker.view == c->x[0]) map_release(c, "the map view lets go of its markers");
    return 0;
}
