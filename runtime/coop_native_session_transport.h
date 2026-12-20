/* Isolated localhost transport for the explicit original-session experiment.
   No guest access, native calls, provider callbacks, or clock readiness writes. */
#ifndef XCX_COOP_NATIVE_SESSION_TRANSPORT_H
#define XCX_COOP_NATIVE_SESSION_TRANSPORT_H
#include <stddef.h>
#include <stdint.h>
#include "coop_native_net.h"

enum { XCX_NATIVE_SESSION_HOST=1, XCX_NATIVE_SESSION_GUEST=2,
       XCX_NATIVE_SESSION_HOST_PORT=27880, XCX_NATIVE_SESSION_GUEST_PORT=27881,
       XCX_NATIVE_SESSION_PACKET_CAPACITY=1400, XCX_NATIVE_SESSION_QUEUE_CAPACITY=8,
       XCX_NATIVE_SESSION_POLL_LIMIT=8,
       /* V180: a peer is alive while its datagrams keep arriving (receipt
          time, so a long local frame does not count against it), and a
          packet stays deliverable for the same span. These were 3000 ms and
          250 ms of source time, which closed sessions on long frames. */
       XCX_NATIVE_SESSION_LEASE_MS=10000, XCX_NATIVE_SESSION_MAX_AGE_MS=10000,
       XCX_NATIVE_SESSION_EVENT_IDS=32 };
typedef struct XcxNativeSessionTransport XcxNativeSessionTransport;
typedef struct XcxNativeSessionPacket {
    uint64_t peer_id, sequence, source_ms;
    unsigned service; /* 0 original native record, 1 local-provider service body. */
    size_t size;
    unsigned char bytes[XCX_NATIVE_SESSION_PACKET_CAPACITY];
} XcxNativeSessionPacket;
typedef struct XcxNativeSessionTransportStats {
    uint64_t sent, received, rejected, replayed, blocked_events;
    uint64_t dropped; /* V182: datagrams lost to a harmless socket error */
    /* V183: distinct original event IDs carried by the passthrough rule. */
    unsigned event_ids_sent, event_ids_received;
    uint16_t events_sent[XCX_NATIVE_SESSION_EVENT_IDS], events_received[XCX_NATIVE_SESSION_EVENT_IDS];
    size_t blocked_size; unsigned char blocked_head[96]; /* V184: last blocked outbound packet */
    uint64_t local_incarnation, remote_incarnation, session_nonce;
    uint32_t queued, ready, failed;
    int socket_error;
} XcxNativeSessionTransportStats;

/* Default0. Configure only before the first valid initialize call in this
   process. Returns1 if accepted,0 once sealed. Enables bounded type3 framing
   only; native owner/baseline/slot/ACK admission remains the caller's duty. */
int xcx_native_session_transport_players(int enabled);
/* Default0, sealed with players. Requires players enabled as well. Extends
   framing to bounded type4 full/delta records, with no enemy ID discovery or
   native admission authority. Full-first/ownership/history remain in flow. */
int xcx_native_session_transport_enemies(int enabled);
/* V183, default 0, sealed with players: passthrough carries every original
   event with an exact length prefix, not only clock/roster/property events. */
int xcx_native_session_transport_events(int enabled);

/* V434 online mode (native_net = online). Default off: the split-screen pair
   on fixed loopback ports, unchanged. Configure before the first initialize.
   With it the socket is bound to bind_address:bind_port (network byte order;
   port 0: the host's default port 27880, any port for the guest), the peer is
   not a fixed address but whoever proves the session key (coop_native_net.h),
   every envelope travels authenticated and encrypted, an envelope's time is
   its arrival (two computers have two clocks), messaging envelopes are
   retransmitted by the link, and nothing times out before a connection. */
typedef struct XcxNativeSessionOnline {
    int enabled,have_key;
    uint32_t bind_address,peer_address; uint16_t bind_port,peer_port;
    /* How long the peer may be silent after a connection before the session
       ends (0: XCX_NATIVE_SESSION_LEASE_MS, the split-screen value). */
    uint64_t silence_ms;
    unsigned link; /* XCX_NATIVE_NET_LINK_*; both games must use the same */
    unsigned char key[XCX_NATIVE_NET_KEY_BYTES];
} XcxNativeSessionOnline;
typedef struct XcxNativeSessionTransport XcxNativeSessionTransport;
int xcx_native_session_transport_online(const XcxNativeSessionOnline *);
/* Before a connection only: a corrected key and/or peer address. */
int xcx_native_session_transport_online_update(XcxNativeSessionTransport *,const unsigned char *key,uint32_t address,uint16_t port);
int xcx_native_session_transport_net_stats(const XcxNativeSessionTransport *,XcxNativeNetStats *);
/* Online only (no effect on the split-screen pair): this game is ending the
   session. The peer is told at once (the CLOSE envelope, three times against
   loss) so that it does not keep a session with a game that no longer takes
   part, and nothing further is sent. Without this the peer only notices
   through the lease, and not at all while this game's remaining owners still
   send. Returns 1 if sent. */
int xcx_native_session_transport_farewell(XcxNativeSessionTransport *);
/* Milliseconds since the connected peer's last envelope (0 before a connection). Readout only. */
uint64_t xcx_native_session_transport_silent_ms(XcxNativeSessionTransport *);

/* Windows only. Role is1/2; nonzero token is shared explicitly by this run.
   Opens exclusive fixed loopback ports and generates fresh OS-random process
   incarnation plus host session nonce. A token is isolation, not authentication.
   Every call, including close/status, belongs to the actual opening OS thread.
   No worker is started. Returns NULL for invalid configuration/unsupported OS.
   Original native peer IDs are fixed host1/guest2; these are replacement policy,
   not a claim about the original service's host-ID assignment. */
XcxNativeSessionTransport *xcx_native_session_transport_initialize(uint32_t role, uint64_t token);
/* Milestone 2 late join: the host may wait longer than the default 90 s for
   the guest's first handshake (90 s to 1 h; before READY only). */
void xcx_native_session_transport_set_handshake_ms(XcxNativeSessionTransport *, uint64_t ms);
void xcx_native_session_transport_close(XcxNativeSessionTransport *);
uint64_t xcx_native_session_transport_local_id(const XcxNativeSessionTransport *);
uint64_t xcx_native_session_transport_remote_id(const XcxNativeSessionTransport *);

/* Nonblocking: sends at most one handshake/heartbeat and reads at most8 UDP
   datagrams into a bounded copied queue. Returns1 while alive (including
   handshake),0 after terminal failure. First contact is allowed90s; after
   establishment a3s peer lease is required. A peer incarnation/session change,
   matching-run malformed packet, socket failure, rollback or queue overflow
   is terminal. No replacement peer, replay after reset or automatic restart.
   Caller must poll/drain at its serialized owner boundary. */
int xcx_native_session_transport_poll(XcxNativeSessionTransport *);
int xcx_native_session_transport_ready(const XcxNativeSessionTransport *);
/* One copied packet:1 returned,0 empty,-1 failed/wrong owner. The original
   QPC-origin source timestamp survives the queue and expires after250ms.
   Duplicate/reordered transport sequences are discarded, never restamped.
   Gaps are permitted UDP loss, not proof of reliable native delivery. Backend
   must apply exact native clock tickets/peer binding and payload guards before
   xcx_local_receive, then preserve its own dispatch-time ticket discipline. */
int xcx_native_session_transport_recv(XcxNativeSessionTransport *, XcxNativeSessionPacket *);
/* Original unmodified packet, fixed remote ID only,4..1400 bytes and matching
   native u16 event/u16 size prefix. Allows44c/44d,4b1..4b4 and structurally
   bounded515 reliable roster sections. The live caller must separately
   validate515 against the owned native manager before send and dispatch;
   type3 property sections require the explicit pre-initialize players option;
   type4 additionally requires enemies. Other property/object and unreliable
   sections remain held. Invalid or held local
   events return0 without closing; IO failure terminates. No send retries. */
int xcx_native_session_transport_send(XcxNativeSessionTransport *, uint64_t peer_id,
                                     const void *bytes, size_t size);
/* Same paired identity/sequence/freshness, separate service channel. Its body
   must pass the local GSM codec and ownership checks before native delivery. */
int xcx_native_session_transport_send_service(XcxNativeSessionTransport *,uint64_t peer_id,
                                             const void *bytes,size_t size);
/* World-reset generation (relaxed world follow). The host announces how many
   native world resets it has completed; poll repeats the latest value with
   every heartbeat on the control channel (loss tolerant, no retries), so the
   value is state, not an event. Host only; the value only increases.
   Returns 1 if accepted. */
int xcx_native_session_transport_set_world(XcxNativeSessionTransport *,uint32_t generation);
/* Guest: the highest host world generation received (0 before any). */
uint32_t xcx_native_session_transport_remote_world(const XcxNativeSessionTransport *);
/* V187 coordinated fast travel: the host's latest fast-travel destination
   (FLD_SkipTravel row) and a nonzero sequence counting its fast travels,
   repeated with the world generation as state. Host only. */
int xcx_native_session_transport_set_travel(XcxNativeSessionTransport *,uint16_t sequence,uint16_t id);
/* Guest: 1 and the latest (sequence, destination) once any was received. */
int xcx_native_session_transport_remote_travel(const XcxNativeSessionTransport *,uint16_t *sequence,uint16_t *id);
/* V261: whether this game's own player rides its Skell, repeated with every
   heartbeat as state (either role). The original tells the other game about
   riding only through the boarding and dismount action records; a world
   reset, which a mission does not have, changes it without one
   (coop_native_skell.c, riding_restore). */
int xcx_native_session_transport_set_riding(XcxNativeSessionTransport *,int riding);
unsigned xcx_native_session_transport_join_slot(XcxNativeSessionTransport *,unsigned slot);
/* V332: which of this game's party slots 1 to 3 hold a member who rides (bit n = slot n), in the same state byte. */
int xcx_native_session_transport_set_riding_slots(XcxNativeSessionTransport *,unsigned mask);
int xcx_native_session_transport_remote_riding_slots(const XcxNativeSessionTransport *,unsigned *mask);
/* 1 and the other game's latest value once any was received. */
int xcx_native_session_transport_remote_riding(const XcxNativeSessionTransport *,int *riding);
/* V262: the host's game clock (minute of the day, 0..1439) and current
   weather type, repeated with every heartbeat as state. Host only
   (coop_native_environment.h). */
int xcx_native_session_transport_set_environment(XcxNativeSessionTransport *,uint16_t minute,uint16_t weather);
/* Guest: 1 and the host's latest values once any were received. */
int xcx_native_session_transport_remote_environment(const XcxNativeSessionTransport *,uint16_t *minute,uint16_t *weather);
/* The map each game's player is on (the game state block's map name, "ma0201", 8 bytes with its zeros),
   repeated with every heartbeat as state by both roles; NULL stops sending it. The other game's latest, once any
   was received, through remote_area. Used by the map screen's marker of the other player (coop_map_markers.c). */
#define XCX_NATIVE_AREA_BYTES 8
int xcx_native_session_transport_set_area(XcxNativeSessionTransport *,const char *map);
int xcx_native_session_transport_remote_area(const XcxNativeSessionTransport *,char *map);
/* A party fast travel, asked and answered (coop_travel_request.c): each game's latest trip state, 40 bytes,
   repeated with every heartbeat by both roles; NULL stops sending it. The other game's latest, once any was
   received, through remote_trip. A build with another size ends the link on this message kind (13). */
#define XCX_NATIVE_TRIP_BYTES 40
int xcx_native_session_transport_set_trip(XcxNativeSessionTransport *,const unsigned char *bytes);
int xcx_native_session_transport_remote_trip(const XcxNativeSessionTransport *,unsigned char *bytes);
/* V274: the guest's latest boss placement request that its own game made and
   that had no host enemy to answer it (coop_native_quest_placement.h),
   repeated with every heartbeat as state: XCX_NATIVE_PLACEMENT_BYTES bytes
   (eight 20-byte records, an unused record all zero). Guest only. */
enum { XCX_NATIVE_PLACEMENT_BYTES=160 };
int xcx_native_session_transport_set_placement(XcxNativeSessionTransport *,const unsigned char *bytes);
/* Host: 1 and the guest's latest request once any was received. */
int xcx_native_session_transport_remote_placement(const XcxNativeSessionTransport *,unsigned char *bytes);
/* V465: lift requests of this game's own gimmick code (coop_native_field_gimmick.h), either role, repeated with
   every heartbeat as state: XCX_NATIVE_GIMMICK_BYTES bytes (four records of eight). */
enum { XCX_NATIVE_GIMMICK_BYTES=32 };
int xcx_native_session_transport_set_gimmick(XcxNativeSessionTransport *,const unsigned char *bytes);
int xcx_native_session_transport_remote_gimmick(const XcxNativeSessionTransport *,unsigned char *bytes);
const char *xcx_native_session_transport_last_failure(const XcxNativeSessionTransport *);
int xcx_native_session_transport_stats(const XcxNativeSessionTransport *, XcxNativeSessionTransportStats *);
#endif
