// The bridge's shared-memory block (runtime/xcx_bridge_share.h, .c) without the game, for tests/xcx_bridge_share_test.py.
//
//   xcx_bridge_share_check selftest <reads>   a writer thread publishes as fast as it can while a reader copies each
//                                             sample slowly (a pause in the middle of the copy): every copy the reader
//                                             keeps must be one whole sample, and some must have been turned down;
//                                             the same copies without the counter must come out torn (the control)
//   xcx_bridge_share_check serve <seconds> [rate <hz>] [version <n>] [size <n>]
//                                             makes this process's named block and publishes synthetic samples (as fast
//                                             as it can, or <hz> a second) for that long, then closes it; prints
//                                             "serving pid <pid> <name>" first. version and size write a wrong header
//                                             field, for the reader's refusals.
//
// A synthetic sample k: every field follows from k (synthetic), so a copy made of two samples shows.
#include "xcx_bridge_share.h"
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#define getpid() GetCurrentProcessId()
#else
#include <unistd.h>
#endif

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void synthetic(uint64_t k, uint8_t out[XBR_SAMPLE_BYTES]) {
    XbrSample s = {0};
    memcpy(s.build, "2.0.0", 6);
    const float f = (float)(k % 100000);   // exact in a float
    s.session = 0x5eed, s.scene = (uint32_t)(k / 1000), s.zone = (uint32_t)(k % 5000);
    s.flags = XBR_LOADED | XBR_LEADER | XBR_FACING | XBR_CAMERA | XBR_VIEWPORT;
    s.seq = k, s.update = k, s.cam_update = k, s.cam_job = k, s.frame = k + 1000;
    s.time_ns = k * 1000, s.cam_time_ns = k * 1000 + 1;
    for (int i = 0; i < 12; i++) s.view[i] = f + (float)i, s.proj[i] = f - (float)i;
    for (int i = 0; i < 4; i++) s.viewport[i] = f * 2 + (float)i;
    s.target[0] = (uint32_t)k, s.target[1] = (uint32_t)(k >> 32);
    for (int i = 0; i < 3; i++) s.pos[i] = f + 0.5f * (float)i;
    s.facing = f;
    s.enemy.track = (uint32_t)k, s.enemy.seen = k, s.enemy.hp = (int32_t)(k % 100000);
    for (int i = 0; i < 3; i++) s.enemy.pos[i] = f - 0.5f * (float)i;
    xbr_encode(&s, out);
}

// 1 when the bytes are synthetic sample k for the k in its seq field: one whole sample.
static int whole(const uint8_t b[XBR_SAMPLE_BYTES]) {
    uint64_t k = 0;
    for (int i = 0; i < 8; i++) k |= (uint64_t)b[XBR_OFF_SEQ + i] << (8 * i);
    uint8_t want[XBR_SAMPLE_BYTES];
    synthetic(k, want);
    return !memcmp(b, want, XBR_SAMPLE_BYTES);
}

// ---------------------------------------------------------------- selftest
static uint8_t *blk;
static volatile int stop;
static uint64_t published;

static void *writer(void *arg) {
    (void)arg;
    uint8_t b[XBR_SAMPLE_BYTES];
    for (uint64_t k = 1; !stop; k++) {
        synthetic(k, b);
        xbm_publish(blk, b, now_ns());
        published = k;
    }
    return NULL;
}

static void *slow_copy(void *dst, const void *src, size_t n) {   // half, a pause, the rest
    memcpy(dst, src, n / 2);
    for (volatile int i = 0; i < 20000; i++) {}
    sched_yield();
    memcpy((uint8_t *)dst + n / 2, (const uint8_t *)src + n / 2, n - n / 2);
    return dst;
}

static int selftest(long reads) {
    XbmBlock m;
    if (!xbm_create(&m, (uint32_t)getpid(), 0x5eed)) return printf("FAIL cannot make %s\n", m.name), 1;
    blk = m.b;
    pthread_t t;
    if (pthread_create(&t, NULL, writer, NULL)) return printf("FAIL no thread\n"), 1;
    long kept = 0, turned_down = 0, torn = 0, fast_kept = 0;
    uint64_t last = 0, seq;
    uint8_t out[XBR_SAMPLE_BYTES];
    while (kept < reads) {
        if (!xbm_read_with(blk, out, &seq, slow_copy)) {
            turned_down++;
            continue;
        }
        kept++;
        if (!whole(out) || seq < last) torn++;
        last = seq;
    }
    for (long i = 0; i < reads; i++)   // and with a plain copy
        if (xbm_read(blk, out, &seq)) fast_kept++, torn += !whole(out);
    // The control: the same slow copy without the counter must tear while the writer runs. On a busy machine the
    // writer thread can be off its core for a while, so copy until one tears, for up to 5 s.
    long unchecked_torn = 0, unchecked = 0;
    for (const uint64_t end = now_ns() + 5000000000ull; !unchecked_torn && now_ns() < end; unchecked++)
        slow_copy(out, blk + XBM_OFF_SAMPLE, XBR_SAMPLE_BYTES), unchecked_torn += !whole(out);
    stop = 1;
    pthread_join(t, NULL);
    xbm_close(&m);
    printf("selftest: %llu published, slow reader kept %ld and turned down %ld, fast reader kept %ld, torn %ld; "
           "without the counter, copy %ld was torn\n",
           (unsigned long long)published, kept, turned_down, fast_kept, torn, unchecked_torn ? unchecked : 0);
    if (torn) return printf("FAIL a torn copy was kept\n"), 1;
    if (!turned_down) return printf("FAIL the slow reader never met a write: the test did not test\n"), 1;
    if (!fast_kept) return printf("FAIL the fast reader kept nothing\n"), 1;
    if (!unchecked_torn) return printf("FAIL no copy without the counter tore in 5 s: a tear would not show\n"), 1;
    printf("xcx_bridge_share_check: ok\n");
    return 0;
}

// ---------------------------------------------------------------- serve
static int serve(int argc, char **argv) {
    double seconds = atof(argv[2]), rate = 0;
    long version = -1, size = -1;
    for (int i = 3; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "rate")) rate = atof(argv[i + 1]);
        else if (!strcmp(argv[i], "version")) version = atol(argv[i + 1]);
        else if (!strcmp(argv[i], "size")) size = atol(argv[i + 1]);
    }
    XbmBlock m;
    if (!xbm_create(&m, (uint32_t)getpid(), 0x5eed)) return printf("FAIL cannot make %s\n", m.name), 1;
    if (version >= 0) xbr_put16(m.b + XBM_OFF_VERSION, (uint16_t)version);
    if (size >= 0) xbr_put32(m.b + XBM_OFF_SAMPLE_BYTES, (uint32_t)size);
    printf("serving pid %u %s\n", (unsigned)getpid(), m.name);
    fflush(stdout);
    const uint64_t t0 = now_ns(), end = t0 + (uint64_t)(seconds * 1e9);
    uint8_t b[XBR_SAMPLE_BYTES];
    uint64_t k = 0;
    for (uint64_t t = t0; t < end; t = now_ns()) {
        if (rate > 0 && (double)(t - t0) * rate < (double)k * 1e9) {
            sched_yield();
            continue;
        }
        synthetic(++k, b);
        xbm_publish(m.b, b, t);
    }
    xbm_close(&m);
    printf("served %llu samples\n", (unsigned long long)k);
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "selftest")) return selftest(atol(argv[2]));
    if (argc >= 3 && !strcmp(argv[1], "serve")) return serve(argc, argv);
    fprintf(stderr, "usage: xcx_bridge_share_check selftest <reads> | serve <seconds> [rate <hz>] [version <n>] "
                    "[size <n>]\n");
    return 2;
}
