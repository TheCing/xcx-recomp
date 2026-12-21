// The bridge recorder (docs/xcx-unreal-bridge.md, "The recording" and "The transport"): every game update makes one
// sample (xcx_bridge_format.h) of the party leader, the scene camera that shows them, and one enemy the recorder
// follows (xcx_bridge_enemy.h, read in the same update as the leader). XCX_BRIDGE_RECORD=<folder>
// writes each to <folder>/xbr-<date>-<time>-<pid>.xbr, for a viewer to replay and for tests to read
// (tools/xcx_bridge_read.py); XCX_BRIDGE_SHARE=1 puts the newest in this process's shared-memory block
// (xcx_bridge_share.h) for a viewer to follow live (tools/xcx_bridge_live.py). Either, or both. XCX DE 2.0.0 only: the update hook (recomp/dev_warp.py) and the leader and zone reads
// (dev_warp.c) exist for that build alone, and another build logs that it refuses and records nothing. Unset, nothing
// here runs: the update hook and the GPU submission each test one global, and the scene camera is not asked for.
//
// Two clocks. The game update ID counts the game's frame updates (main+0x1e287c, the hook dev_warp.c's
// rt_dev_warp_frame runs at its entry) since recording started; the leader is sampled there, so the sample of update
// U is the state the updates before U left. The render frame ID counts presents (gfx_counters.frames); the scene
// camera (scene_camera.c) is chosen per render frame from its draws and published after it, a frame or more behind
// the game.
//
// Pairing. vk_backend tags each GPU submission with two update IDs, and the camera found in its draws keeps them
// (scene_camera_submit_update): the update the game queued the submission in, and the update in which the game's
// render job recorded the command lists it replays (render_lists.c stamps the job's slot; the flip hands the slot to
// the replay). In every run measured the two are equal. A sample pairs the leader of update U with the camera queued
// in update U - PAIR_OFFSET (XBR_PAIRED). The IDs say which update recorded the draw batch, not at what point of that
// update the job read the camera and the actors, so every pair is also marked XBR_APPROX. The raw IDs stay in the
// record, so a reader can pair again with another offset; tools/xcx_bridge_read.py --lag measures the camera's delay
// after a teleport. A leader sample waits up to PAIR_WAIT updates for its camera; then it is written with the newest
// camera seen (XBR_CAMERA without XBR_PAIRED), or none.
//
// Scenes. The field is loaded while the game is in the world (romfs_mods.c), the leader is present and the party's
// ready flag (main+0x1df5950 bit 0, as the co-op observers read it) is set. Each time it becomes loaded the scene
// counter goes up (a fast travel, a save loaded, the same map again), the cameras still waiting are dropped, and a
// camera whose submission was queued before the scene began is never attached to it.
//
// The samples go through a ring to a writer thread: the game thread never waits on the file. A full ring drops the
// sample and the next one written says how many were lost (XBR_OFF_DROPPED). The shared block is written in place,
// with no allocation and no wait: a reader that is slow, stalled or gone only misses samples.
#include "xcx_bridge_record.h"
#include "dev_warp.h"
#include "host.h"
#include "platform/platform.h"
#include "romfs_mods.h"
#include "scene_camera.h"
#include "xcx_bridge_enemy.h"
#include "xcx_bridge_format.h"
#include "xcx_bridge_share.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

extern const char rt_game_name[];

#define READY_FLAG (0x7000000000ull + 0x1df5950u)   // the party's ready flag, bit 0
#define PAIR_OFFSET 0     // the leader of update U pairs with the camera queued in update U - PAIR_OFFSET
#define PAIR_WAIT 4       // updates a leader sample waits for its camera
#define LOG_EVERY_NS 10000000000ull

static int on;
static uint64_t update_id;   // game thread writes, any thread reads
static uint64_t session;
static FILE *out;
static int out_ok;           // the file is written; the writer thread clears it when a write fails
static char path[600];
static XbmBlock share;       // XCX_BRIDGE_SHARE: the newest sample for a viewer (xcx_bridge_share.h)

uint64_t xcx_bridge_update_id(void) { return __atomic_load_n(&update_id, __ATOMIC_RELAXED); }

static uint64_t slot_job[2], replay_job;   // the update each slot's render job ran in; the slot being replayed's

void xcx_bridge_render_job(int slot) {
    if (__atomic_load_n(&on, __ATOMIC_RELAXED))
        __atomic_store_n(&slot_job[slot & 1], xcx_bridge_update_id(), __ATOMIC_RELAXED);
}

void xcx_bridge_render_flip(int slot) {
    if (__atomic_load_n(&on, __ATOMIC_RELAXED))
        __atomic_store_n(&replay_job, __atomic_load_n(&slot_job[slot & 1], __ATOMIC_RELAXED), __ATOMIC_RELAXED);
}

uint64_t xcx_bridge_job_id(void) { return __atomic_load_n(&replay_job, __ATOMIC_RELAXED); }

// ---------------------------------------------------------------- the writer (ring, thread)
enum { RING = 512 };
static uint8_t ring[RING][XBR_SAMPLE_BYTES];
static uint64_t ring_head, ring_tail;   // head: written by the game thread; tail: by the writer
static uint32_t dropped, dropped_total;

// Game thread: the sample into the file's ring and the shared block, encoded once. The block always takes it; the
// ring drops it when full, and the next sample it takes says how many it dropped.
static void push(XbrSample *s) {
    static uint8_t spare[XBR_SAMPLE_BYTES];   // the encoding when the ring has no room (or no file)
    const uint64_t h = ring_head;
    const int rec = __atomic_load_n(&out_ok, __ATOMIC_RELAXED);
    const int room = rec && h - __atomic_load_n(&ring_tail, __ATOMIC_ACQUIRE) < RING;
    if (rec && !room) dropped++, dropped_total++;
    if (room) s->dropped = dropped, dropped = 0;
    if (!room && !share.b) return;
    uint8_t *b = room ? ring[h % RING] : spare;
    xbr_encode(s, b);
    if (share.b) xbm_publish(share.b, b, plat_now_ns());
    if (room) __atomic_store_n(&ring_head, h + 1, __ATOMIC_RELEASE);
}

static void writer(void *arg) {
    (void)arg;
    for (;; plat_sleep_ms(20)) {
        uint64_t t = ring_tail, h = __atomic_load_n(&ring_head, __ATOMIC_ACQUIRE);
        if (t == h) continue;
        for (; t != h; t++)
            if (fwrite(ring[t % RING], XBR_SAMPLE_BYTES, 1, out) != 1) {
                rt_log("xcx bridge: writing %s failed; recording stops", path);
                __atomic_store_n(&out_ok, 0, __ATOMIC_RELAXED);
                return;
            }
        fflush(out);
        __atomic_store_n(&ring_tail, t, __ATOMIC_RELEASE);
    }
}

// ---------------------------------------------------------------- game thread state
typedef struct {   // the leader at the entry of one update
    uint64_t update, time_ns;
    uint32_t flags, zone, scene;
    float pos[3], facing;
    XbrEnemy enemy;   // the followed enemy (xcx_bridge_enemy.h), read in the same update
} Leader;
typedef struct {   // a camera as published, waiting for its leader sample
    uint64_t time_ns;
    float m[24];
    SceneCameraSource src;
} Cam;

enum { HIST = 16, CAMS = 8 };
static Leader hist[HIST];          // by update % HIST
static Cam cams[CAMS];             // waiting cameras, oldest first
static int ncams;
static Cam newest;                 // the newest camera of this scene, for a leader sample whose own never came
static int have_newest;
static uint64_t last_frame;        // the render frame of the newest camera taken
static uint64_t next_emit = 1;     // the next update whose sample is written
static uint64_t seq;
static uint32_t scene;
static uint64_t scene_start;       // the update the scene began at
static int loaded;
static uint64_t written, paired, last_log_ns;
static uint64_t lag_sum, lag_n, lag_max;   // updates between a camera's tag and the update that took it

static int field_ready(int leader) {
    uint8_t ready = 0;
    return romfs_game_in_world() && leader && plat_mem_read(READY_FLAG, &ready, 1) && (ready & 1);
}

static void sample_leader(uint64_t u) {
    Leader *l = &hist[u % HIST];
    memset(l, 0, sizeof *l);
    l->update = u, l->time_ns = plat_now_ns();
    if (dev_warp_player_pos(l->pos)) l->flags |= XBR_LEADER;
    if (dev_warp_player_facing(&l->facing)) l->flags |= XBR_FACING;
    if (dev_warp_zone_read(&l->zone)) l->flags |= XBR_ZONE;
    int now = field_ready(l->flags & XBR_LEADER);
    if (now && !loaded) {
        scene++, scene_start = u, ncams = 0, have_newest = 0;
        l->flags |= XBR_SCENE_START;
        rt_log("xcx bridge: scene %u begins at update %llu, zone %u", scene, (unsigned long long)u, l->zone);
    } else if (!now && loaded) {
        ncams = 0, have_newest = 0;
        rt_log("xcx bridge: scene %u ends at update %llu (in the world %d, leader %d)", scene, (unsigned long long)u,
               romfs_game_in_world(), (l->flags & XBR_LEADER) != 0);
    }
    loaded = now;
    if (now) l->flags |= XBR_LOADED;
    else memset(l->pos, 0, sizeof l->pos), l->facing = 0, l->flags &= ~(XBR_LEADER | XBR_FACING);
    l->scene = scene;
    xcx_bridge_enemy_sample(u, now, &l->enemy);
}

static void take_camera(uint64_t u) {
    Cam c;
    if (!scene_camera_get_source(c.m, &c.src) || c.src.frame == last_frame) return;
    last_frame = c.src.frame;
    if (!loaded || c.src.update < scene_start || c.src.update > u) return;   // before this scene, or untagged
    c.time_ns = plat_now_ns();
    const uint64_t lag = u - c.src.update;
    lag_sum += lag, lag_n++;
    if (lag > lag_max) lag_max = lag;
    if (ncams == CAMS) memmove(cams, cams + 1, sizeof cams[0] * (CAMS - 1)), ncams--;
    cams[ncams++] = c;
    newest = c, have_newest = 1;
}

static void fill_camera(XbrSample *s, const Cam *c) {
    s->flags |= XBR_CAMERA | XBR_VIEWPORT;
    s->cam_update = c->src.update, s->cam_job = c->src.job, s->frame = c->src.frame, s->cam_time_ns = c->time_ns;
    memcpy(s->view, c->m, sizeof s->view);
    memcpy(s->proj, c->m + 12, sizeof s->proj);
    memcpy(s->viewport, c->src.viewport, sizeof s->viewport);
    s->target[0] = c->src.target[0], s->target[1] = c->src.target[1];
}

// Writes the samples of updates whose camera has come or waited long enough.
static void emit(uint64_t now) {
    static uint64_t prev_frame;
    for (; next_emit <= now; next_emit++) {
        const Leader *l = &hist[next_emit % HIST];
        if (l->update != next_emit) continue;   // fell out of the history (cannot happen while HIST > PAIR_WAIT)
        const uint64_t want = next_emit - PAIR_OFFSET;
        int found = -1, later = 0;
        for (int i = 0; i < ncams; i++) {
            if (cams[i].src.update == want) found = i;   // the newest frame of that update
            if (cams[i].src.update > want) later = 1;
        }
        if (found < 0 && !later && now - next_emit < PAIR_WAIT && loaded) break;   // its camera may still come
        XbrSample s = {0};
        snprintf(s.build, sizeof s.build, "%s", rt_game_name);
        s.session = session, s.scene = l->scene, s.zone = l->zone, s.flags = l->flags;
        s.seq = ++seq, s.update = l->update, s.time_ns = l->time_ns;
        memcpy(s.pos, l->pos, sizeof s.pos);
        s.facing = l->facing;
        s.enemy = l->enemy;
        const Cam *c = found >= 0 ? &cams[found] : have_newest && newest.src.update < want ? &newest : NULL;
        if (c && (l->flags & XBR_LOADED) && c->src.update >= scene_start) {
            fill_camera(&s, c);
            if (found >= 0) s.flags |= XBR_PAIRED | XBR_APPROX, paired++;
            if (c->src.frame == prev_frame) s.flags |= XBR_CAM_REPEAT;
            prev_frame = c->src.frame;
        }
        int keep = 0;   // drop the cameras this sample used or passed
        for (int i = 0; i < ncams; i++)
            if (cams[i].src.update > want) cams[keep++] = cams[i];
        ncams = keep;
        push(&s);
        written++;
    }
}

void xcx_bridge_frame(void) {
    if (!__atomic_load_n(&on, __ATOMIC_RELAXED)) return;
    const uint64_t u = __atomic_add_fetch(&update_id, 1, __ATOMIC_RELAXED);
    scene_camera_want_now();
    sample_leader(u);
    take_camera(u);
    emit(u);
    const uint64_t t = plat_now_ns();
    if (!last_log_ns) last_log_ns = t;
    else if (t - last_log_ns >= LOG_EVERY_NS) {
        last_log_ns = t;
        rt_log("xcx bridge: update %llu: %llu samples, %llu paired, %u dropped; a camera's tag is %.2f updates old "
               "when taken (at most %llu)", (unsigned long long)u, (unsigned long long)written,
               (unsigned long long)paired, dropped_total, lag_n ? (double)lag_sum / lag_n : 0.0,
               (unsigned long long)lag_max);
    }
}

// ---------------------------------------------------------------- start
static uint64_t mix(uint64_t x) {   // splitmix64
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

// XCX_BRIDGE_RECORD=<folder>: the file. 1 when it is open and its writer thread runs.
static int record_start(const char *dir, time_t now) {
    plat_file_mkdir_p(dir);
    struct tm *tm = localtime(&now);
    char stamp[32] = "unknown";
    if (tm) strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", tm);
    snprintf(path, sizeof path, "%s/xbr-%s-%u.xbr", dir, stamp, plat_process_id());
    out = fopen(path, "wb");
    if (!out) {
        rt_log("xcx bridge: cannot create %s; nothing is recorded", path);
        return 0;
    }
    __atomic_store_n(&out_ok, 1, __ATOMIC_RELEASE);
    if (!plat_thread_spawn(writer, NULL, "xcx bridge", 64 << 10)) {
        __atomic_store_n(&out_ok, 0, __ATOMIC_RELEASE);
        fclose(out);
        out = NULL;
        rt_log("xcx bridge: no writer thread; nothing is recorded");
        return 0;
    }
    rt_log("xcx bridge: recording the camera, the party leader and an enemy to %s (session %016llx, %u-byte samples)", path,
           (unsigned long long)session, XBR_SAMPLE_BYTES);
    return 1;
}

// XCX_BRIDGE_SHARE=1: the shared block, named after this process.
static int share_start(void) {
    if (!xbm_create(&share, plat_process_id(), session)) {
        rt_log("xcx bridge: cannot make the shared memory block %s; nothing is shared", share.name);
        return 0;
    }
    rt_log("xcx bridge: sharing the newest sample in %s (session %016llx, %u-byte block)", share.name,
           (unsigned long long)session, XBM_BYTES);
    return 1;
}

void xcx_bridge_record_start(void) {
    char dir[512], sh[8];
    const int want_record = plat_getenv("XCX_BRIDGE_RECORD", dir, sizeof dir) && dir[0] && strcmp(dir, "0");
    const int want_share = plat_getenv("XCX_BRIDGE_SHARE", sh, sizeof sh) && sh[0] && strcmp(sh, "0");
    if (!want_record && !want_share) return;
    if (!dev_warp_available()) {
        rt_log("xcx bridge: XCX_BRIDGE_RECORD and XCX_BRIDGE_SHARE need the 2.0.0 game (this is %s); nothing is "
               "recorded or shared", rt_game_name);
        return;
    }
    const time_t now = time(NULL);
    session = mix(plat_now_ns() ^ mix((uint64_t)now) ^ ((uint64_t)plat_process_id() << 32));
    if (!session) session = 1;
    const int rec = want_record && record_start(dir, now), shared = want_share && share_start();
    if (rec || shared) __atomic_store_n(&on, 1, __ATOMIC_RELEASE);
}
