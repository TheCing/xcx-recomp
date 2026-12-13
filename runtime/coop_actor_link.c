/* Original loopback-only transport for experimental XCX actor control. */
#include "coop_actor_link.h"
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>

enum { PACKET_SIZE = 404, RECEIVE_BUDGET = 64, TIMEOUT_MS = 500, MAX_PACKET_AGE_MS = 250,
       RETIRED_CAPACITY = 64 };

/* Private table avoids adding Winsock to the game's link dependencies. */
typedef struct SocketApi {
    HMODULE module;
    int (WSAAPI *startup)(WORD, LPWSADATA);
    int (WSAAPI *cleanup)(void);
    SOCKET (WSAAPI *socket_fn)(int, int, int);
    int (WSAAPI *close_fn)(SOCKET);
    int (WSAAPI *bind_fn)(SOCKET, const struct sockaddr *, int);
    int (WSAAPI *ioctl_fn)(SOCKET, long, u_long *);
    int (WSAAPI *send_fn)(SOCKET, const char *, int, int, const struct sockaddr *, int);
    int (WSAAPI *recv_fn)(SOCKET, char *, int, int, struct sockaddr *, int *);
    int (WSAAPI *error_fn)(void);
} SocketApi;

struct XcxCoopTransport {
    SocketApi api;
    SOCKET socket_fd;
    struct sockaddr_in peer;
    uint64_t token, received_ms, source_ms, last_poll_ms, accept_after_ms;
    uint64_t incarnation, rx_incarnation;
    uint64_t retired[RETIRED_CAPACITY];
    unsigned retired_count;
    uint32_t tx_sequence, rx_sequence;
    int started, has_peer, polled, have_sequence, reset_gate;
    XcxCoopState target, shown;
    XcxCoopActionReceiver action_receiver;
    XcxCoopActionBatch pending_actions;
    uint32_t action_flags;
    XcxCoopTransportStats stats;
};

static uint16_t network16(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }
static uint32_t get32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void put32(unsigned char *p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (unsigned char)(v >> (8 * i));
}
static uint64_t get64(const unsigned char *p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }
static void put64(unsigned char *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
static float getfloat(const unsigned char *p) {
    uint32_t bits = get32(p);
    float result;
    memcpy(&result, &bits, sizeof result);
    return result;
}
static void putfloat(unsigned char *p, float v) {
    uint32_t bits;
    memcpy(&bits, &v, sizeof bits);
    put32(p, bits);
}
static int valid_state(const XcxCoopState *s) {
    return s && isfinite(s->x) && isfinite(s->y) && isfinite(s->z) && isfinite(s->yaw) &&
        fabsf(s->x) <= 1000000.0f && fabsf(s->y) <= 1000000.0f &&
        fabsf(s->z) <= 1000000.0f && fabsf(s->yaw) <= 1000.0f &&
        !(s->locomotion_flags & ~(uint32_t)(XCX_COOP_LOCOMOTION_KNOWN |
            XCX_COOP_LOCOMOTION_AIRBORNE | XCX_COOP_LOCOMOTION_DASH)) &&
        (!s->locomotion_flags || (s->locomotion_flags & XCX_COOP_LOCOMOTION_KNOWN));
}
/* Use the pure receiver's shape validator without changing transport state.
   A first snapshot is always a baseline (or disarmed), regardless of history age. */
static int valid_actions(const XcxCoopActionSnapshot *v, uint64_t stamp) {
    XcxCoopActionReceiver probe = {0};
    XcxCoopActionBatch ignored;
    return xcx_coop_action_receiver_accept(&probe, 1, stamp, stamp, v, &ignored) != XCX_COOP_JOURNAL_INVALID;
}
static int decode_actions(const unsigned char *b, uint64_t stamp, XcxCoopActionSnapshot *v) {
    memset(v, 0, sizeof *v);
    v->epoch = get64(b + 60); v->watermark = get64(b + 68);
    v->ready = get32(b + 76); v->count = get32(b + 80);
    if (v->count > XCX_COOP_JOURNAL_CAPACITY) return 0;
    for (unsigned i = 0; i < XCX_COOP_JOURNAL_CAPACITY; ++i) {
        const unsigned char *p = b + 84 + i * 20;
        uint64_t sequence = get64(p), source = get64(p + 8);
        uint32_t edge = get32(p + 16);
        if (i < v->count) v->events[i] = (XcxCoopActionEvent){sequence, source, edge};
        else if (sequence || source || edge) return 0;
    }
    return valid_actions(v, stamp);
}
static void action_boundary(XcxCoopTransport *t, uint32_t flags) {
    memset(&t->pending_actions, 0, sizeof t->pending_actions);
    t->action_flags |= flags;
}
void xcx_coop_transport_reset_actions(XcxCoopTransport *t, uint64_t now) {
    if (!t) return;
    /* A caller rolling its clock back cannot lower the latest observed fence. */
    uint64_t fence = t->action_receiver.polled && t->action_receiver.last_tick_ms > now ?
        t->action_receiver.last_tick_ms : now;
    xcx_coop_action_receiver_reset(&t->action_receiver, fence);
    action_boundary(t, XCX_COOP_ACTIONS_DISCONTINUITY);
}
static void collect_actions(XcxCoopTransport *t, int result, const XcxCoopActionBatch *batch, uint64_t now) {
    if (result == XCX_COOP_JOURNAL_BASELINE) action_boundary(t, XCX_COOP_ACTIONS_BASELINE);
    else if (result == XCX_COOP_JOURNAL_DISCONTINUITY) action_boundary(t, XCX_COOP_ACTIONS_DISCONTINUITY);
    else if (result == XCX_COOP_JOURNAL_EVENTS) {
        if (batch->count > XCX_COOP_JOURNAL_CAPACITY - t->pending_actions.count) {
            xcx_coop_transport_reset_actions(t, now);
            return;
        }
        memcpy(t->pending_actions.events + t->pending_actions.count, batch->events,
               batch->count * sizeof batch->events[0]);
        t->pending_actions.count += batch->count;
    }
}
static int load_api(SocketApi *a) {
    /* System directory only: do not load a DLL supplied beside the game. */
    wchar_t path[MAX_PATH];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (!n || n + 12 >= MAX_PATH) return 0;
    memcpy(path + n, L"\\ws2_32.dll", sizeof L"\\ws2_32.dll");
    a->module = LoadLibraryW(path);
    if (!a->module) return 0;
#define LOAD(member, symbol) do { \
    FARPROC proc = GetProcAddress(a->module, symbol); \
    if (!proc) return 0; \
    _Static_assert(sizeof a->member == sizeof proc, "function pointer width"); \
    memcpy(&a->member, &proc, sizeof proc); \
} while (0)
    LOAD(startup, "WSAStartup"); LOAD(cleanup, "WSACleanup");
    LOAD(socket_fn, "socket"); LOAD(close_fn, "closesocket"); LOAD(bind_fn, "bind");
    LOAD(ioctl_fn, "ioctlsocket"); LOAD(send_fn, "sendto"); LOAD(recv_fn, "recvfrom");
    LOAD(error_fn, "WSAGetLastError");
#undef LOAD
    return 1;
}

XcxCoopTransport *xcx_coop_transport_open(uint16_t local_port, uint16_t remote_port, uint64_t token) {
    if (!local_port || !remote_port || local_port == remote_port || !token) return NULL;
    XcxCoopTransport *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->socket_fd = INVALID_SOCKET;
    t->token = token;
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    t->incarnation = (uint64_t)counter.QuadPart ^ ((uint64_t)GetCurrentProcessId() << 32);
    if (!t->incarnation) t->incarnation = 1;
    if (!load_api(&t->api)) goto fail;
    WSADATA info;
    if (t->api.startup(MAKEWORD(2, 2), &info)) goto fail;
    t->started = 1;
    t->socket_fd = t->api.socket_fn(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (t->socket_fd == INVALID_SOCKET) goto fail;
    u_long nonblocking = 1;
    if (t->api.ioctl_fn(t->socket_fd, FIONBIO, &nonblocking)) goto fail;
    struct sockaddr_in local;
    memset(&local, 0, sizeof local);
    local.sin_family = AF_INET;
    local.sin_port = network16(local_port);
    /* In memory, IPv4 loopback is the octet sequence 127,0,0,1. */
    const unsigned char loopback[4] = {127, 0, 0, 1};
    memcpy(&local.sin_addr.s_addr, loopback, sizeof loopback);
    if (t->api.bind_fn(t->socket_fd, (const struct sockaddr *)&local, sizeof local)) goto fail;
    t->peer = local;
    t->peer.sin_port = network16(remote_port);
    return t;
fail:
    xcx_coop_transport_close(t);
    return NULL;
}

void xcx_coop_transport_close(XcxCoopTransport *t) {
    if (!t) return;
    if (t->socket_fd != INVALID_SOCKET && t->api.close_fn) t->api.close_fn(t->socket_fd);
    if (t->started) t->api.cleanup();
    if (t->api.module) FreeLibrary(t->api.module);
    free(t);
}

int xcx_coop_transport_send(XcxCoopTransport *t, const XcxCoopState *s, uint64_t now) {
    const XcxCoopActionSnapshot disarmed = {.epoch = 1};
    return xcx_coop_transport_send_actions(t, s, &disarmed, now);
}
int xcx_coop_transport_send_actions(XcxCoopTransport *t, const XcxCoopState *s,
    const XcxCoopActionSnapshot *actions, uint64_t now) {
    if (!t || !valid_state(s) || !valid_actions(actions, now)) return 0;
    unsigned char b[PACKET_SIZE] = {'X', 'C', 'O', 'P', 4, 0, 0, 0};
    put64(b + 8, t->token);
    put32(b + 16, ++t->tx_sequence);
    put32(b + 20, s->area);
    putfloat(b + 24, s->x); putfloat(b + 28, s->y);
    putfloat(b + 32, s->z); putfloat(b + 36, s->yaw);
    put64(b + 40, t->incarnation);
    put64(b + 48, now);
    put32(b + 56, s->locomotion_flags);
    put64(b + 60, actions->epoch); put64(b + 68, actions->watermark);
    put32(b + 76, actions->ready); put32(b + 80, actions->count);
    for (unsigned i = 0; i < actions->count; ++i) {
        unsigned char *p = b + 84 + i * 20;
        put64(p, actions->events[i].sequence); put64(p + 8, actions->events[i].source_ms);
        put32(p + 16, actions->events[i].edge);
    }
    int n = t->api.send_fn(t->socket_fd, (const char *)b, sizeof b, 0,
                         (const struct sockaddr *)&t->peer, sizeof t->peer);
    if (n == PACKET_SIZE) { ++t->stats.sent; return 1; }
    if (t->api.error_fn() != WSAEWOULDBLOCK) ++t->stats.io_errors;
    return 0;
}

static void clear_pose(XcxCoopTransport *t) {
    t->has_peer = 0;
    memset(&t->target, 0, sizeof t->target);
    memset(&t->shown, 0, sizeof t->shown);
}

void xcx_coop_transport_reset(XcxCoopTransport *t, uint64_t now) {
    if (!t) return;
    clear_pose(t);
    xcx_coop_transport_reset_actions(t, now);
    if (!t->reset_gate || now > t->accept_after_ms) t->accept_after_ms = now;
    t->reset_gate = 1;
    ++t->stats.resets;
}

static void expire(XcxCoopTransport *t, uint64_t now) {
    if (t->has_peer && (now < t->source_ms || now - t->source_ms >= TIMEOUT_MS)) {
        clear_pose(t);
        xcx_coop_transport_reset_actions(t, now);
        ++t->stats.timeouts;
    }
}

int xcx_coop_transport_poll(XcxCoopTransport *t, uint64_t now) {
    if (!t) return 0;
    if (t->polled && (now < t->last_poll_ms || now - t->last_poll_ms > TIMEOUT_MS))
        xcx_coop_transport_reset(t, now);
    t->last_poll_ms = now;
    t->polled = 1;
    expire(t, now);
    if (xcx_coop_action_receiver_tick(&t->action_receiver, now) == XCX_COOP_JOURNAL_DISCONTINUITY)
        action_boundary(t, XCX_COOP_ACTIONS_DISCONTINUITY);
    int accepted = 0;
    for (int i = 0; i < RECEIVE_BUDGET; ++i) {
        /* One surplus byte distinguishes oversized packets from exact-size ones. */
        unsigned char b[PACKET_SIZE + 1];
        struct sockaddr_in from;
        int length = sizeof from;
        int n = t->api.recv_fn(t->socket_fd, (char *)b, sizeof b, 0,
                              (struct sockaddr *)&from, &length);
        if (n == SOCKET_ERROR) {
            int error = t->api.error_fn();
            if (error == WSAEWOULDBLOCK) break;
            if (error == WSAEMSGSIZE) { ++t->stats.rejected; continue; }
            ++t->stats.io_errors;
            break;
        }
        if (n != PACKET_SIZE || length != sizeof from || from.sin_family != AF_INET ||
            from.sin_addr.s_addr != t->peer.sin_addr.s_addr || from.sin_port != t->peer.sin_port ||
            memcmp(b, "XCOP\4\0\0\0", 8) || get64(b + 8) != t->token) {
            ++t->stats.rejected;
            continue;
        }
        uint32_t sequence = get32(b + 16);
        uint32_t delta = sequence - t->rx_sequence;
        uint64_t incarnation = get64(b + 40), stamp = get64(b + 48);
        int restart = t->have_sequence && incarnation != t->rx_incarnation;
        XcxCoopState s = {get32(b + 20), getfloat(b + 24), getfloat(b + 28), getfloat(b + 32), getfloat(b + 36), get32(b + 56)};
        XcxCoopActionSnapshot actions;
        if (!valid_state(&s) || !incarnation || !decode_actions(b, stamp, &actions)) {
            ++t->stats.rejected;
            continue;
        }
        if (stamp > now || now - stamp > MAX_PACKET_AGE_MS ||
            (t->reset_gate && stamp <= t->accept_after_ms)) {
            ++t->stats.rejected;
            ++t->stats.stale;
            continue;
        }
        /* Preserve ordering through timeout/reset. Never switch back to any
           retired sender, even if that predecessor published a newer packet. */
        int retired = restart && t->retired_count == RETIRED_CAPACITY;
        for (unsigned j = 0; restart && j < t->retired_count; ++j)
            if (t->retired[j] == incarnation) retired = 1;
        if (t->have_sequence && (stamp < t->source_ms ||
            (restart ? (retired || stamp <= t->source_ms) : (!delta || delta >= UINT32_C(0x80000000))))) {
            ++t->stats.rejected;
            continue;
        }
        /* Stage ingestion: a statefully malformed journal must not update pose,
           sequence, identity, pending events or receiver state. Action-only
           reset fences may suppress actions while still allowing fresh poses. */
        XcxCoopActionReceiver next_receiver = t->action_receiver;
        XcxCoopActionBatch batch;
        int result = xcx_coop_action_receiver_accept(&next_receiver, incarnation, stamp, now, &actions, &batch);
        if (result == XCX_COOP_JOURNAL_INVALID) { ++t->stats.rejected; continue; }
        if (restart) {
            t->retired[t->retired_count++] = t->rx_incarnation;
            action_boundary(t, XCX_COOP_ACTIONS_DISCONTINUITY);
        }
        t->action_receiver = next_receiver;
        collect_actions(t, result, &batch, now);
        if (!t->has_peer || restart || s.area != t->target.area) t->shown = s;
        t->target = s;
        t->rx_sequence = sequence;
        t->received_ms = now;
        t->source_ms = stamp;
        t->rx_incarnation = incarnation;
        t->have_sequence = 1;
        if (restart) ++t->stats.restarts;
        t->has_peer = 1;
        ++t->stats.received;
        ++accepted;
    }
    return accepted;
}

uint32_t xcx_coop_transport_take_actions(XcxCoopTransport *t, uint64_t now, XcxCoopActionBatch *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!t) return 0;
    expire(t, now);
    if (xcx_coop_action_receiver_tick(&t->action_receiver, now) == XCX_COOP_JOURNAL_DISCONTINUITY)
        action_boundary(t, XCX_COOP_ACTIONS_DISCONTINUITY);
    for (unsigned i = 0; i < t->pending_actions.count; ++i) {
        uint64_t stamp = t->pending_actions.events[i].source_ms;
        if (stamp > now || now - stamp > MAX_PACKET_AGE_MS) {
            xcx_coop_transport_reset_actions(t, now);
            break;
        }
    }
    *out = t->pending_actions;
    uint32_t flags = t->action_flags;
    memset(&t->pending_actions, 0, sizeof t->pending_actions);
    t->action_flags = 0;
    return flags;
}

int xcx_coop_transport_sample(XcxCoopTransport *t, uint64_t now, float dt, XcxCoopState *out) {
    if (!out) return 0;
    out->locomotion_flags = 0;
    if (!t) return 0;
    expire(t, now);
    if (!t->has_peer) return 0;
    if (!isfinite(dt) || dt < 0) dt = 0;
    if (dt > 0.1f) dt = 0.1f;
    float a = dt * 10.0f;
    t->shown.x += (t->target.x - t->shown.x) * a;
    t->shown.y += (t->target.y - t->shown.y) * a;
    t->shown.z += (t->target.z - t->shown.z) * a;
    const float pi = 3.14159265358979323846f;
    float turn = remainderf(t->target.yaw - t->shown.yaw, 2.0f * pi);
    t->shown.yaw = remainderf(t->shown.yaw + turn * a, 2.0f * pi);
    t->shown.locomotion_flags = t->target.locomotion_flags;
    *out = t->shown;
    return 1;
}

const XcxCoopTransportStats *xcx_coop_transport_stats(const XcxCoopTransport *t) {
    return t ? &t->stats : NULL;
}

#else
/* Explicitly unsupported until a non-Windows adapter is tested. Disabled co-op
   still links and behaves normally in the runtime's other platform builds. */
XcxCoopTransport *xcx_coop_transport_open(uint16_t a, uint16_t b, uint64_t c) {
    (void)a; (void)b; (void)c; return NULL;
}
void xcx_coop_transport_close(XcxCoopTransport *t) { (void)t; }
int xcx_coop_transport_send(XcxCoopTransport *t, const XcxCoopState *s, uint64_t n) { (void)t; (void)s; (void)n; return 0; }
int xcx_coop_transport_send_actions(XcxCoopTransport *t, const XcxCoopState *s,
    const XcxCoopActionSnapshot *a, uint64_t n) { (void)t; (void)s; (void)a; (void)n; return 0; }
uint32_t xcx_coop_transport_take_actions(XcxCoopTransport *t, uint64_t n, XcxCoopActionBatch *out) {
    (void)t; (void)n; if (out) memset(out, 0, sizeof *out); return 0;
}
void xcx_coop_transport_reset_actions(XcxCoopTransport *t, uint64_t n) { (void)t; (void)n; }
void xcx_coop_transport_reset(XcxCoopTransport *t, uint64_t n) { (void)t; (void)n; }
int xcx_coop_transport_poll(XcxCoopTransport *t, uint64_t n) { (void)t; (void)n; return 0; }
int xcx_coop_transport_sample(XcxCoopTransport *t, uint64_t n, float d, XcxCoopState *s) {
    (void)t; (void)n; (void)d; if (s) s->locomotion_flags = 0; return 0;
}
const XcxCoopTransportStats *xcx_coop_transport_stats(const XcxCoopTransport *t) { (void)t; return NULL; }
#endif
