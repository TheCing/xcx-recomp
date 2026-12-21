// The game reads behind the bridge recorder's enemy (xcx_bridge_enemy.h): once per game update, on the game thread at
// the update's entry (xcx_bridge_record.c xcx_bridge_frame), the party leader's target and the followed enemy, through
// the co-op observers (coop_observe.c xcx_coop_observe_enemy and xcx_coop_observe_enemy_actor; the spawn key from
// coop_enemy_identity.c xcx_coop_enemy_identity_for_actor). Those only read guest memory, check every pointer and
// handle before and after the copy, and reject what changes meanwhile; nothing here writes to the game.
//
// The party table and the handle table are the ones coop_actor.c reads (its PARTY, HANDLES and HANDLES_READY, and its
// resolve, whose handle decoding this copies). XCX DE 2.0.0 only, as the recorder is.
#include "xcx_bridge_enemy.h"
#include "coop_enemy_identity.h"
#include "coop_observe.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <string.h>

#define PARTY (MOD_MAIN_BASE + 0x1df58d0ull)          // the party: per slot (0x14 bytes from +0xc) the actor's handle
#define HANDLES (MOD_MAIN_BASE + 0x1dc1868ull)        // the actor handle table
#define HANDLES_READY (MOD_MAIN_BASE + 0x1df58c0ull)  // bit 0: the handle table is set up

static int read_at(uint64_t a, void *out, size_t size) {
    return a >= 0x10000 && a < RT_ADDRESS_LIMIT && size <= RT_ADDRESS_LIMIT - a && plat_mem_read(a, out, size);
}

static int handles_ready(void) {
    uint8_t initialized = 0;
    return read_at(HANDLES_READY, &initialized, 1) && (initialized & 1);
}

// A handle holds a 19-bit generation, a 12-bit pool index and a second-pool bit; the entry's generation must match.
// The checks of main+0x1a2dc, as coop_actor.c resolve makes them, without calling game code. 0: no live actor.
static uint64_t resolve(uint32_t handle) {
    uint32_t generation;
    uint64_t actor;
    if (!(handle & 0x7ffffu) || !handles_ready()) return 0;
    uint64_t entry = HANDLES + (uint64_t)((handle >> 19) & 0xfffu) * 0x18;
    if (handle & 0x80000000u) entry += 0x1a028;
    if (!read_at(entry + 0x20, &generation, 4) || generation != (handle & 0x7ffffu) ||
        !read_at(entry + 0x10, &actor, 8)) return 0;
    return actor;
}

static void observation(const XcxCoopEnemySnapshot *e, XbeObservation *o) {
    o->handle = e->local_handle, o->actor = e->actor;
    o->data_id = e->enemy_data_id, o->level = e->level;
    o->hp = e->hp, o->max_hp = e->max_hp, o->depleted = e->hp_depleted;
    memcpy(o->pos, e->xyz, sizeof o->pos);
}

static XbeTracker tracker;

void xcx_bridge_enemy_sample(uint64_t update, int loaded, XbrEnemy *out) {
    XbeView v = {0};
    v.loaded = loaded;
    if (loaded) {
        v.handles_ready = handles_ready();
        uint8_t party[0x54];
        uint64_t actors[4] = {0};
        if (read_at(PARTY, party, sizeof party))
            for (int i = 0; i < 4; i++) {
                uint32_t handle;
                memcpy(&handle, party + 0xc + 0x14 * i, 4);
                actors[i] = resolve(handle);
            }
        XcxCoopEnemySnapshot e;
        if (actors[0] && xcx_coop_observe_enemy(MOD_MAIN_BASE, actors[0], actors, read_at, resolve, &e))
            v.target_valid = 1, observation(&e, &v.target);
        if (tracker.track) {
            v.followed_maps = resolve(tracker.handle) == tracker.actor;
            if (v.followed_maps && xcx_coop_observe_enemy_actor(MOD_MAIN_BASE, tracker.handle, tracker.actor, actors,
                                                                read_at, resolve, &e))
                v.followed_valid = 1, observation(&e, &v.followed);
        }
    }
    xbe_step(&tracker, &v, update, out);
    if (xbe_wants_key(&tracker, update)) {
        XcxCoopEnemyIdentity id;
        const int first_try = !tracker.key_tried;
        const int found = xcx_coop_enemy_identity_for_actor(MOD_MAIN_BASE, tracker.handle, tracker.actor, read_at,
                                                            resolve, &id);
        xbe_set_key(&tracker, update, found, id.local_handle, id.actor, id.source_bank_id, id.source_ordinal,
                    id.group_key);
        if (!found && first_try) {   // why, once per track (coop_enemy_identity.h, the XCX_COOP_ID_DIAG_* codes)
            XcxCoopEnemyIdentityDiagnostic d;
            const uint32_t why = xcx_coop_enemy_identity_diagnostic(MOD_MAIN_BASE, tracker.handle, tracker.actor,
                                                                    read_at, resolve, &d);
            rt_log("xcx bridge: enemy track %u: no spawn key yet (lookup status %u: %u records seen, %u single, %u "
                   "with several members, %u matching the actor); tried again every %d updates", tracker.track, why,
                   d.records_seen, d.single_records, d.multi_records, d.target_matches, XBE_KEY_RETRY);
        }
        if (found && tracker.key_valid)
            rt_log("xcx bridge: enemy track %u: handle %08x, data ID %u, spawn key %u:%u (group %u)", tracker.track,
                   tracker.handle, tracker.last.data_id, tracker.bank, tracker.ordinal, tracker.group);
    }
    if (out->flags & XBE_START)
        rt_log("xcx bridge: enemy track %u begins at update %llu: handle %08x, data ID %u, level %u, HP %d/%d, at "
               "%.2f %.2f %.2f", out->track, (unsigned long long)update, out->handle, out->data_id, out->level,
               out->hp, out->max_hp, out->pos[0], out->pos[1], out->pos[2]);
    if (out->flags & XBE_GONE)
        rt_log("xcx bridge: enemy track %u ends at update %llu (%s); last seen at update %llu, HP %d/%d", out->track,
               (unsigned long long)update, loaded ? "its handle no longer names its actor" : "the scene ended",
               (unsigned long long)out->seen, out->hp, out->max_hp);
}
