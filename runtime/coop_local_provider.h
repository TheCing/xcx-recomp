/* Default-off, single-peer provider policy for the native session experiment.
   This does not install a session, alter guest memory, or open a socket. The
   native bridge owns retained pairs and invokes the original adapter callbacks.
   A validated transport supplies copied packets; all calls use the same owner
   thread identity. Callback pumping belongs at the serialized native boundary. */
#ifndef XCX_COOP_LOCAL_PROVIDER_H
#define XCX_COOP_LOCAL_PROVIDER_H

#include <stddef.h>
#include <stdint.h>

/* XCX_LOCAL_MAX_AGE_MS bounds how old a received packet may be when it is
   delivered. It was 250 ms, which assumed both processes always run short
   frames: one long frame (shader compilation, a burst of enemy promotions;
   V167, V178 and V179 manual sessions) then closed the session. The original
   reliable protocol orders, retransmits and expires its own messages; this
   bound only drops packets older than the peer lease
   (XCX_NATIVE_SESSION_LEASE_MS). */
enum { XCX_LOCAL_PACKET_CAPACITY = 1400, XCX_LOCAL_QUEUE_CAPACITY = 8,
       XCX_LOCAL_MAX_AGE_MS = 10000 };
enum XcxLocalEvent { XCX_LOCAL_READY = 1, XCX_LOCAL_PEER = 2,
                     XCX_LOCAL_DATA = 3, XCX_LOCAL_CLOSED = 4,
                     XCX_LOCAL_PEER_REMOVED = 5 };
enum XcxLocalResult { XCX_LOCAL_OK = 1, XCX_LOCAL_REJECTED = 0,
                      XCX_LOCAL_BUSY = -1, XCX_LOCAL_UNCERTAIN = -2 };
typedef struct XcxLocalProvider XcxLocalProvider;
typedef struct XcxLocalSnapshot {
    uint64_t local_peer, remote_peer, listener, received_sequence;
    uint32_t state, operation, done, queued, faulted, in_callback;
    uint64_t delivered, sent, rejected;
    /* Historical one-shot stages; published means PEER returned normally.
       Neither field asserts that the provider is still connected. */
    uint32_t staged, peer_admitted, peer_published;
} XcxLocalSnapshot;

/* emit returns 1 only when the native callback returned normally. Any other
   result quarantines the provider permanently: no retry, no done predicate,
   no destruction. Never use a timeout to treat an uncertain call as complete.
   PEER_REMOVED must mark the provider-owned peer record disconnected and run
   original removal before CLOSED runs teardown. Close cancels only copied
   receive packets, never the game's notification or command queues. */
typedef int (*XcxLocalEmit)(void *context, uint64_t listener, unsigned event,
                           uint64_t remote_peer, const void *bytes, size_t size);
typedef int (*XcxLocalSend)(void *context, uint64_t remote_peer,
                           const void *bytes, size_t size);

XcxLocalProvider *xcx_local_create(int enabled, uint64_t owner_thread,
                                  uint64_t local_peer, uint64_t remote_peer);
int xcx_local_install_listener(XcxLocalProvider *, uint64_t owner, uint64_t listener);
/* Opt in before connect. Successful READY then completes the local start
   operation; the remote peer remains withheld until admit_peer. The caller
   must establish that the original native peer listener is installed. */
int xcx_local_stage_start(XcxLocalProvider *, uint64_t owner);
/* Call only after every native companion/listener is installed and the local
   transport has established this exact peer. This changes provider policy,
   not any game's readiness field. Completion is published after READY and
   PEER callbacks return successfully, unless staged startup was selected. */
int xcx_local_connect(XcxLocalProvider *, uint64_t owner);
/* Staged owner only, after READY returned and operation succeeded. One-shot:
   no callback here, no retries or admission during callback/pump execution.
   The next pump delivers PEER before any copied DATA. */
int xcx_local_admit_peer(XcxLocalProvider *, uint64_t owner);
int xcx_local_receive(XcxLocalProvider *, uint64_t owner, uint64_t peer,
                      uint64_t sequence, uint64_t source_ms, uint64_t now_ms,
                      const void *bytes, size_t size);
int xcx_local_send(XcxLocalProvider *, uint64_t owner, uint64_t peer,
                   const void *bytes, size_t size, XcxLocalSend, void *context);
/* At most four events per call; callbacks cannot recursively pump or replace
   their listener. Reentrant close is deferred until the current callback and
   pump return. A callback may send; no callback is invoked by receive/send. */
int xcx_local_pump(XcxLocalProvider *, uint64_t owner, uint64_t now_ms,
                   XcxLocalEmit, void *context);
int xcx_local_close(XcxLocalProvider *, uint64_t owner);
int xcx_local_snapshot(XcxLocalProvider *, uint64_t owner, XcxLocalSnapshot *out);
/* Requires close completion, no active call, and a cleared listener. Native
   owners must additionally release their own pairs/tasks before disposing. */
int xcx_local_destroy(XcxLocalProvider *, uint64_t owner);

#endif
