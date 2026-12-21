// The bridge's background block (runtime/xcx_bridge_bg.h, .c) without the game, run by tests/xcx_bridge_bg_test.py:
//   race          a producer thread publishing as fast as it can against a reader with a slow copy: every picture
//                 kept is whole (all its pixels and its size belong to its stamp), and without the counter's check
//                 the same copies do tear (the control)
//   cases         the newest of two slots, a slot left odd by a dead producer, both odd, nothing yet, a bad size, a
//                 destination too small, and a size the producer refuses
//   serve <pid>   makes the named block as the game does, moves "now" on every millisecond, reads the pictures a
//                 producer in another process publishes, and when its input ends prints what it read and closes it
#include "xcx_bridge_bg.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static void sleep_us(long us) {
    struct timespec t = {us / 1000000, (us % 1000000) * 1000};
    nanosleep(&t, NULL);
}

// Picture n: (16 + n % 48) x (8 + n % 24) pixels, each the 32-bit value n * 2654435761.
static uint32_t pw(uint64_t n) { return 16 + (uint32_t)(n % 48); }
static uint32_t ph(uint64_t n) { return 8 + (uint32_t)(n % 24); }
static uint32_t px(uint64_t n) { return (uint32_t)(n * 2654435761u); }
static void picture(uint64_t n, uint32_t *out) {
    for (uint32_t i = 0; i < pw(n) * ph(n); i++) out[i] = px(n);
}
static int whole(uint64_t n, uint32_t w, uint32_t h, const uint32_t *p) {
    if (w != pw(n) || h != ph(n)) return 0;
    for (uint32_t i = 0; i < w * h; i++) if (p[i] != px(n)) return 0;
    return 1;
}

static uint8_t *blk;
static volatile int stop;
static uint64_t published;

static void *producer(void *arg) {
    (void)arg;
    static uint32_t buf[64 * 32];
    for (uint64_t n = 1; !stop; n++) {
        picture(n, buf);
        xbg_publish(blk, pw(n), ph(n), n, n, 7, (const uint8_t *)buf);
        __atomic_store_n(&published, n, __ATOMIC_RELEASE);
    }
    return NULL;
}

static void *slow_copy(void *dst, const void *src, size_t n) {   // half, a pause, the rest
    memcpy(dst, src, n / 2);
    for (volatile int i = 0; i < 20000; i++) {}   // a busy pause: a sleep is a whole timer tick on Windows
    memcpy((uint8_t *)dst + n / 2, (const uint8_t *)src + n / 2, n - n / 2);
    return dst;
}

static int race(void) {
    blk = calloc(1, (size_t)XBG_BYTES);
    if (!blk) return printf("FAIL no memory\n"), 1;
    xbg_init(blk, 1);
    pthread_t t;
    if (pthread_create(&t, NULL, producer, NULL)) return printf("FAIL no thread\n"), 1;
    while (!__atomic_load_n(&published, __ATOMIC_ACQUIRE)) sleep_us(100);   // the producer has started
    static uint32_t out[64 * 32];
    unsigned kept = 0, torn = 0, broken = 0, unchecked_torn = 0, backwards = 0;
    uint64_t last = 0;
    for (int i = 0; i < 5000; i++) {
        XbgPicture p;
        int r = xbg_read_with(blk, &p, (uint8_t *)out, sizeof out, slow_copy);
        if (r == XBG_OK) {
            kept++;
            broken += !whole(p.stamp, p.w, p.h, out);
            backwards += p.seq < last;
            last = p.seq;
        } else if (r == XBG_TORN) {
            torn++;
        } else if (r != XBG_NONE) {
            broken++;
        }
        // the control: the same slow copy of the newest slot, the counter not checked
        const uint64_t a = *xbg_seq(blk, 0), c = *xbg_seq(blk, 1);
        uint8_t *s = xbg_slot(blk, a >= c ? 0 : 1);
        const uint64_t n = xbg_get64(s + XBG_S_STAMP);
        const uint32_t w = xbg_get32(s + XBG_S_W), h = xbg_get32(s + XBG_S_H);
        if (n && w <= 64 && h <= 32) {
            slow_copy(out, s + XBG_S_PIXELS, 4ull * w * h);
            unchecked_torn += !whole(n, w, h, out);
        }
    }
    stop = 1;
    pthread_join(t, NULL);
    printf("race: %llu published, %u kept, %u torn and dropped, %u broken kept, %u backwards, %u torn unchecked\n",
           (unsigned long long)published, kept, torn, broken, backwards, unchecked_torn);
    free(blk);
    return broken || backwards || !kept || !unchecked_torn;
}

static int fails;
#define CHECK(c, what) do { if (!(c)) { printf("FAIL %s\n", what); fails++; } } while (0)

static int cases(void) {
    blk = calloc(1, (size_t)XBG_BYTES);
    if (!blk) return printf("FAIL no memory\n"), 1;
    xbg_init(blk, 1);
    static uint32_t buf[64 * 32], out[64 * 32];
    XbgPicture p;
    CHECK(xbg_read(blk, &p, (uint8_t *)out, sizeof out) == XBG_NONE, "nothing published: none");
    for (uint64_t n = 1; n <= 3; n++) picture(n, buf), xbg_publish(blk, pw(n), ph(n), n, n, 7, (const uint8_t *)buf);
    CHECK(xbg_read(blk, &p, (uint8_t *)out, sizeof out) == XBG_OK && p.stamp == 3 && whole(3, p.w, p.h, out),
          "three published: the third");
    CHECK(*xbg_seq(blk, 0) == 6 && *xbg_seq(blk, 1) == 4, "the slots alternate, one count");
    XbgPicture q;
    CHECK(xbg_peek(blk, &q) == XBG_OK && q.stamp == 3 && q.w == pw(3), "peek: the newest");
    *xbg_seq(blk, 0) = 7;   // a producer died writing slot 0
    CHECK(xbg_read(blk, &p, (uint8_t *)out, sizeof out) == XBG_OK && p.stamp == 2, "newest being written: the other");
    picture(4, buf), xbg_publish(blk, pw(4), ph(4), 4, 4, 7, (const uint8_t *)buf);
    CHECK(*xbg_seq(blk, 1) == 10, "after a dead producer's odd count, the next count is past it");
    CHECK(xbg_read(blk, &p, (uint8_t *)out, sizeof out) == XBG_OK && p.stamp == 4, "the next producer's picture");
    *xbg_seq(blk, 1) = 11;
    CHECK(xbg_read(blk, &p, (uint8_t *)out, sizeof out) == XBG_TORN, "both being written: torn");
    *xbg_seq(blk, 1) = 12, *xbg_seq(blk, 0) = 2;
    xbr_put32(xbg_slot(blk, 1) + XBG_S_W, 0);
    CHECK(xbg_read(blk, &p, (uint8_t *)out, sizeof out) == XBG_BAD, "a whole picture of width 0: bad");
    xbr_put32(xbg_slot(blk, 1) + XBG_S_W, pw(4));
    CHECK(xbg_read(blk, &p, (uint8_t *)out, 16) == XBG_SMALL, "too big for the destination: small");
    CHECK(!xbg_publish(blk, XBG_MAX_W + 1, 1, 9, 9, 7, (const uint8_t *)buf), "wider than the largest: refused");
    CHECK(!xbg_publish(blk, 0, 1, 9, 9, 7, (const uint8_t *)buf), "width 0: refused");
    CHECK(*xbg_seq(blk, 1) == 12 && *xbg_seq(blk, 0) == 2, "a refused picture writes nothing");
    xbg_set_now(blk, 1234, 5);
    CHECK(xbg_now(blk) == 1234 && xbg_get32(blk + XBG_OFF_MAGIC) == XBG_MAGIC && xbg_get32(blk + XBG_OFF_MAX_W) == XBG_MAX_W,
          "the header");
    xbg_set_shown(blk, 1230, 1233);
    CHECK(xbg_get64(blk + XBG_OFF_SHOWN_STAMP) == 1230 && xbg_get64(blk + XBG_OFF_SHOWN_AT) == 1233,
          "the picture the game drew goes back into the header");
    xbr_put32(xbg_slot(blk, 0) + XBG_S_AHEAD, 2500);
    *xbg_seq(blk, 0) = 14;
    CHECK(xbg_read(blk, &p, (uint8_t *)out, sizeof out) == XBG_OK && p.ahead == 2500, "the frames ahead are read");
    free(blk);
    printf("cases: %d failed\n", fails);
    return fails != 0;
}

static void *ticker(void *arg) {
    XbgBlock *m = arg;
    for (uint64_t f = 1; !stop; f++) xbg_set_now(m->b, f, f), sleep_us(1000);
    return NULL;
}

static int serve(uint32_t pid) {
    XbgBlock m;
    if (!xbg_create(&m, pid)) return printf("FAIL the block could not be made\n"), 1;
    printf("ready %s\n", m.name);
    fflush(stdout);
    pthread_t t;
    if (pthread_create(&t, NULL, ticker, &m)) return printf("FAIL no thread\n"), 1;
    uint8_t *out = malloc(4ull * XBG_MAX_W * XBG_MAX_H);
    unsigned ok = 0, torn = 0;
    XbgPicture last = {0};
    uint64_t age = 0;
    uint32_t first = 0;
    for (int c; (c = getchar()) != EOF;) {   // a line from the test: read the newest picture now
        if (c != '\n') continue;
        XbgPicture p;
        int r = xbg_read(m.b, &p, out, 4ull * XBG_MAX_W * XBG_MAX_H);
        if (r == XBG_OK) ok++, last = p, age = xbg_now(m.b) - p.stamp, memcpy(&first, out, 4);
        else torn += r == XBG_TORN;
        printf("read %d %ux%u stamp %llu age %llu producer %u first %08x\n", r, last.w, last.h,
               (unsigned long long)last.stamp, (unsigned long long)age, last.producer, first);
        fflush(stdout);
    }
    stop = 1;
    pthread_join(t, NULL);
    printf("served: %u read, %u torn\n", ok, torn);
    xbg_close(&m);
    free(out);
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "race")) return race();
    if (argc >= 2 && !strcmp(argv[1], "cases")) return cases();
    if (argc >= 3 && !strcmp(argv[1], "serve")) return serve((uint32_t)strtoul(argv[2], NULL, 10));
    printf("usage: xcx_bridge_bg_check race | cases | serve <pid>\n");
    return 2;
}
