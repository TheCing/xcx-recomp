/* Original experimental XCX co-op transport. No game memory or save access. */
#ifndef XCX_COOP_ACTOR_LINK_H
#define XCX_COOP_ACTOR_LINK_H

#include <stdint.h>
#include "coop_action_journal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct XcxCoopTransport XcxCoopTransport;

enum {
    XCX_COOP_LOCOMOTION_KNOWN = 1u,
    XCX_COOP_LOCOMOTION_AIRBORNE = 2u,
    XCX_COOP_LOCOMOTION_DASH = 4u
};

typedef struct XcxCoopState {
    uint32_t area;
    float x, y, z, yaw; /* Game coordinates; yaw in radians. */
    uint32_t locomotion_flags; /* Zero means unknown. AIRBORNE/DASH require KNOWN. */
} XcxCoopState;

typedef struct XcxCoopTransportStats {
    uint64_t sent, received, rejected, io_errors, timeouts;
    uint64_t stale, resets, restarts;
} XcxCoopTransportStats;

/* Single-threaded API: call every function for an instance on the same thread.
   Explicit opt-in only: opening binds UDP to 127.0.0.1, never a LAN interface.
   Accepts only the configured opposite port on 127.0.0.1. Ports must differ and
   the shared session token must be nonzero. The token separates experiments;
   it is NOT authentication or encryption. Returns NULL on failure/unsupported OS.
   Windows loads ws2_32 dynamically; no additional linker library is required. */
XcxCoopTransport *xcx_coop_transport_open(uint16_t local_port, uint16_t remote_port,
                                          uint64_t session_token);
void xcx_coop_transport_close(XcxCoopTransport *transport);

/* Sends one fixed-size versioned datagram immediately, without blocking.
   Returns 1 on success. Finite coordinates within +/-1,000,000 and yaw within
   +/-1,000 radians are required. Locomotion flags must contain only the defined
   bits, with KNOWN set whenever AIRBORNE or DASH is set. Sequence numbers are
   assigned by the sender. Flags describe a sample, not a native action request.
   No actor pointers, combat, rewards, progression or save fields are sent. */
int xcx_coop_transport_send(XcxCoopTransport *transport, const XcxCoopState *state,
                            uint64_t now_ms);

/* Send the complete bounded journal beside a pose. All events retain their
   original source time. Malformed snapshots are refused atomically. The legacy
   send API sends disarmed epoch 1; activating actions later requires a new epoch. */
int xcx_coop_transport_send_actions(XcxCoopTransport *transport, const XcxCoopState *state,
    const XcxCoopActionSnapshot *actions, uint64_t now_ms);

enum {
    XCX_COOP_ACTIONS_BASELINE = 1u,
    XCX_COOP_ACTIONS_DISCONTINUITY = 2u
};
/* Drain validated events accumulated across every accepted packet. Flags are
   lifecycle boundaries, not an event count. Clear the consumer's old schedule
   and preserve same-binding release cleanup BEFORE using out when either flag
   is set. Only events after the latest boundary survive. Repeats never replay.
   Capacity overflow or events older than 250ms discard the whole pending batch
   and fence the receiver. Call once after poll; output is not a native scheduler.
   With NULL out nothing is drained. Unsupported/NULL transports clear out. */
uint32_t xcx_coop_transport_take_actions(XcxCoopTransport *transport, uint64_t now_ms,
    XcxCoopActionBatch *out);
/* Fence only actions and discard their pending queue; poses remain available.
   Call on a change to ineligible action state, not continuously each frame. */
void xcx_coop_transport_reset_actions(XcxCoopTransport *transport, uint64_t now_ms);

/* Drop the displayed pose and require a packet produced AFTER now_ms. Call on
   pause/resume, actor replacement and transitions. Sequence/time high-water marks
   remain intact, so old packets cannot become a new session after a reset. */
void xcx_coop_transport_reset(XcxCoopTransport *transport, uint64_t now_ms);

/* Drain at most 64 packets; return how many valid newer samples were accepted.
   now_ms must use the same machine-wide monotonic clock as send (the runtime uses
   Windows QPC milliseconds). This transport is still localhost-only. A future
   LAN transport needs negotiated clocks/freshness, not these absolute timestamps.
   No polling loop waits for a packet.
   Wrong endpoint, size, magic, version, flags, token, sequence or float values
   are rejected. Packets older than 250 ms or from the future are rejected.
   A pose expires 500 ms after its source timestamp. A >500 ms polling gap resets
   the receive gate; queued packets from before resumption cannot reactivate it.
   A new sender incarnation can restart its sequence without waiting for timeout.
   Up to 64 retired incarnations remain rejected even with a newer timestamp;
   further identity changes fail closed until this transport is reopened.
   Call poll even while the game is loading; suppress send when no actor exists. */
int xcx_coop_transport_poll(XcxCoopTransport *transport, uint64_t now_ms);

/* Get a smoothed pose, or 0 when no live peer exists. Position and shortest-path
   yaw move toward the latest received state with a 100 ms linear blend factor.
   dt_seconds is clamped to [0, 0.1] to bound long-frame jumps. The first sample,
   an area change and a reconnect snap to the new pose (no cross-area blending).
   Locomotion flags always copy the latest accepted target, even when dt is zero;
   they are never interpolated. Failure clears out->locomotion_flags when out is
   non-NULL; the pose fields retain their previous failed-sample behavior.
   This is latest-target smoothing, not clock-synchronized snapshot playback.
   Call once per game frame after poll. The caller must refuse to apply a pose
   whose area differs from its own, and invalidate its actor on area transitions. */
int xcx_coop_transport_sample(XcxCoopTransport *transport, uint64_t now_ms,
                             float dt_seconds, XcxCoopState *out);

const XcxCoopTransportStats *xcx_coop_transport_stats(const XcxCoopTransport *transport);

/* Wire format v4: exactly 404 bytes, little endian. Bytes 0..3 "XCOP", u16
   version=4, u16 reserved=0, u64 session, u32 sequence, u32 area, four IEEE-754
   binary32 values x/y/z/yaw, u64 sender incarnation, u64 source timestamp_ms,
   u32 locomotion_flags at byte 56. Then u64 journal epoch at 60, u64 watermark
   at 68, u32 ready at 76, u32 count at 80, sixteen 20-byte event slots at 84:
   u64 sequence, u64 original source_ms, u32 START/RELEASE. Unused slots are zero.
   Both peers must use v4; previous versions are rejected.
   Incarnation is not authentication. This independent
   local-test protocol must not be exposed to a public network. */

#ifdef __cplusplus
}
#endif
#endif
