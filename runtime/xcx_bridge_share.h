// The bridge's shared-memory block (docs/xcx-unreal-bridge.md, "The transport"): the newest bridge sample
// (xcx_bridge_format.h) of one XCX process, for a viewer on the same machine. One block per process, named after its
// pid (xcx_bridge_share_name), so two games running together (a co-op host and guest) never share one.
//
// One writer (the game's update thread) and any number of readers, with no locks and no waiting: a sequence counter
// around the one sample. The writer makes the counter odd, writes the sample, then makes it even. A reader copies the
// sample and keeps the copy only if the counter was even and the same before and after the copy; otherwise it tries
// again or keeps its previous sample. The writer never looks at the readers, so a stalled, crashed or missing reader
// cannot hold up the game.
//
// Layout, little-endian, offsets in bytes:
//    0 u32 XBM_MAGIC ("XBRM")      4 u16 XBM_VERSION           6 u16 XBM_HEADER_BYTES (64)
//    8 u32 block bytes (header and sample)                  12 u32 the writer's pid
//   16 u32 XBR_SAMPLE_BYTES        20 u32 state (XBM_OPEN, XBM_CLOSED: the writer has left)
//   24 u64 the writer's session (as in each sample)
//   32 u64 sequence counter: odd while the sample is written; the number of samples published is half of it
//   40 u64 monotonic ns when the sample was published (written under the counter, like the sample)
//   48     reserved (zero)
//   64     the sample, XBR_SAMPLE_BYTES
//
// Header-only, as is xcx_bridge_format.h, so tests can run the writer and a reader without the game
// (tests/xcx_bridge_share_check.c); xcx_bridge_share.c makes the named block.
#pragma once
#include "xcx_bridge_format.h"
#include <stdint.h>
#include <string.h>

#define XBM_MAGIC 0x4D524258u   // "XBRM" in byte order
#define XBM_VERSION 1u
#define XBM_HEADER_BYTES 64u
#define XBM_BYTES (XBM_HEADER_BYTES + XBR_SAMPLE_BYTES)

enum {
    XBM_OFF_MAGIC = 0, XBM_OFF_VERSION = 4, XBM_OFF_HEADER = 6, XBM_OFF_BYTES = 8, XBM_OFF_PID = 12,
    XBM_OFF_SAMPLE_BYTES = 16, XBM_OFF_STATE = 20, XBM_OFF_SESSION = 24, XBM_OFF_SEQ = 32, XBM_OFF_TIME = 40,
    XBM_OFF_SAMPLE = 64,
};
enum { XBM_OPEN = 1, XBM_CLOSED = 2 };

// A new block's header (the counter at 0: nothing published yet).
static inline void xbm_init(uint8_t *b, uint32_t pid, uint64_t session) {
    memset(b, 0, XBM_BYTES);
    xbr_put32(b + XBM_OFF_MAGIC, XBM_MAGIC);
    xbr_put16(b + XBM_OFF_VERSION, XBM_VERSION);
    xbr_put16(b + XBM_OFF_HEADER, XBM_HEADER_BYTES);
    xbr_put32(b + XBM_OFF_BYTES, XBM_BYTES);
    xbr_put32(b + XBM_OFF_PID, pid);
    xbr_put32(b + XBM_OFF_SAMPLE_BYTES, XBR_SAMPLE_BYTES);
    xbr_put32(b + XBM_OFF_STATE, XBM_OPEN);
    xbr_put64(b + XBM_OFF_SESSION, session);
}

static inline uint64_t *xbm_seq(uint8_t *b) { return (uint64_t *)(void *)(b + XBM_OFF_SEQ); }

// The writer: one sample, encoded (xbr_encode). Never waits; a reader copying meanwhile sees the counter change and
// drops its copy. The counter is the host's own uint64_t, which is little-endian on every target we build.
static inline void xbm_publish(uint8_t *b, const uint8_t sample[XBR_SAMPLE_BYTES], uint64_t now_ns) {
    uint64_t *seq = xbm_seq(b);
    const uint64_t s = __atomic_load_n(seq, __ATOMIC_RELAXED);
    __atomic_store_n(seq, s + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);   // the odd count is seen before any byte of the new sample
    memcpy(b + XBM_OFF_SAMPLE, sample, XBR_SAMPLE_BYTES);
    xbr_put64(b + XBM_OFF_TIME, now_ns);
    __atomic_store_n(seq, s + 2, __ATOMIC_RELEASE);   // ... and every byte of it before the even count
}

// A reader: copies the sample into out with copy (memcpy, or a slow copy in a test). 1 with a whole sample and its
// counter in *seq; 0 when the writer was writing (try again) or nothing was published yet.
typedef void *(*XbmCopy)(void *dst, const void *src, size_t n);
static inline int xbm_read_with(uint8_t *b, uint8_t out[XBR_SAMPLE_BYTES], uint64_t *seq_out, XbmCopy copy) {
    uint64_t *seq = xbm_seq(b);
    const uint64_t s1 = __atomic_load_n(seq, __ATOMIC_ACQUIRE);
    if (!s1 || (s1 & 1)) return 0;
    copy(out, b + XBM_OFF_SAMPLE, XBR_SAMPLE_BYTES);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);   // the copy's loads are done before the counter is read again
    const uint64_t s2 = __atomic_load_n(seq, __ATOMIC_RELAXED);
    if (s1 != s2) return 0;
    *seq_out = s1;
    return 1;
}
static inline int xbm_read(uint8_t *b, uint8_t out[XBR_SAMPLE_BYTES], uint64_t *seq_out) {
    return xbm_read_with(b, out, seq_out, memcpy);
}

// The named block (xcx_bridge_share.c): Windows "Local\xcx-bridge-<pid>" (a pagefile-backed mapping, gone when the
// last process holding it closes it), elsewhere the POSIX shared memory object "/xcx-bridge-<pid>" (/dev/shm on
// Linux; removed by xbm_close, left behind by a crash: a reader checks that the pid still runs).
typedef struct {
    uint8_t *b;       // XBM_BYTES, header written; NULL when not open
    void *handle;     // Windows: the mapping
    char name[64];
} XbmBlock;
void xbm_name(char *buf, size_t n, uint32_t pid);
int xbm_create(XbmBlock *m, uint32_t pid, uint64_t session);   // 1: open and published to; 0: could not be made
void xbm_close(XbmBlock *m);                                   // marks it XBM_CLOSED and lets go of it
