#include "input_live.h"
#include "input_map.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FILE_LIMIT = 65536, EVENT_LIMIT = 16, POLL_MS = 100, HOLD_MIN = 10, HOLD_MAX = 5000 };
enum { LIVE_BUTTON, LIVE_LEFT, LIVE_RIGHT };

typedef struct LiveEvent {
    uint64_t sequence, end_ms, buttons;
    int32_t axes[2];
    int kind;
} LiveEvent;

struct InputLive {
    char *path;
    InputLiveStats stats;
    uint64_t previous_ms, poll_ms;
    int have_clock, have_poll;
    size_t committed;
    LiveEvent events[EVENT_LIMIT];
    // Exact prefix comparison detects a replacement or truncate-and-regrow,
    // including a same-size rewrite. Sequence marks survive either operation.
    unsigned char prior[FILE_LIMIT], snapshot[FILE_LIMIT + 1];
};

typedef struct Token { const unsigned char *p; size_t n; } Token;

static int space(unsigned char c) { return c == ' ' || c == '\t' || c == '\r'; }

static Token token(const unsigned char **p, const unsigned char *end) {
    while (*p != end && space(**p)) ++*p;
    const unsigned char *start = *p;
    while (*p != end && !space(**p)) ++*p;
    return (Token){start, (size_t)(*p - start)};
}

static int decimal(Token t, uint64_t *value) {
    if (!t.n) return 0;
    uint64_t n = 0;
    for (size_t i = 0; i < t.n; ++i) {
        unsigned d = (unsigned)t.p[i] - '0';
        if (d > 9 || n > (UINT64_MAX - d) / 10) return 0;
        n = n * 10 + d;
    }
    *value = n;
    return 1;
}

static int axis(Token t, int32_t *value) {
    int negative = t.n && t.p[0] == '-';
    if (negative) { ++t.p; --t.n; }
    uint64_t n;
    if (!decimal(t, &n) || n > 32767) return 0;
    *value = negative ? -(int32_t)n : (int32_t)n;
    return 1;
}

static int named(Token t, const char *name) {
    size_t n = strlen(name);
    if (t.n != n) return 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = t.p[i];
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if (c != (unsigned char)name[i]) return 0;
    }
    return 1;
}

static void release(InputLive *live) {
    memset(live->events, 0, sizeof live->events);
    live->stats.active = 0;
}

static void line(InputLive *live, const unsigned char *p, const unsigned char *end, uint64_t now) {
    Token seq_token = token(&p, end);
    if (!seq_token.n) return;
    uint64_t sequence;
    if (!decimal(seq_token, &sequence) || !sequence || sequence <= live->stats.last_sequence) {
        ++live->stats.rejected;
        return;
    }
    live->stats.last_sequence = sequence;
    Token action = token(&p, end);
    LiveEvent event = {.sequence = sequence};
    if (named(action, "LSTICK") || named(action, "RSTICK")) {
        event.kind = named(action, "LSTICK") ? LIVE_LEFT : LIVE_RIGHT;
        Token x = token(&p, end), y = token(&p, end);
        if (!axis(x, &event.axes[0]) || !axis(y, &event.axes[1])) goto rejected;
    } else {
        static const struct { const char *name; unsigned bit; } buttons[] = {
            {"A", B_A}, {"B", B_B}, {"X", B_X}, {"Y", B_Y},
            {"LCLICK", B_STICK_L}, {"RCLICK", B_STICK_R}, {"L", B_L}, {"R", B_R},
            {"ZL", B_ZL}, {"ZR", B_ZR}, {"PLUS", B_PLUS}, {"MINUS", B_MINUS},
            {"LEFT", B_LEFT}, {"UP", B_UP}, {"RIGHT", B_RIGHT}, {"DOWN", B_DOWN}
        };
        for (size_t i = 0; i < sizeof buttons / sizeof buttons[0]; ++i)
            if (named(action, buttons[i].name)) { event.buttons = UINT64_C(1) << buttons[i].bit; break; }
        if (!event.buttons) goto rejected;
    }
    uint64_t hold;
    Token duration = token(&p, end);
    if (!decimal(duration, &hold) || hold < HOLD_MIN || hold > HOLD_MAX ||
        token(&p, end).n || now > UINT64_MAX - hold) goto rejected;
    event.end_ms = now + hold;
    for (unsigned i = 0; i < EVENT_LIMIT; ++i) {
        if (live->events[i].end_ms) continue;
        live->events[i] = event;
        ++live->stats.accepted;
        return;
    }
rejected:
    ++live->stats.rejected;
}

static void poll_file(InputLive *live, uint64_t now) {
    ++live->stats.polls;
    FILE *file = fopen(live->path, "rb");
    if (!file) { ++live->stats.io_errors; release(live); return; }
    size_t size = fread(live->snapshot, 1, sizeof live->snapshot, file);
    int failed = ferror(file);
    if (fclose(file)) failed = 1;
    if (failed || size > FILE_LIMIT) {
        ++live->stats.io_errors;
        release(live);
        return;
    }
    size_t start = live->committed;
    if (size < start || memcmp(live->snapshot, live->prior, start)) {
        release(live);
        start = 0;
    }
    const unsigned char *p = live->snapshot + start, *end = live->snapshot + size;
    const unsigned char *newline;
    while ((newline = memchr(p, '\n', (size_t)(end - p)))) {
        line(live, p, newline, now);
        p = newline + 1;
    }
    live->committed = (size_t)(p - live->snapshot);
    memcpy(live->prior, live->snapshot, live->committed);
}

InputLive *input_live_create(const char *path) {
    if (!path || !*path) return NULL;
    InputLive *live = calloc(1, sizeof *live);
    if (!live) return NULL;
    size_t size = strlen(path) + 1;
    live->path = malloc(size);
    if (!live->path) { free(live); return NULL; }
    memcpy(live->path, path, size);
    return live;
}

void input_live_close(InputLive *live) {
    if (!live) return;
    free(live->path);
    free(live);
}

void input_live_apply(InputLive *live, uint64_t now_ms, uint64_t *buttons,
                      int32_t left[2], int32_t right[2]) {
    if (!live || !buttons || !left || !right) return;
    int rollback = live->have_clock && now_ms < live->previous_ms;
    live->previous_ms = now_ms;
    live->have_clock = 1;
    if (rollback) {
        release(live);
        live->poll_ms = now_ms;
        live->have_poll = 1;
    }
    for (unsigned i = 0; i < EVENT_LIMIT; ++i)
        if (live->events[i].end_ms && now_ms >= live->events[i].end_ms) live->events[i].end_ms = 0;
    if (!live->have_poll || now_ms - live->poll_ms >= POLL_MS) {
        live->poll_ms = now_ms;
        live->have_poll = 1;
        poll_file(live, now_ms);
    }
    uint64_t stick_sequence[2] = {0, 0};
    live->stats.active = 0;
    for (unsigned i = 0; i < EVENT_LIMIT; ++i) {
        const LiveEvent *event = &live->events[i];
        if (!event->end_ms) continue;
        ++live->stats.active;
        *buttons |= event->buttons;
        if (event->kind == LIVE_BUTTON) continue;
        int stick = event->kind == LIVE_LEFT ? 0 : 1;
        if (event->sequence <= stick_sequence[stick]) continue;
        stick_sequence[stick] = event->sequence;
        int32_t *out = stick ? right : left;
        out[0] = event->axes[0];
        out[1] = event->axes[1];
    }
}

const InputLiveStats *input_live_stats(const InputLive *live) { return live ? &live->stats : NULL; }
