// runtime/xcx_bridge_format.h on synthetic samples, for tests/xcx_bridge_test.py: writes a recording of known values
// (argv[1]) that the test reads back with tools/xcx_bridge_read.py, and checks the encoder's byte layout itself: each
// field at its offset, little-endian. The recording's enemy comes from runtime/xcx_bridge_enemy.h's tracker fed made-up
// observations (enemy_view), and the tracker's rules are checked on their own (enemy_rules). No game.
#include "xcx_bridge_enemy.h"
#include "xcx_bridge_format.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c), fails++;                                          \
    } while (0)

static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t get64(const uint8_t *p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }
static float getf(const uint8_t *p) {
    uint32_t u = get32(p);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

// A camera at (cx, 10, cz) looking along +z rotated by yaw degrees about +y (view = R, t = -R c).
static void camera(XbrSample *s, float cx, float cz, float yaw_deg) {
    const float a = yaw_deg * 3.14159265f / 180.0f, c = cosf(a), sn = sinf(a);
    // look = (sin a, 0, cos a) = -row 2; right-handed rows: row 0 = (cos a, 0, -sin a), row 1 = (0, 1, 0)
    const float R[3][3] = {{-c, 0, sn}, {0, 1, 0}, {-sn, 0, -c}};
    const float p[3] = {cx, 10, cz};
    for (int i = 0; i < 3; i++) {
        float t = 0;
        for (int j = 0; j < 3; j++) s->view[i * 4 + j] = R[i][j], t -= R[i][j] * p[j];
        s->view[i * 4 + 3] = t;
    }
    const float f = 1.0f / tanf(30.0f * 3.14159265f / 180.0f);   // fovy 60
    memset(s->proj, 0, sizeof s->proj);
    s->proj[0] = f * 9.0f / 16.0f, s->proj[5] = f, s->proj[10] = -1.0f, s->proj[11] = -0.2f;
}

static XbeObservation enemy(uint32_t handle, uint64_t actor, float x, int32_t hp) {
    XbeObservation o = {0};
    o.handle = handle, o.actor = actor, o.data_id = 1234, o.level = 7, o.hp = hp, o.max_hp = 500;
    o.depleted = hp == 0;
    o.pos[0] = x, o.pos[1] = 2, o.pos[2] = 50;
    return o;
}

#define HANDLE_A 0x00080001u   // pool index 1, generation 1
#define HANDLE_B 0x00100002u
#define ACTOR_A 0x1000ull
#define ACTOR_B 0x2000ull

// What the game shows the recorder in update i of the synthetic recording (loaded: not 20 to 23, a load):
//   4-6   the leader targets enemy A: track 1 begins, targeted
//   7-9   the leader targets B, the recorder keeps following A (seen, not targeted)
//   10-11 A's observation fails while its handle still names it: not seen, not gone
//   12    A's handle no longer names it: track 1 ends; B is still targeted
//   13-19 track 2 follows B; HP falls to 0 at 17 (depleted)
//   20    the load: track 2 ends with the scene
//   26-39 in the next scene the game hands A's handle out again, to an actor at the same address: track 3
static XbeView enemy_view(int i) {
    XbeView v = {0};
    v.loaded = !(i >= 20 && i < 24), v.handles_ready = v.loaded;
    v.followed_maps = 1;
    if (i >= 4 && i <= 6) v.target_valid = 1, v.target = enemy(HANDLE_A, ACTOR_A, (float)i, 400);
    if (i >= 7 && i <= 19) v.target_valid = 1, v.target = enemy(HANDLE_B, ACTOR_B, 80, i >= 17 ? 0 : 300 - 10 * i);
    if (i >= 26) v.target_valid = 1, v.target = enemy(HANDLE_A, ACTOR_A, 200 + (float)i, 450);
    if (i >= 5 && i <= 9) v.followed_valid = 1, v.followed = enemy(HANDLE_A, ACTOR_A, (float)i, 400 - i);
    if (i == 12) v.followed_maps = 0;
    if (i >= 14 && i <= 19) v.followed_valid = 1, v.followed = v.target;
    if (i >= 27) v.followed_valid = 1, v.followed = v.target;
    return v;
}

// The tracker's rules on their own.
static void enemy_rules(void) {
    XbeTracker t = {0};
    XbrEnemy e;
    XbeView v = {0};
    v.loaded = 1, v.handles_ready = 1, v.target_valid = 1, v.target = enemy(HANDLE_A, ACTOR_A, 1, 100);
    xbe_step(&t, &v, 1, &e);
    CHECK(e.track == 1 && e.flags == (XBE_START | XBE_SEEN | XBE_TARGETED) && e.seen == 1 && e.handle == HANDLE_A);
    // the handle table not ready: a handle that does not resolve proves nothing
    v.target_valid = 0, v.handles_ready = 0, v.followed_maps = 0;
    xbe_step(&t, &v, 2, &e);
    CHECK(e.track == 1 && !(e.flags & (XBE_GONE | XBE_SEEN)) && e.seen == 1);
    // an observation of another actor under the same handle is not this enemy's
    v.handles_ready = 1, v.followed_maps = 1, v.followed_valid = 1, v.followed = enemy(HANDLE_A, ACTOR_B, 9, 100);
    xbe_step(&t, &v, 3, &e);
    CHECK(e.track == 1 && !(e.flags & XBE_SEEN) && e.pos[0] == 1);
    // the spawn key: wanted at once, then every XBE_KEY_RETRY updates; a result for another actor is not kept
    CHECK(xbe_wants_key(&t, 3));
    xbe_set_key(&t, 3, 1, HANDLE_A, ACTOR_B, 5, 6, 7);
    CHECK(!t.key_valid && !xbe_wants_key(&t, 4) && xbe_wants_key(&t, 3 + XBE_KEY_RETRY));
    xbe_set_key(&t, 63, 1, HANDLE_A, ACTOR_A, 5, 6, 7);
    xbe_step(&t, &v, 64, &e);
    CHECK((e.flags & XBE_KEY) && e.bank == 5 && e.ordinal == 6 && e.group == 7 && !xbe_wants_key(&t, 200));
    // the end, then nothing until the leader targets an enemy again, which is a new track even for the same handle
    v.followed_maps = 0, v.followed_valid = 0;
    xbe_step(&t, &v, 65, &e);
    CHECK(e.track == 1 && (e.flags & XBE_GONE) && (e.flags & XBE_KEY));
    v.followed_maps = 1;
    xbe_step(&t, &v, 66, &e);
    CHECK(e.track == 0 && e.flags == 0);
    v.target_valid = 1;
    xbe_step(&t, &v, 67, &e);
    CHECK(e.track == 2 && (e.flags & XBE_START) && !(e.flags & XBE_KEY) && xbe_wants_key(&t, 67));
}

int main(int argc, char **argv) {
    // the layout: fields at their offsets, little-endian
    XbrSample s = {0};
    memcpy(s.build, "2.0.0", 6);
    s.session = 0x1122334455667788ull, s.scene = 3, s.zone = 1201, s.flags = XBR_LOADED | XBR_CAMERA, s.dropped = 2;
    s.seq = 7, s.update = 0x100000001ull, s.cam_update = 9, s.frame = 11, s.time_ns = 13, s.cam_time_ns = 17, s.cam_job = 19;
    s.viewport[2] = 1920, s.target[0] = 1920, s.target[1] = 1080, s.pos[1] = -2.5f, s.facing = 90;
    camera(&s, 1, 2, 0);
    uint8_t b[XBR_SAMPLE_BYTES];
    xbr_encode(&s, b);
    CHECK(!memcmp(b, "XBRS", 4));
    CHECK(b[4] == XBR_VERSION && b[5] == 0 && b[6] == (XBR_SAMPLE_BYTES & 0xff) && b[7] == XBR_SAMPLE_BYTES >> 8);
    CHECK(!memcmp(b + XBR_OFF_BUILD, "2.0.0\0\0\0", 8));
    CHECK(b[XBR_OFF_SESSION] == 0x88 && b[XBR_OFF_SESSION + 7] == 0x11);
    CHECK(get32(b + XBR_OFF_SCENE) == 3 && get32(b + XBR_OFF_ZONE) == 1201 && get32(b + XBR_OFF_DROPPED) == 2);
    CHECK(get64(b + XBR_OFF_UPDATE) == 0x100000001ull && get64(b + XBR_OFF_CAM_TIME) == 17);
    CHECK(getf(b + XBR_OFF_VIEWPORT + 8) == 1920 && get32(b + XBR_OFF_TARGET + 4) == 1080);
    CHECK(getf(b + XBR_OFF_POS + 4) == -2.5f && getf(b + XBR_OFF_FACING) == 90);
    CHECK(getf(b + XBR_OFF_PROJ + 40) == -1.0f);
    CHECK(get64(b + XBR_OFF_CAM_JOB) == 19);
    CHECK(XBR_OFF_CAM_JOB + 8 == XBR_LEADER_ONLY_BYTES && XBR_OFF_ENEMY_SEEN + 8 == XBR_SAMPLE_BYTES);
    s.enemy.track = 3, s.enemy.flags = XBE_SEEN | XBE_KEY, s.enemy.handle = 0x80080001u, s.enemy.data_id = 0xbeef;
    s.enemy.level = 61, s.enemy.hp = -1, s.enemy.max_hp = 70000, s.enemy.pos[2] = -7.5f;
    s.enemy.bank = 21, s.enemy.ordinal = 22, s.enemy.group = 23, s.enemy.seen = 0x200000003ull;
    xbr_encode(&s, b);
    CHECK(get32(b + XBR_OFF_ENEMY_TRACK) == 3 && get32(b + XBR_OFF_ENEMY_FLAGS) == (XBE_SEEN | XBE_KEY));
    CHECK(get32(b + XBR_OFF_ENEMY_HANDLE) == 0x80080001u && b[XBR_OFF_ENEMY_ID] == 0xef && b[XBR_OFF_ENEMY_LEVEL] == 61);
    CHECK(get32(b + XBR_OFF_ENEMY_HP) == 0xffffffffu && get32(b + XBR_OFF_ENEMY_MAX_HP) == 70000);
    CHECK(getf(b + XBR_OFF_ENEMY_POS + 8) == -7.5f && get32(b + XBR_OFF_ENEMY_BANK) == 21);
    CHECK(get32(b + XBR_OFF_ENEMY_ORDINAL) == 22 && get32(b + XBR_OFF_ENEMY_GROUP) == 23);
    CHECK(get64(b + XBR_OFF_ENEMY_SEEN) == 0x200000003ull);
    enemy_rules();

    // a recording: scene 1 walking along +x while the camera turns, a load, scene 2 with a warp 100 units on
    FILE *f = argc > 1 ? fopen(argv[1], "wb") : NULL;
    if (!f) return printf("FAIL cannot write %s\n", argc > 1 ? argv[1] : "(no file)"), 1;
    XbeTracker tracker = {0};
    for (int i = 0; i < 40; i++) {
        XbrSample r = {0};
        memcpy(r.build, "2.0.0", 6);
        r.session = 42, r.seq = (uint64_t)i + 1, r.update = (uint64_t)i + 1, r.time_ns = 1000000000ull + i * 33333333ull;
        const int load = i >= 20 && i < 24;
        r.scene = i < 24 ? 1 : 2;   // the counter goes up once the field is loaded again
        r.zone = i < 20 ? 1101 : 1201;
        r.flags = XBR_ZONE;
        if (!load) {
            r.flags |= XBR_LOADED | XBR_LEADER | XBR_FACING | XBR_CAMERA | XBR_VIEWPORT | XBR_PAIRED | XBR_APPROX;
            if (i == 0 || i == 24) r.flags |= XBR_SCENE_START;
            r.pos[0] = i < 20 ? (float)i : i < 32 ? 500.0f : 600.0f;   // a near warp at update 33
            r.pos[2] = i < 20 ? 0 : 300.0f, r.facing = 90;
            r.cam_update = r.update, r.cam_job = r.update - 1, r.frame = (uint64_t)i + 100, r.cam_time_ns = r.time_ns + 5000000;
            camera(&r, r.pos[0] - 5, r.pos[2], (float)(i * 3));
            r.viewport[2] = 1920, r.viewport[3] = 1080, r.target[0] = 1920, r.target[1] = 1080;
        }
        const XbeView v = enemy_view(i);
        xbe_step(&tracker, &v, r.update, &r.enemy);
        if (i == 15) xbe_set_key(&tracker, r.update, 1, HANDLE_B, ACTOR_B, 3, 77, 9);
        xbr_encode(&r, b);
        if (fwrite(b, sizeof b, 1, f) != 1) return printf("FAIL write\n"), 1;
    }
    fclose(f);
    printf("%s\n", fails ? "xcx_bridge_check: failed" : "xcx_bridge_check: ok");
    return fails != 0;
}
