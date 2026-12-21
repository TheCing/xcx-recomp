// The enemy the bridge recorder follows (docs/xcx-unreal-bridge.md, "One enemy"): which one, when its track begins
// and ends, and what each sample says of it (the XbrEnemy block of xcx_bridge_format.h). One enemy at a time: the
// first the party leader targets. The recorder keeps following it by its handle after the leader's target moves on,
// and takes the leader's next target once the track has ended.
//
// A track ends only on proof: the game's handle table no longer maps the handle to the actor the track began with
// (the game freed the slot, or gave it to another actor with a new generation), or the scene ended. An observation
// that fails while the handle still maps to the actor only clears XBE_SEEN: a partial read says nothing of a despawn.
// Each new track gets the next number, so a handle the game hands out again, even to the same kind of enemy at the
// same place, starts a new track and never continues an old one.
//
// Header-only and free of game reads, so tests run it on made-up observations (tests/xcx_bridge_check.c);
// xcx_bridge_enemy.c reads the game and feeds it.
#pragma once
#include "xcx_bridge_format.h"
#include <stdint.h>
#include <string.h>

#define XBE_KEY_RETRY 60   // updates between tries of the spawn-key lookup, which scans thousands of records

typedef struct {   // one validated observation of an enemy actor
    uint32_t handle;
    uint64_t actor;
    uint16_t data_id, level;
    int32_t hp, max_hp;
    uint8_t depleted;
    float pos[3];
} XbeObservation;

typedef struct {   // what the recorder saw of the game in one update
    int loaded;           // the field is loaded (XBR_LOADED)
    int handles_ready;    // the game's handle table is up: a handle that fails to resolve is dead
    int target_valid;     // the leader targets a validated enemy ...
    XbeObservation target;
    int followed_maps;    // the followed handle still maps to the followed actor
    int followed_valid;   // ... and it passed a validated observation
    XbeObservation followed;
} XbeView;

typedef struct {
    uint32_t tracks;      // tracks begun this run
    uint32_t track;       // the current track, 0 for none
    uint32_t handle;      // the current track's handle and actor
    uint64_t actor;
    XbeObservation last;  // its last observation, and the update it was made in
    uint64_t seen;
    int key_valid;
    uint32_t bank, ordinal, group;
    uint64_t key_tried;   // the update of the last spawn-key lookup (0: none yet)
} XbeTracker;

static inline void xbe_fill(const XbeTracker *t, XbrEnemy *out) {
    out->track = t->track, out->handle = t->handle;
    out->data_id = t->last.data_id, out->level = t->last.level;
    out->hp = t->last.hp, out->max_hp = t->last.max_hp;
    memcpy(out->pos, t->last.pos, sizeof out->pos);
    out->seen = t->seen;
    if (t->last.depleted) out->flags |= XBE_DEPLETED;
    if (t->key_valid) out->flags |= XBE_KEY, out->bank = t->bank, out->ordinal = t->ordinal, out->group = t->group;
}

// The sample of one update. view->followed is read for the tracker's handle and actor as they were before this call.
static inline void xbe_step(XbeTracker *t, const XbeView *v, uint64_t update, XbrEnemy *out) {
    memset(out, 0, sizeof *out);
    if (t->track && (!v->loaded || (v->handles_ready && !v->followed_maps))) {
        xbe_fill(t, out);   // the last sample of the track, with its last values
        out->flags |= XBE_GONE;
        t->track = 0;
        return;             // the leader's next target begins a track in a later update
    }
    if (!v->loaded) return;
    if (!t->track) {
        if (!v->target_valid) return;
        t->track = ++t->tracks;
        t->handle = v->target.handle, t->actor = v->target.actor;
        t->last = v->target, t->seen = update;
        t->key_valid = 0, t->key_tried = 0;
        xbe_fill(t, out);
        out->flags |= XBE_START | XBE_SEEN | XBE_TARGETED;
        return;
    }
    const int seen = v->followed_valid && v->followed.handle == t->handle && v->followed.actor == t->actor;
    if (seen) t->last = v->followed, t->seen = update;
    xbe_fill(t, out);
    if (seen) out->flags |= XBE_SEEN;
    if (v->target_valid && v->target.handle == t->handle && v->target.actor == t->actor) out->flags |= XBE_TARGETED;
}

// Whether to look the current track's spawn key up in this update (after its first sample, then every XBE_KEY_RETRY
// updates until found).
static inline int xbe_wants_key(const XbeTracker *t, uint64_t update) {
    return t->track && !t->key_valid && (!t->key_tried || update - t->key_tried >= XBE_KEY_RETRY);
}

// The lookup's result, kept only when it was made for the current track's handle and actor.
static inline void xbe_set_key(XbeTracker *t, uint64_t update, int found, uint32_t handle, uint64_t actor,
                               uint32_t bank, uint32_t ordinal, uint32_t group) {
    t->key_tried = update ? update : 1;
    if (!found || !t->track || handle != t->handle || actor != t->actor) return;
    t->key_valid = 1, t->bank = bank, t->ordinal = ordinal, t->group = group;
}

// xcx_bridge_enemy.c: reads the game for update `update` (on the game thread, at the update's entry) and gives that
// update's enemy sample. `loaded`: the field is loaded (XBR_LOADED).
void xcx_bridge_enemy_sample(uint64_t update, int loaded, XbrEnemy *out);
