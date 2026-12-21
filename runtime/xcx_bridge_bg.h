// The bridge's background block (docs/xcx-unreal-bridge.md, "A background from another process"): a shared-memory
// block in which another process (a test producer, later the Unreal viewer) hands the game a picture to draw in place
// of its 3D scene, under its interface (vk_background.c, XCX_BRIDGE_BACKGROUND=share). One block per game process,
// named after its pid (xbg_name), made by the game; producers come and go.
//
// The game writes the render frame it is at (the frame counter the bridge samples carry, xcx_bridge_format.h
// XBR_OFF_FRAME) into the header. A producer stamps each picture with the frame it was drawn for. The game draws a
// picture only while its stamp is at most a few frames old (XCX_BRIDGE_BACKGROUND_LATE); otherwise, and while nothing
// is published, it draws its own scene. So a stalled, late or crashed producer gives back the game's picture.
//
// Two picture slots, each with its own sequence counter, as in xcx_bridge_share.h: the producer writes the slot with
// the older picture (counter odd while it writes), so the game can read the newer one meanwhile. The counters of the
// two slots are one sequence: the newest picture has the highest even count. The game copies the picture out and keeps
// it only if the counter was even and the same before and after; else it tries the other slot, else draws its own scene
// for that frame. Neither side ever waits for the other.
//
// Layout, little-endian, offsets in bytes:
//   header
//    0 u32 XBG_MAGIC ("XBRG")      4 u16 XBG_VERSION           6 u16 XBG_HEADER_BYTES (128)
//    8 u64 block bytes            16 u32 the game's pid       20 u32 state (XBG_OPEN, XBG_CLOSED: the game has left)
//   24 u32 largest width          28 u32 largest height (XBG_MAX_W, XBG_MAX_H)
//   32 u64 the game's render frame now (written at each present and at each scene draw)
//   40 u64 monotonic ns of that write (plat_now_ns: QueryPerformanceCounter, the same in every process)
//   48 u32 slots (2)              52 u32 XBG_SLOT_HEADER (64)  56 u64 bytes from one slot to the next
//   64 u64 the stamp of the last picture the game drew   72 u64 the frame it drew it in (written together, as the
//          game draws it; a producer can tell from them how late its pictures arrive and aim its camera that far ahead)
//   80     reserved (zero)
//  128     the slots
//   slot
//    0 u64 sequence counter: odd while the picture is written
//    8 u32 width                  12 u32 height                (1 .. the largest)
//   16 u64 stamp: the game's render frame whose camera the picture was drawn from
//   24 u64 monotonic ns when it was published
//   32 u32 the producer's pid     36 u32 format: XBG_RGBA8, bytes R, G, B, A, as an SDR display shows them (sRGB)
//   40 u32 the frames the producer moved that camera ahead by, in thousandths (0: drawn as it was): a picture
//          predicted to the frame it will be shown in (the Unreal viewer, XcxViewerActor.cpp SetCamera)
//   44     reserved (zero)
//   64     the pixels, top row first, width * 4 bytes a row, no padding
//
// A picture of another size than the scene's is stretched over it (nearest pixel): half the window's size doubles
// exactly. Header-only apart from making the block (xcx_bridge_bg.c), so tests run both sides without the game
// (tests/xcx_bridge_bg_check.c); tools/xcx_bg_producer.py is a producer in Python.
#pragma once
#include "xcx_bridge_format.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define XBG_MAGIC 0x47524258u   // "XBRG" in byte order
#define XBG_VERSION 1u
#define XBG_HEADER_BYTES 128u
#define XBG_SLOT_HEADER 64u
#define XBG_SLOTS 2u
#define XBG_MAX_W 3840u
#define XBG_MAX_H 2160u
#define XBG_SLOT_BYTES ((uint64_t)XBG_SLOT_HEADER + 4ull * XBG_MAX_W * XBG_MAX_H)
#define XBG_BYTES ((uint64_t)XBG_HEADER_BYTES + XBG_SLOTS * XBG_SLOT_BYTES)

enum {
    XBG_OFF_MAGIC = 0, XBG_OFF_VERSION = 4, XBG_OFF_HEADER = 6, XBG_OFF_BYTES = 8, XBG_OFF_PID = 16,
    XBG_OFF_STATE = 20, XBG_OFF_MAX_W = 24, XBG_OFF_MAX_H = 28, XBG_OFF_NOW = 32, XBG_OFF_NOW_TIME = 40,
    XBG_OFF_SLOTS = 48, XBG_OFF_SLOT_HEADER = 52, XBG_OFF_SLOT_STRIDE = 56, XBG_OFF_SHOWN_STAMP = 64,
    XBG_OFF_SHOWN_AT = 72,
};
enum {
    XBG_S_SEQ = 0, XBG_S_W = 8, XBG_S_H = 12, XBG_S_STAMP = 16, XBG_S_TIME = 24, XBG_S_PRODUCER = 32,
    XBG_S_FORMAT = 36, XBG_S_AHEAD = 40, XBG_S_PIXELS = 64,
};
enum { XBG_OPEN = 1, XBG_CLOSED = 2 };
enum { XBG_RGBA8 = 1 };

static inline uint32_t xbg_get32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline uint64_t xbg_get64(const uint8_t *p) { return (uint64_t)xbg_get32(p) | (uint64_t)xbg_get32(p + 4) << 32; }

static inline uint8_t *xbg_slot(uint8_t *b, unsigned k) { return b + XBG_HEADER_BYTES + k * XBG_SLOT_BYTES; }
static inline uint64_t *xbg_seq(uint8_t *b, unsigned k) { return (uint64_t *)(void *)(xbg_slot(b, k) + XBG_S_SEQ); }

// A new block's header, both slots empty (counters at 0). Only the header and the slots' first bytes are written, so
// the pixel pages stay untouched until a producer writes them.
static inline void xbg_init(uint8_t *b, uint32_t pid) {
    memset(b, 0, XBG_HEADER_BYTES);
    for (unsigned k = 0; k < XBG_SLOTS; k++) memset(xbg_slot(b, k), 0, XBG_SLOT_HEADER);
    xbr_put32(b + XBG_OFF_MAGIC, XBG_MAGIC);
    xbr_put16(b + XBG_OFF_VERSION, XBG_VERSION);
    xbr_put16(b + XBG_OFF_HEADER, XBG_HEADER_BYTES);
    xbr_put64(b + XBG_OFF_BYTES, XBG_BYTES);
    xbr_put32(b + XBG_OFF_PID, pid);
    xbr_put32(b + XBG_OFF_STATE, XBG_OPEN);
    xbr_put32(b + XBG_OFF_MAX_W, XBG_MAX_W);
    xbr_put32(b + XBG_OFF_MAX_H, XBG_MAX_H);
    xbr_put32(b + XBG_OFF_SLOTS, XBG_SLOTS);
    xbr_put32(b + XBG_OFF_SLOT_HEADER, XBG_SLOT_HEADER);
    xbr_put64(b + XBG_OFF_SLOT_STRIDE, XBG_SLOT_BYTES);
}

// The game: the render frame it is at, for producers to stamp their pictures with.
static inline void xbg_set_now(uint8_t *b, uint64_t frame, uint64_t now_ns) {
    xbr_put64(b + XBG_OFF_NOW_TIME, now_ns);
    __atomic_store_n((uint64_t *)(void *)(b + XBG_OFF_NOW), frame, __ATOMIC_RELEASE);
}
// The game: the picture it drew this frame. The frame goes last, so a reader that sees it change sees the stamp too.
static inline void xbg_set_shown(uint8_t *b, uint64_t stamp, uint64_t frame) {
    xbr_put64(b + XBG_OFF_SHOWN_STAMP, stamp);
    __atomic_store_n((uint64_t *)(void *)(b + XBG_OFF_SHOWN_AT), frame, __ATOMIC_RELEASE);
}
static inline uint64_t xbg_now(uint8_t *b) { return __atomic_load_n((uint64_t *)(void *)(b + XBG_OFF_NOW), __ATOMIC_ACQUIRE); }

// A producer: one picture into the slot with the older one. 0 when the size is out of range (nothing written).
static inline int xbg_publish(uint8_t *b, uint32_t w, uint32_t h, uint64_t stamp, uint64_t now_ns, uint32_t pid,
                              const uint8_t *rgba) {
    if (!w || !h || w > XBG_MAX_W || h > XBG_MAX_H) return 0;
    const uint64_t a = __atomic_load_n(xbg_seq(b, 0), __ATOMIC_RELAXED), c = __atomic_load_n(xbg_seq(b, 1), __ATOMIC_RELAXED);
    const unsigned k = a <= c ? 0 : 1;
    const uint64_t top = ((a > c ? a : c) + 1) & ~1ull;   // even, past both (a producer that died mid-write left one odd)
    uint8_t *s = xbg_slot(b, k);
    __atomic_store_n(xbg_seq(b, k), top + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);   // the odd count is seen before any byte of the new picture
    xbr_put32(s + XBG_S_W, w);
    xbr_put32(s + XBG_S_H, h);
    xbr_put64(s + XBG_S_STAMP, stamp);
    xbr_put64(s + XBG_S_TIME, now_ns);
    xbr_put32(s + XBG_S_PRODUCER, pid);
    xbr_put32(s + XBG_S_FORMAT, XBG_RGBA8);
    memcpy(s + XBG_S_PIXELS, rgba, 4ull * w * h);
    __atomic_store_n(xbg_seq(b, k), top + 2, __ATOMIC_RELEASE);   // ... and every byte of it before the even count
    return 1;
}

typedef struct { uint32_t w, h, producer, format, ahead; uint64_t stamp, time_ns, seq; } XbgPicture;
enum { XBG_NONE = 0, XBG_OK = 1, XBG_TORN = -1, XBG_BAD = -2, XBG_SMALL = -3 };

// The newest picture's size and stamp, unchecked (a producer may be writing it): for sizing the copy's destination.
static inline int xbg_peek(uint8_t *b, XbgPicture *p) {
    const uint64_t a = __atomic_load_n(xbg_seq(b, 0), __ATOMIC_ACQUIRE), c = __atomic_load_n(xbg_seq(b, 1), __ATOMIC_ACQUIRE);
    const uint64_t ea = a & 1 ? 0 : a, ec = c & 1 ? 0 : c;
    if (!ea && !ec) return XBG_NONE;
    uint8_t *s = xbg_slot(b, ea >= ec ? 0 : 1);
    p->w = xbg_get32(s + XBG_S_W), p->h = xbg_get32(s + XBG_S_H), p->stamp = xbg_get64(s + XBG_S_STAMP);
    return XBG_OK;
}

// The game: the newest whole picture, its pixels copied into out (cap bytes) with copy (memcpy, or a slow copy in a
// test). XBG_OK with *p filled in; XBG_NONE: nothing published yet; XBG_TORN: both slots changed while copied;
// XBG_BAD: a size or format out of range; XBG_SMALL: the picture does not fit in cap.
typedef void *(*XbgCopy)(void *dst, const void *src, size_t n);
static inline int xbg_read_with(uint8_t *b, XbgPicture *p, uint8_t *out, size_t cap, XbgCopy copy) {
    uint64_t q[2] = {__atomic_load_n(xbg_seq(b, 0), __ATOMIC_ACQUIRE), __atomic_load_n(xbg_seq(b, 1), __ATOMIC_ACQUIRE)};
    const unsigned first = (q[0] & 1 ? 0 : q[0]) >= (q[1] & 1 ? 0 : q[1]) ? 0 : 1;
    int r = XBG_NONE;
    for (unsigned t = 0; t < 2; t++) {
        const unsigned k = t ? !first : first;
        uint8_t *s = xbg_slot(b, k);
        const uint64_t s1 = __atomic_load_n(xbg_seq(b, k), __ATOMIC_ACQUIRE);
        if (!s1) continue;
        if (s1 & 1) { r = XBG_TORN; continue; }
        XbgPicture v = {xbg_get32(s + XBG_S_W), xbg_get32(s + XBG_S_H), xbg_get32(s + XBG_S_PRODUCER),
                        xbg_get32(s + XBG_S_FORMAT), xbg_get32(s + XBG_S_AHEAD), xbg_get64(s + XBG_S_STAMP),
                        xbg_get64(s + XBG_S_TIME), s1};
        if (!v.w || !v.h || v.w > XBG_MAX_W || v.h > XBG_MAX_H || v.format != XBG_RGBA8) {
            if (__atomic_load_n(xbg_seq(b, k), __ATOMIC_ACQUIRE) == s1) return XBG_BAD;   // whole, and wrong
            r = XBG_TORN;
            continue;
        }
        if (4ull * v.w * v.h > cap) {
            if (__atomic_load_n(xbg_seq(b, k), __ATOMIC_ACQUIRE) == s1) return XBG_SMALL;
            r = XBG_TORN;
            continue;
        }
        copy(out, s + XBG_S_PIXELS, 4ull * v.w * v.h);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);   // the copy's loads are done before the counter is read again
        if (__atomic_load_n(xbg_seq(b, k), __ATOMIC_RELAXED) != s1) { r = XBG_TORN; continue; }
        *p = v;
        return XBG_OK;
    }
    return r;
}
static inline int xbg_read(uint8_t *b, XbgPicture *p, uint8_t *out, size_t cap) {
    return xbg_read_with(b, p, out, cap, memcpy);
}

// The named block (xcx_bridge_bg.c): "Local\xcx-bridge-bg-<pid>" on Windows, "/xcx-bridge-bg-<pid>" (shm_open)
// elsewhere. Made by the game at start; marked XBG_CLOSED and let go at exit, if the game gets that far.
typedef struct {
    uint8_t *b;
    void *handle;
    char name[64];
} XbgBlock;
void xbg_name(char *buf, size_t n, uint32_t pid);
int xbg_create(XbgBlock *m, uint32_t pid);   // 1: made and initialised; 0: could not be made
void xbg_close(XbgBlock *m);
