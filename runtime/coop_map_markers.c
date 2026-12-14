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

   The map screen draws no party members; its arrows are not here yet.

   This is the game's own widget drawn by the game, as AGENTS.md asks for game screens: nothing is drawn by the host. */
#include "coop_map_markers.h"
#include "host.h"
#include "layout.h"
#include "coop_native_player_flow.h"
#include "platform/platform.h"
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
