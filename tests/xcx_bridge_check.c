// runtime/xcx_bridge_format.h on synthetic samples, for tests/xcx_bridge_test.py: writes a recording of known values
// (argv[1]) that the test reads back with tools/xcx_bridge_read.py, and checks the encoder's byte layout itself: each
// field at its offset, little-endian. No game.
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
    CHECK(b[4] == XBR_VERSION && b[5] == 0 && b[6] == XBR_SAMPLE_BYTES && b[7] == 0);
    CHECK(!memcmp(b + XBR_OFF_BUILD, "2.0.0\0\0\0", 8));
    CHECK(b[XBR_OFF_SESSION] == 0x88 && b[XBR_OFF_SESSION + 7] == 0x11);
    CHECK(get32(b + XBR_OFF_SCENE) == 3 && get32(b + XBR_OFF_ZONE) == 1201 && get32(b + XBR_OFF_DROPPED) == 2);
    CHECK(get64(b + XBR_OFF_UPDATE) == 0x100000001ull && get64(b + XBR_OFF_CAM_TIME) == 17);
    CHECK(getf(b + XBR_OFF_VIEWPORT + 8) == 1920 && get32(b + XBR_OFF_TARGET + 4) == 1080);
    CHECK(getf(b + XBR_OFF_POS + 4) == -2.5f && getf(b + XBR_OFF_FACING) == 90);
    CHECK(getf(b + XBR_OFF_PROJ + 40) == -1.0f);
    CHECK(get64(b + XBR_OFF_CAM_JOB) == 19);
    CHECK(XBR_OFF_CAM_JOB + 8 == XBR_SAMPLE_BYTES);

    // a recording: scene 1 walking along +x while the camera turns, a load, scene 2 with a warp 100 units on
    FILE *f = argc > 1 ? fopen(argv[1], "wb") : NULL;
    if (!f) return printf("FAIL cannot write %s\n", argc > 1 ? argv[1] : "(no file)"), 1;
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
        xbr_encode(&r, b);
        if (fwrite(b, sizeof b, 1, f) != 1) return printf("FAIL write\n"), 1;
    }
    fclose(f);
    printf("%s\n", fails ? "xcx_bridge_check: failed" : "xcx_bridge_check: ok");
    return fails != 0;
}
