/* Original one-enemy diagnostic channel. No game memory or native game calls. */
#ifndef XCX_COOP_ENEMY_CHANNEL_H
#define XCX_COOP_ENEMY_CHANNEL_H

#include <stdint.h>

typedef struct XcxCoopEnemyChannel XcxCoopEnemyChannel;
enum { XCX_COOP_ENEMY_HOST = 1, XCX_COOP_ENEMY_GUEST = 2,
       XCX_COOP_ENEMY_HOST_PORT = 27872, XCX_COOP_ENEMY_GUEST_PORT = 27873 };

typedef struct XcxCoopEnemyState {
    char map[32]; /* Nonempty printable ASCII, NUL within this array. */
    uint32_t scene_type; /* Exact-build candidate 0..6, not loaded-scene proof. */
    uint32_t source_bank_id, group_key; /* Opaque source metadata; group may be shared. */
    uint32_t source_ordinal; /* 0..4095 bounded record index, candidate identity only. */
    uint16_t enemy_data_id, level;
    int32_t hp, max_hp;
    float x, y, z;
} XcxCoopEnemyState;

typedef struct XcxCoopEnemyChannelStatus {
    uint64_t sent, received, rejected, io_errors, timeouts, stale, resets, restarts;
    uint64_t source_ms, received_ms, sender_incarnation;
    uint32_t sequence;
    int live; /* As of the most recent poll/sample/reset; host is never live. */
} XcxCoopEnemyChannelStatus;

/* Explicit, single-threaded, Windows-only opt-in. No global initialization.
   HOST binds 127.0.0.1:27872 and sends only; GUEST binds :27873 and receives only.
   The nonzero shared token separates experiments; it is not authentication.
   Uses system Winsock dynamically, without another linker library. NULL on
   invalid role/token, occupied port, initialization failure or unsupported OS. */
XcxCoopEnemyChannel *xcx_coop_enemy_channel_open(int role, uint64_t token);
void xcx_coop_enemy_channel_close(XcxCoopEnemyChannel *channel);

/* Host only. Finite XYZ within +/-200000, scene 0..6, and 0<=HP<=maxHP with
   positive maxHP are required. No interpolation, game writes or implicit sends.
   now_ms is machine-wide monotonic QPC milliseconds, shared by both processes. */
int xcx_coop_enemy_channel_send(XcxCoopEnemyChannel *channel,
                               const XcxCoopEnemyState *state, uint64_t now_ms);

/* Guest only: nonblocking drain of at most 64 datagrams. Accepts only the host
   loopback port, exact format/token, newer sequence/incarnation and valid fields.
   Source age <=250ms; future timestamps fail. Snapshot expires at age 500ms.
   A polling gap >500ms or clock rollback resets the gate and requires a source
   timestamp strictly after resumption. This absolute clock contract is local
   machine only; it is not suitable for LAN transport without clock negotiation.
   Up to 64 retired sender incarnations stay rejected even with newer timestamps.
   Capacity exhaustion refuses further source changes until reopen; the current
   sender can continue. This does not establish enemy encounter authority. */
int xcx_coop_enemy_channel_poll(XcxCoopEnemyChannel *channel, uint64_t now_ms);
int xcx_coop_enemy_channel_sample(XcxCoopEnemyChannel *channel, uint64_t now_ms,
                                 XcxCoopEnemyState *out);

/* Clears the snapshot and requires a later source timestamp. Ordering high-water
   marks survive reset/expiry. Call for pause, map/target changes and transitions.
   All failed sample calls zero a non-NULL output; NULL context is always inert. */
void xcx_coop_enemy_channel_reset(XcxCoopEnemyChannel *channel, uint64_t now_ms);
const XcxCoopEnemyChannelStatus *xcx_coop_enemy_channel_status(const XcxCoopEnemyChannel *channel);

/* Wire v1, exactly 108 little-endian bytes: "XCEN", u16 version=1, u16 flags=0,
   u64 token, u32 sequence/scene/bank/group/source_ordinal, u16 enemy ID/level, i32 HP/maxHP,
   f32 XYZ, char map[32] (NUL plus zero padding), u64 incarnation/source_ms.
   No native pointers/handles, attack, damage, death, reward or save transaction.
   Caller must validate loaded map/session/lifecycle and identity independently
   before interpreting this observation. This is NOT combat replication. */

#endif
