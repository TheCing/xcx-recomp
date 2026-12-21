#ifndef XCX_COOP_NATIVE_ENEMY_SPEC_H
#define XCX_COOP_NATIVE_ENEMY_SPEC_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifndef XCX_NATIVE_ENEMY_SPEC_PURE
#include "cfg.h"
#include "host.h"
#endif
/* Identity of the shared scripted enemy (milestone 1, step 1). The host
   creates it through the original scripted spawn f_7000384c60 and the guest
   receives its type-4 object; both games read the same configured data id
   and level (XCX_NATIVE_ENEMY_DATA, XCX_NATIVE_ENEMY_LEVEL; default 2139 and
   28, the original test Tyrant). Maximum HP and the part count are bound from
   the enemy itself: the host from its first wire snapshot, the guest from the
   first active bootstrap publication (full HP). Until then the known values
   of the default enemy apply (106381, 3 parts); other enemies have none.

   Header-only so every module (and every test that compiles one) shares one
   state object without another source file: the definition is selectany on
   COFF and weak on ELF, so the linker keeps a single copy. Pure modules
   (no runtime services) define XCX_NATIVE_ENEMY_SPEC_PURE first: they read
   the shared state only; the session modules configure and bind it. */
/* Milestone 1 step 2: several shared enemies. Each has a slot; per-enemy
   state in every module is indexed by the current slot, which an entry point
   selects (by enemy id, actor or object) before running the single-enemy
   logic. XCX_NATIVE_ENEMY_DATA / _LEVEL take a comma-separated list, one
   entry per slot (a shorter level list repeats its last value); one entry is
   the single-enemy configuration and everything resolves to slot 0. */
/* Step 3 (natural enemies, native_natural_enemies = share): the slots after
   the configured scripted ones are natural slots. A natural slot has no
   configured identity: the host binds the data id and level of the placement
   enemy it adopts, the guest those of the host's record it receives; a slot
   restart unbinds them. */
/* V177: 48 slots (1 scripted + 47 natural); wire slot masks are 64-bit and
   the guest's native remote-actor tracking list (0x37dfec) holds 64. */
/* V270: the slot count is the original's capacity, not a choice of ours. A
   game that receives an enemy creates its actor with the original remote
   creation 0x124360, which enters it in the placement manager's list of
   remote enemies with 0x37dfec (its only caller is 0x12455c): 64 nodes at
   manager + 0xe40 (one-based), a free stack of 64 indices at + 0x1048, free
   and used counts at + 0x108c and + 0x1090. 0x37dfec takes the top of the
   free stack without testing for an empty stack, so a 65th remote enemy
   would be written through index byte 0 into the list's head. 64 mirrored
   enemies is therefore the most the receiving game can hold, and holding
   fewer (48 until V269) only left host enemies unmirrored. The slot masks
   are 64 bits wide (coop_native_enemy_wire.h). */
enum { XCX_NATIVE_ENEMY_PARTS_MAX = 16, XCX_NATIVE_ENEMY_SLOTS = 64, XCX_NATIVE_REMOTE_ENEMY_LIST = 64 };
_Static_assert(XCX_NATIVE_ENEMY_SLOTS <= XCX_NATIVE_REMOTE_ENEMY_LIST, "more slots than the original remote enemy list holds");
_Static_assert(XCX_NATIVE_ENEMY_SLOTS <= 64, "slot masks are 64-bit");
typedef struct XcxNativeEnemySpecState {
    uint16_t data;
    uint8_t level;
    int32_t bound_max;
    int bound_parts;
    uint64_t id; /* the slot's current shared enemy id (0 if none) */
    uint32_t scale; /* spawn scale: 100 for scripted enemies; natural ones bind theirs */
    int32_t bound_state; /* V168: full bank2 state (battle +0x268, wire key9); 0 = unbound */
} XcxNativeEnemySpecState;
typedef struct XcxNativeEnemySpecTable {
    int configured;
    unsigned count, current, scripted; /* slots in use; the first `scripted` are configured */
    XcxNativeEnemySpecState slot[XCX_NATIVE_ENEMY_SLOTS];
} XcxNativeEnemySpecTable;
#if defined(_WIN32)
__attribute__((selectany))
#else
__attribute__((weak))
#endif
#define XCX_NATIVE_ENEMY_SPEC_DEFAULT {2139, 28, 0, -1, 0, 100, 0}
#define XCX_NATIVE_ENEMY_SPEC_DEFAULT4 XCX_NATIVE_ENEMY_SPEC_DEFAULT, XCX_NATIVE_ENEMY_SPEC_DEFAULT, \
    XCX_NATIVE_ENEMY_SPEC_DEFAULT, XCX_NATIVE_ENEMY_SPEC_DEFAULT
XcxNativeEnemySpecTable xcx_native_enemy_spec_table = {0, 1, 0, 1, {XCX_NATIVE_ENEMY_SPEC_DEFAULT4, XCX_NATIVE_ENEMY_SPEC_DEFAULT4,
    XCX_NATIVE_ENEMY_SPEC_DEFAULT4, XCX_NATIVE_ENEMY_SPEC_DEFAULT4, XCX_NATIVE_ENEMY_SPEC_DEFAULT4, XCX_NATIVE_ENEMY_SPEC_DEFAULT4,
    XCX_NATIVE_ENEMY_SPEC_DEFAULT4, XCX_NATIVE_ENEMY_SPEC_DEFAULT4, XCX_NATIVE_ENEMY_SPEC_DEFAULT4, XCX_NATIVE_ENEMY_SPEC_DEFAULT4,
    XCX_NATIVE_ENEMY_SPEC_DEFAULT4, XCX_NATIVE_ENEMY_SPEC_DEFAULT4}};
#define xcx_native_enemy_spec_state (xcx_native_enemy_spec_table.slot[xcx_native_enemy_spec_table.current])

#ifdef XCX_NATIVE_ENEMY_SPEC_PURE
static inline void xcx_native_enemy_spec_configure(void) {}
#else
/* Parse up to SLOTS comma-separated values in [1,max]; 0 on a malformed list. */
static inline unsigned xcx_native_enemy_spec_list(const char *p, unsigned long max, unsigned long out[XCX_NATIVE_ENEMY_SLOTS]) {
    unsigned n = 0;
    if (!p || !*p) return 0;
    for (;;) {
        char *end = NULL; unsigned long v = strtoul(p, &end, 10);
        if (end == p || v == 0 || v > max || n == XCX_NATIVE_ENEMY_SLOTS) return 0;
        out[n++] = v;
        if (!*end) return n;
        if (*end != ',') return 0;
        p = end + 1;
    }
}
static inline void xcx_native_enemy_spec_configure(void) {
    XcxNativeEnemySpecTable *t = &xcx_native_enemy_spec_table;
    if (t->configured) return;
    t->configured = 1;
    unsigned long data[XCX_NATIVE_ENEMY_SLOTS], level[XCX_NATIVE_ENEMY_SLOTS];
    unsigned nd = xcx_native_enemy_spec_list(cfg_get("XCX_NATIVE_ENEMY_DATA"), 0xffff, data);
    unsigned nl = xcx_native_enemy_spec_list(cfg_get("XCX_NATIVE_ENEMY_LEVEL"), 99, level);
    t->count = t->scripted = nd ? nd : 1;
    for (unsigned i = 0; i < t->count; i++) {
        if (nd) t->slot[i].data = (uint16_t)data[i];
        if (nl) t->slot[i].level = (uint8_t)level[i < nl ? i : nl - 1];
        if (t->count > 1 || t->slot[i].data != 2139 || t->slot[i].level != 28)
            rt_log("native enemy spec: shared scripted enemy slot %u data %u level %u", i, t->slot[i].data, t->slot[i].level);
    }
    const char *natural = cfg_get("XCX_NATIVE_NATURAL_ENEMIES");
    if (natural && !strcmp(natural, "share") && t->scripted < XCX_NATIVE_ENEMY_SLOTS) {
        for (unsigned i = t->scripted; i < XCX_NATIVE_ENEMY_SLOTS; i++)
            t->slot[i] = (XcxNativeEnemySpecState){0, 0, 0, -1, 0, 0, 0};
        t->count = XCX_NATIVE_ENEMY_SLOTS;
        rt_log("native enemy spec: %u natural enemy slots after %u scripted", t->count - t->scripted, t->scripted);
    }
}
#endif
/* Number of shared enemy slots, and the current/selected slot. Select
   returns the previous slot so an entry point can restore it. */
static inline unsigned xcx_native_enemy_slots(void) { xcx_native_enemy_spec_configure(); return xcx_native_enemy_spec_table.count; }
static inline unsigned xcx_native_enemy_slot(void) { return xcx_native_enemy_spec_table.current; }
static inline unsigned xcx_native_enemy_slot_select(unsigned slot) {
    unsigned previous = xcx_native_enemy_spec_table.current;
    if (slot < XCX_NATIVE_ENEMY_SLOTS) xcx_native_enemy_spec_table.current = slot;
    return previous;
}
/* The slot holding a shared enemy id, or -1; select by id (unknown ids select
   slot 0, the single-enemy behaviour). The host records its spawned enemy,
   the guest the received one; both clear it when the slot restarts. */
static inline int xcx_native_enemy_slot_of_id(uint64_t id) {
    for (unsigned i = 0; id && i < xcx_native_enemy_spec_table.count && i < XCX_NATIVE_ENEMY_SLOTS; i++)
        if (xcx_native_enemy_spec_table.slot[i].id == id) return (int)i;
    return -1;
}
static inline unsigned xcx_native_enemy_slot_select_id(uint64_t id) {
    int s = xcx_native_enemy_slot_of_id(id);
    return xcx_native_enemy_slot_select(s < 0 ? 0u : (unsigned)s);
}
static inline void xcx_native_enemy_slot_bind_id(uint64_t id) { xcx_native_enemy_spec_state.id = id; }
/* A slot that can own traffic: slot 0 always (the one-slot behaviour), any
   other only while it holds a shared enemy. Try-each loops skip the rest. */
static inline int xcx_native_enemy_slot_active(unsigned s) {
    return s == 0 || (s < XCX_NATIVE_ENEMY_SLOTS && xcx_native_enemy_spec_table.slot[s].id);
}
/* The guest's own shared enemies (native_guest_enemies = share, coop_native_guest_enemies.c): on both games the
   slots from XCX_NATIVE_GUEST_SLOT_FIRST on hold the enemies the guest owns (copies on the host), the others the
   host's (copies on the guest). Without sharing every slot is the host's. */
enum { XCX_NATIVE_GUEST_SLOT_FIRST = 48 };
#ifdef XCX_NATIVE_ENEMY_SPEC_PURE
static inline int xcx_native_guest_enemies_shared(void) { return 0; }
#else
static inline int xcx_native_guest_enemies_shared(void) {
    const char *v = cfg_get("XCX_NATIVE_GUEST_ENEMIES");
    return v && !strcmp(v, "share");
}
#endif
static inline int xcx_native_enemy_slot_guests(unsigned s) {
    return s >= XCX_NATIVE_GUEST_SLOT_FIRST && s < XCX_NATIVE_ENEMY_SLOTS && xcx_native_guest_enemies_shared();
}
/* Natural slots (step 3). */
static inline int xcx_native_enemy_slot_natural(void) {
    xcx_native_enemy_spec_configure();
    return xcx_native_enemy_spec_table.current >= xcx_native_enemy_spec_table.scripted &&
        xcx_native_enemy_spec_table.current < xcx_native_enemy_spec_table.count;
}
static inline int xcx_native_enemy_natural_enabled(void) {
    xcx_native_enemy_spec_configure();
    return xcx_native_enemy_spec_table.count > xcx_native_enemy_spec_table.scripted;
}
/* Bind (data, level, scale) to the current natural slot, or 0 to unbind it. */
static inline void xcx_native_enemy_slot_bind_identity(uint16_t data, uint8_t level, uint32_t scale) {
    if (!xcx_native_enemy_slot_natural()) return;
    xcx_native_enemy_spec_state = (XcxNativeEnemySpecState){data, level, 0, -1, xcx_native_enemy_spec_state.id, scale, 0};
}
static inline uint32_t xcx_native_enemy_spec_scale(void) { xcx_native_enemy_spec_configure(); return xcx_native_enemy_spec_state.scale; }
static inline uint16_t xcx_native_enemy_spec_data(void) { xcx_native_enemy_spec_configure(); return xcx_native_enemy_spec_state.data; }
static inline uint8_t xcx_native_enemy_spec_level(void) { xcx_native_enemy_spec_configure(); return xcx_native_enemy_spec_state.level; }
static inline int xcx_native_enemy_spec_default(void) {
    return xcx_native_enemy_spec_data() == 2139 && xcx_native_enemy_spec_level() == 28;
}
/* Bound maximum HP, the default enemy's known value, or 0 if unknown. */
static inline int32_t xcx_native_enemy_spec_max_hp(void) {
    int32_t b = xcx_native_enemy_spec_state.bound_max;
    return b ? b : xcx_native_enemy_spec_default() ? 106381 : 0;
}
/* Bound part count (0..3), the default enemy's 3, or -1 if unknown. */
static inline int xcx_native_enemy_spec_parts(void) {
    int b = xcx_native_enemy_spec_state.bound_parts;
    return b >= 0 ? b : xcx_native_enemy_spec_default() ? 3 : -1;
}
/* HP equals the full value: the bound maximum, or any positive value while
   the maximum is still unknown (the first bind then fixes it). */
/* V168: the full bank2 state (wire key9); 100 until bound (binder below). */
static inline int32_t xcx_native_enemy_spec_full_state(void) {
    xcx_native_enemy_spec_configure();
    int32_t b = xcx_native_enemy_spec_state.bound_state;
    return b ? b : 100;
}
static inline int xcx_native_enemy_spec_full(int64_t hp) {
    int32_t max = xcx_native_enemy_spec_max_hp();
    return max ? hp == max : (hp > 0 && hp <= INT32_MAX);
}
/* A part count this enemy can have: the bound count, or 0..3 while unknown. */
static inline int xcx_native_enemy_spec_parts_ok(uint64_t count) {
    int parts = xcx_native_enemy_spec_parts();
    return parts >= 0 ? count == (uint64_t)parts : count <= XCX_NATIVE_ENEMY_PARTS_MAX;
}
#ifndef XCX_NATIVE_ENEMY_SPEC_PURE
/* The first bind wins; later binds must match. Return 1 on success. */
static inline int xcx_native_enemy_spec_bind_max(int32_t max_hp) {
    int32_t known = xcx_native_enemy_spec_max_hp();
    if (max_hp <= 0 || (known && known != max_hp)) {
        rt_log("native enemy spec: enemy max HP %d, expected %d", max_hp, known);
        return 0;
    }
    if (!xcx_native_enemy_spec_state.bound_max) {
        xcx_native_enemy_spec_state.bound_max = max_hp;
        rt_log("native enemy spec: slot %u data %u level %u max HP %d", xcx_native_enemy_slot(), xcx_native_enemy_spec_data(),
               xcx_native_enemy_spec_level(), max_hp);
    }
    return 1;
}
/* V168: the full bank2 state (battle +0x268, wire key9 +4). Every enemy
   seen before V167 held 100; a level-54 giant (data 2049) holds 300 (V167
   manual: its bootstrap was held as 'key9 state' and wedged the host's
   outbound stream). Bound from the enemy's first active record like its
   maximum HP; 100 until then. */
static inline int xcx_native_enemy_spec_bind_full_state(int64_t state) {
    int32_t b = xcx_native_enemy_spec_state.bound_state;
    /* The default scripted enemy keeps its known 100 (as its max HP). */
    int32_t known = b ? b : xcx_native_enemy_spec_default() ? 100 : 0;
    if (state < 100 || state > 100000 || (known && known != state)) {
        static unsigned reports;
        if (reports < 8) { reports++; rt_log("native enemy spec: enemy bank2 state %lld, expected %d", (long long)state, known ? known : 100); }
        return 0;
    }
    if (!b) {
        xcx_native_enemy_spec_state.bound_state = (int32_t)state;
        if (state != 100)
            rt_log("native enemy spec: slot %u data %u level %u full bank2 state %d", xcx_native_enemy_slot(),
                   xcx_native_enemy_spec_data(), xcx_native_enemy_spec_level(), (int)state);
    }
    return 1;
}
static inline int xcx_native_enemy_spec_bind_parts(uint64_t parts) {
    int known = xcx_native_enemy_spec_parts();
    if (parts > XCX_NATIVE_ENEMY_PARTS_MAX || (known >= 0 && (uint64_t)known != parts)) {
        rt_log("native enemy spec: enemy has %llu parts, expected %d (at most %d supported)",
               (unsigned long long)parts, known, XCX_NATIVE_ENEMY_PARTS_MAX);
        return 0;
    }
    if (xcx_native_enemy_spec_state.bound_parts < 0) {
        xcx_native_enemy_spec_state.bound_parts = (int)parts;
        rt_log("native enemy spec: slot %u has %u parts", xcx_native_enemy_slot(), (unsigned)parts);
    }
    return 1;
}
#endif
#endif
