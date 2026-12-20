// The bridge sample: one camera and one party leader sample, each tagged with where it came from, as the bridge
// recorder writes it (xcx_bridge_record.c; docs/xcx-unreal-bridge.md, "The recording"). A fixed-width record of
// XBR_SAMPLE_BYTES, little-endian, each field at the offset named below. No pointers and no game memory: only values
// copied out of the game, so a reader on another machine or in another engine can parse it with the table alone
// (tools/xcx_bridge_read.py reads it). Each sample carries its own magic, version, size and game build, so a stream
// of samples needs no file header and a reader rejects a foreign or truncated record before reading its fields.
//
// Header-only so a test can encode synthetic samples without the game (tests/xcx_bridge_check.c).
#pragma once
#include <stdint.h>
#include <string.h>

#define XBR_MAGIC 0x53524258u   // "XBRS" in byte order
#define XBR_VERSION 1u
#define XBR_SAMPLE_BYTES 232u

// Offsets (bytes from the start of a sample). Types: u16/u32/u64 unsigned, f32 IEEE single, all little-endian.
enum {
    XBR_OFF_MAGIC = 0,           // u32  XBR_MAGIC
    XBR_OFF_VERSION = 4,         // u16  XBR_VERSION
    XBR_OFF_BYTES = 6,           // u16  XBR_SAMPLE_BYTES: the size of this record
    XBR_OFF_BUILD = 8,           // char[8] the game build ("2.0.0"), NUL padded
    XBR_OFF_SESSION = 16,        // u64  a random number per run of xcx.exe
    XBR_OFF_SCENE = 24,          // u32  scene counter: +1 at each load (fast travel, a save, the same map again)
    XBR_OFF_ZONE = 28,           // u32  the zone the party is in (0: the open sea, when XBR_ZONE is set)
    XBR_OFF_FLAGS = 32,          // u32  XBR_* below
    XBR_OFF_DROPPED = 36,        // u32  samples lost just before this one (the writer could not keep up)
    XBR_OFF_SEQ = 40,            // u64  sequence number, 1 for the first sample of the run, +1 per sample
    XBR_OFF_UPDATE = 48,         // u64  game update ID of the leader sample (the game's frame update count)
    XBR_OFF_CAM_UPDATE = 56,     // u64  game update ID of the GPU submission the camera was drawn from
    XBR_OFF_FRAME = 64,          // u64  render frame ID the camera was drawn in (presents before it)
    XBR_OFF_TIME = 72,           // u64  monotonic ns when the leader was sampled
    XBR_OFF_CAM_TIME = 80,       // u64  monotonic ns when the recorder took the camera
    XBR_OFF_VIEW = 88,           // f32[12] world to view, rows 0-2 of a 3x4 (row-major: R row, then t)
    XBR_OFF_PROJ = 136,          // f32[12] projection rows 0-2 (row-major; row 3 is always (0, 0, -1, 0))
    XBR_OFF_VIEWPORT = 184,      // f32[4] the scene draws' viewport: x, y, width, height in target pixels
    XBR_OFF_TARGET = 200,        // u32[2] the render target's width and height
    XBR_OFF_POS = 208,           // f32[3] the party leader's world position
    XBR_OFF_FACING = 220,        // f32  the way the leader faces, degrees (0 +z, 90 +x)
    XBR_OFF_CAM_JOB = 224,       // u64  game update ID of the render job that recorded the camera's command lists
};

// Flags: which fields hold a value. A field whose flag is clear is zero.
enum {
    XBR_LOADED = 1u << 0,       // the field is loaded (in the world, the leader present, the party ready)
    XBR_LEADER = 1u << 1,       // position
    XBR_FACING = 1u << 2,       // facing
    XBR_ZONE = 1u << 3,         // the zone was read (zone 0 is then the open sea)
    XBR_CAMERA = 1u << 4,       // view, projection, frame and camera update
    XBR_VIEWPORT = 1u << 5,     // viewport and target size
    XBR_PAIRED = 1u << 6,       // the leader sample is the one the camera's game update points at
    XBR_APPROX = 1u << 7,       // ... by the update a submission was queued in: not yet proven to be the update that
                                //     wrote the camera (docs/xcx-unreal-bridge.md, "Pairing")
    XBR_SCENE_START = 1u << 8,  // the first sample of a new scene
    XBR_CAM_REPEAT = 1u << 9,   // the camera is the previous sample's (no new frame drawn since)
};

typedef struct {
    char build[8];
    uint64_t session;
    uint32_t scene, zone, flags, dropped;
    uint64_t seq, update, cam_update, cam_job, frame, time_ns, cam_time_ns;
    float view[12], proj[12], viewport[4];
    uint32_t target[2];
    float pos[3], facing;
} XbrSample;

static inline void xbr_put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static inline void xbr_put32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static inline void xbr_put64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static inline void xbr_putf(uint8_t *p, const float *f, int n) {
    for (int i = 0; i < n; i++) {
        uint32_t u;
        memcpy(&u, &f[i], 4);
        xbr_put32(p + 4 * i, u);
    }
}

static inline void xbr_encode(const XbrSample *s, uint8_t out[XBR_SAMPLE_BYTES]) {
    memset(out, 0, XBR_SAMPLE_BYTES);
    xbr_put32(out + XBR_OFF_MAGIC, XBR_MAGIC);
    xbr_put16(out + XBR_OFF_VERSION, XBR_VERSION);
    xbr_put16(out + XBR_OFF_BYTES, XBR_SAMPLE_BYTES);
    memcpy(out + XBR_OFF_BUILD, s->build, 8);
    xbr_put64(out + XBR_OFF_SESSION, s->session);
    xbr_put32(out + XBR_OFF_SCENE, s->scene);
    xbr_put32(out + XBR_OFF_ZONE, s->zone);
    xbr_put32(out + XBR_OFF_FLAGS, s->flags);
    xbr_put32(out + XBR_OFF_DROPPED, s->dropped);
    xbr_put64(out + XBR_OFF_SEQ, s->seq);
    xbr_put64(out + XBR_OFF_UPDATE, s->update);
    xbr_put64(out + XBR_OFF_CAM_UPDATE, s->cam_update);
    xbr_put64(out + XBR_OFF_FRAME, s->frame);
    xbr_put64(out + XBR_OFF_TIME, s->time_ns);
    xbr_put64(out + XBR_OFF_CAM_TIME, s->cam_time_ns);
    xbr_putf(out + XBR_OFF_VIEW, s->view, 12);
    xbr_putf(out + XBR_OFF_PROJ, s->proj, 12);
    xbr_putf(out + XBR_OFF_VIEWPORT, s->viewport, 4);
    xbr_put32(out + XBR_OFF_TARGET, s->target[0]);
    xbr_put32(out + XBR_OFF_TARGET + 4, s->target[1]);
    xbr_putf(out + XBR_OFF_POS, s->pos, 3);
    xbr_putf(out + XBR_OFF_FACING, &s->facing, 1);
    xbr_put64(out + XBR_OFF_CAM_JOB, s->cam_job);
}
