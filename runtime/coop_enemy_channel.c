/* Original loopback diagnostic transport; shares the project's SocketApi pattern. */
#include "coop_enemy_channel.h"
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>

enum { PACKET_SIZE = 108, RECEIVE_BUDGET = 64, MAX_AGE_MS = 250, EXPIRY_MS = 500,
       RETIRED_CAPACITY = 64 };
typedef struct SocketApi {
    HMODULE module;
    int (WSAAPI *startup)(WORD, LPWSADATA);
    int (WSAAPI *cleanup)(void);
    SOCKET (WSAAPI *socket_fn)(int, int, int);
    int (WSAAPI *close_fn)(SOCKET);
    int (WSAAPI *bind_fn)(SOCKET, const struct sockaddr *, int);
    int (WSAAPI *option_fn)(SOCKET, int, int, const char *, int);
    int (WSAAPI *ioctl_fn)(SOCKET, long, u_long *);
    int (WSAAPI *send_fn)(SOCKET, const char *, int, int, const struct sockaddr *, int);
    int (WSAAPI *recv_fn)(SOCKET, char *, int, int, struct sockaddr *, int *);
    int (WSAAPI *error_fn)(void);
} SocketApi;

struct XcxCoopEnemyChannel {
    SocketApi api;
    SOCKET fd;
    struct sockaddr_in peer;
    uint64_t token, incarnation, last_poll_ms, accept_after_ms;
    uint32_t tx_sequence;
    uint64_t retired[RETIRED_CAPACITY];
    unsigned retired_count;
    int role, started, polled, have_sequence, reset_gate;
    XcxCoopEnemyState latest;
    XcxCoopEnemyChannelStatus status;
};

static uint16_t network16(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }
static uint16_t get16(const unsigned char *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }
static uint32_t get32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t get64(const unsigned char *p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }
static void put16(unsigned char *p, uint16_t v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void put32(unsigned char *p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (unsigned char)(v >> (8 * i));
}
static void put64(unsigned char *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
static float getfloat(const unsigned char *p) {
    uint32_t bits = get32(p);
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}
static void putfloat(unsigned char *p, float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    put32(p, bits);
}
static int map_valid(const char map[32], int canonical) {
    int ended = 0;
    if (!map[0]) return 0;
    for (unsigned i = 0; i < 32; ++i) {
        unsigned char c = (unsigned char)map[i];
        if (!c) ended = 1;
        else if ((ended && canonical) || (!ended && (c < 32 || c > 126))) return 0;
    }
    return ended;
}
static int valid_state(const XcxCoopEnemyState *s, int canonical) {
    return s && map_valid(s->map, canonical) && s->scene_type <= 6 && s->source_ordinal < 4096 &&
        s->hp >= 0 && s->max_hp > 0 && s->hp <= s->max_hp &&
        isfinite(s->x) && isfinite(s->y) && isfinite(s->z) &&
        fabsf(s->x) <= 200000.0f && fabsf(s->y) <= 200000.0f && fabsf(s->z) <= 200000.0f;
}
static int load_api(SocketApi *api) {
    wchar_t path[MAX_PATH];
    UINT length = GetSystemDirectoryW(path, MAX_PATH);
    if (!length || length + 12 >= MAX_PATH) return 0;
    memcpy(path + length, L"\\ws2_32.dll", sizeof L"\\ws2_32.dll");
    api->module = LoadLibraryW(path);
    if (!api->module) return 0;
#define LOAD(member, symbol) do { \
    FARPROC proc = GetProcAddress(api->module, symbol); \
    if (!proc) return 0; \
    _Static_assert(sizeof api->member == sizeof proc, "function pointer width"); \
    memcpy(&api->member, &proc, sizeof proc); \
} while (0)
    LOAD(startup, "WSAStartup"); LOAD(cleanup, "WSACleanup");
    LOAD(socket_fn, "socket"); LOAD(close_fn, "closesocket"); LOAD(bind_fn, "bind");
    LOAD(option_fn, "setsockopt"); LOAD(ioctl_fn, "ioctlsocket");
    LOAD(send_fn, "sendto"); LOAD(recv_fn, "recvfrom"); LOAD(error_fn, "WSAGetLastError");
#undef LOAD
    return 1;
}

XcxCoopEnemyChannel *xcx_coop_enemy_channel_open(int role, uint64_t token) {
    if ((role != XCX_COOP_ENEMY_HOST && role != XCX_COOP_ENEMY_GUEST) || !token) return NULL;
    XcxCoopEnemyChannel *channel = calloc(1, sizeof *channel);
    if (!channel) return NULL;
    channel->fd = INVALID_SOCKET;
    channel->role = role;
    channel->token = token;
    LARGE_INTEGER counter;
    if (!QueryPerformanceCounter(&counter)) goto fail;
    channel->incarnation = (uint64_t)counter.QuadPart ^ ((uint64_t)GetCurrentProcessId() << 32);
    if (!channel->incarnation) channel->incarnation = 1;
    if (!load_api(&channel->api)) goto fail;
    WSADATA info;
    if (channel->api.startup(MAKEWORD(2, 2), &info)) goto fail;
    channel->started = 1;
    channel->fd = channel->api.socket_fn(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (channel->fd == INVALID_SOCKET) goto fail;
    BOOL exclusive = TRUE;
    if (channel->api.option_fn(channel->fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                              (const char *)&exclusive, sizeof exclusive)) goto fail;
    u_long nonblocking = 1;
    if (channel->api.ioctl_fn(channel->fd, FIONBIO, &nonblocking)) goto fail;
    struct sockaddr_in local;
    memset(&local, 0, sizeof local);
    local.sin_family = AF_INET;
    local.sin_port = network16(role == XCX_COOP_ENEMY_HOST ? XCX_COOP_ENEMY_HOST_PORT : XCX_COOP_ENEMY_GUEST_PORT);
    const unsigned char loopback[4] = {127, 0, 0, 1};
    memcpy(&local.sin_addr.s_addr, loopback, sizeof loopback);
    if (channel->api.bind_fn(channel->fd, (const struct sockaddr *)&local, sizeof local)) goto fail;
    channel->peer = local;
    channel->peer.sin_port = network16(role == XCX_COOP_ENEMY_HOST ? XCX_COOP_ENEMY_GUEST_PORT : XCX_COOP_ENEMY_HOST_PORT);
    return channel;
fail:
    xcx_coop_enemy_channel_close(channel);
    return NULL;
}

void xcx_coop_enemy_channel_close(XcxCoopEnemyChannel *channel) {
    if (!channel) return;
    if (channel->fd != INVALID_SOCKET && channel->api.close_fn) channel->api.close_fn(channel->fd);
    if (channel->started) channel->api.cleanup();
    if (channel->api.module) FreeLibrary(channel->api.module);
    free(channel);
}

int xcx_coop_enemy_channel_send(XcxCoopEnemyChannel *channel, const XcxCoopEnemyState *s, uint64_t now) {
    if (!channel || channel->role != XCX_COOP_ENEMY_HOST || !valid_state(s, 0)) return 0;
    unsigned char bytes[PACKET_SIZE] = {'X', 'C', 'E', 'N', 1, 0, 0, 0};
    put64(bytes + 8, channel->token);
    put32(bytes + 16, ++channel->tx_sequence);
    put32(bytes + 20, s->scene_type);
    put32(bytes + 24, s->source_bank_id); put32(bytes + 28, s->group_key);
    put32(bytes + 32, s->source_ordinal);
    put16(bytes + 36, s->enemy_data_id); put16(bytes + 38, s->level);
    put32(bytes + 40, (uint32_t)s->hp); put32(bytes + 44, (uint32_t)s->max_hp);
    putfloat(bytes + 48, s->x); putfloat(bytes + 52, s->y); putfloat(bytes + 56, s->z);
    memcpy(bytes + 60, s->map, (size_t)((const char *)memchr(s->map, 0, 32) - s->map));
    put64(bytes + 92, channel->incarnation); put64(bytes + 100, now);
    int sent = channel->api.send_fn(channel->fd, (const char *)bytes, sizeof bytes, 0,
                                    (const struct sockaddr *)&channel->peer, sizeof channel->peer);
    if (sent == PACKET_SIZE) { ++channel->status.sent; return 1; }
    if (channel->api.error_fn() != WSAEWOULDBLOCK) ++channel->status.io_errors;
    return 0;
}

static void clear_sample(XcxCoopEnemyChannel *channel) {
    channel->status.live = 0;
    memset(&channel->latest, 0, sizeof channel->latest);
}
void xcx_coop_enemy_channel_reset(XcxCoopEnemyChannel *channel, uint64_t now) {
    if (!channel) return;
    clear_sample(channel);
    if (!channel->reset_gate || now > channel->accept_after_ms) channel->accept_after_ms = now;
    channel->reset_gate = 1;
    ++channel->status.resets;
}
static void expire(XcxCoopEnemyChannel *channel, uint64_t now) {
    if (channel->status.live && (now < channel->status.source_ms || now - channel->status.source_ms >= EXPIRY_MS)) {
        clear_sample(channel);
        ++channel->status.timeouts;
    }
}

int xcx_coop_enemy_channel_poll(XcxCoopEnemyChannel *channel, uint64_t now) {
    if (!channel || channel->role != XCX_COOP_ENEMY_GUEST) return 0;
    if (channel->polled && (now < channel->last_poll_ms || now - channel->last_poll_ms > EXPIRY_MS))
        xcx_coop_enemy_channel_reset(channel, now);
    channel->last_poll_ms = now;
    channel->polled = 1;
    expire(channel, now);
    int accepted = 0;
    for (int i = 0; i < RECEIVE_BUDGET; ++i) {
        unsigned char bytes[PACKET_SIZE + 1];
        struct sockaddr_in from;
        int length = sizeof from;
        int received = channel->api.recv_fn(channel->fd, (char *)bytes, sizeof bytes, 0,
                                             (struct sockaddr *)&from, &length);
        if (received == SOCKET_ERROR) {
            int error = channel->api.error_fn();
            if (error == WSAEWOULDBLOCK) break;
            if (error == WSAEMSGSIZE) { ++channel->status.rejected; continue; }
            ++channel->status.io_errors;
            break;
        }
        if (received != PACKET_SIZE || length != sizeof from || from.sin_family != AF_INET ||
            from.sin_addr.s_addr != channel->peer.sin_addr.s_addr || from.sin_port != channel->peer.sin_port ||
            memcmp(bytes, "XCEN\1\0\0\0", 8) || get64(bytes + 8) != channel->token) {
            ++channel->status.rejected;
            continue;
        }
        XcxCoopEnemyState state = {0};
        state.scene_type = get32(bytes + 20);
        state.source_bank_id = get32(bytes + 24); state.group_key = get32(bytes + 28);
        state.source_ordinal = get32(bytes + 32);
        state.enemy_data_id = get16(bytes + 36); state.level = get16(bytes + 38);
        uint32_t hp = get32(bytes + 40), max_hp = get32(bytes + 44);
        if (hp > INT32_MAX || max_hp > INT32_MAX) { ++channel->status.rejected; continue; }
        state.hp = (int32_t)hp; state.max_hp = (int32_t)max_hp;
        state.x = getfloat(bytes + 48); state.y = getfloat(bytes + 52); state.z = getfloat(bytes + 56);
        memcpy(state.map, bytes + 60, 32);
        uint32_t sequence = get32(bytes + 16), delta = sequence - channel->status.sequence;
        uint64_t incarnation = get64(bytes + 92), stamp = get64(bytes + 100);
        int restart = channel->have_sequence && incarnation != channel->status.sender_incarnation;
        if (!valid_state(&state, 1) || !incarnation) { ++channel->status.rejected; continue; }
        if (stamp > now || now - stamp > MAX_AGE_MS ||
            (channel->reset_gate && stamp <= channel->accept_after_ms)) {
            ++channel->status.rejected; ++channel->status.stale; continue;
        }
        // A predecessor must never regain authority merely by publishing later.
        // Retire identities across resets/expiry; exhaustion refuses new owners.
        int retired = restart && channel->retired_count == RETIRED_CAPACITY;
        for (unsigned j=0;restart && j<channel->retired_count;j++)
            if (channel->retired[j] == incarnation) retired=1;
        if (channel->have_sequence && (stamp < channel->status.source_ms ||
            (restart ? (retired || stamp <= channel->status.source_ms) : (!delta || delta >= UINT32_C(0x80000000))))) {
            ++channel->status.rejected; continue;
        }
        if (restart) channel->retired[channel->retired_count++]=channel->status.sender_incarnation;
        channel->latest = state;
        channel->status.sequence = sequence;
        channel->status.source_ms = stamp;
        channel->status.received_ms = now;
        channel->status.sender_incarnation = incarnation;
        channel->have_sequence = 1;
        channel->status.live = 1;
        channel->status.restarts += (uint64_t)restart;
        ++channel->status.received;
        ++accepted;
    }
    return accepted;
}

int xcx_coop_enemy_channel_sample(XcxCoopEnemyChannel *channel, uint64_t now, XcxCoopEnemyState *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!channel || channel->role != XCX_COOP_ENEMY_GUEST) return 0;
    expire(channel, now);
    if (!channel->status.live) return 0;
    *out = channel->latest;
    return 1;
}
const XcxCoopEnemyChannelStatus *xcx_coop_enemy_channel_status(const XcxCoopEnemyChannel *channel) {
    return channel ? &channel->status : NULL;
}

#else
XcxCoopEnemyChannel *xcx_coop_enemy_channel_open(int role, uint64_t token) { (void)role; (void)token; return NULL; }
void xcx_coop_enemy_channel_close(XcxCoopEnemyChannel *channel) { (void)channel; }
int xcx_coop_enemy_channel_send(XcxCoopEnemyChannel *c, const XcxCoopEnemyState *s, uint64_t n) {
    (void)c; (void)s; (void)n; return 0;
}
void xcx_coop_enemy_channel_reset(XcxCoopEnemyChannel *c, uint64_t n) { (void)c; (void)n; }
int xcx_coop_enemy_channel_poll(XcxCoopEnemyChannel *c, uint64_t n) { (void)c; (void)n; return 0; }
int xcx_coop_enemy_channel_sample(XcxCoopEnemyChannel *c, uint64_t n, XcxCoopEnemyState *out) {
    (void)c; (void)n; if (out) memset(out, 0, sizeof *out); return 0;
}
const XcxCoopEnemyChannelStatus *xcx_coop_enemy_channel_status(const XcxCoopEnemyChannel *c) { (void)c; return NULL; }
#endif
