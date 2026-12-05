/* Online link for the native session transport (V434).

   The split-screen transport sends its paired envelopes between two fixed
   loopback ports of one computer. Between two computers the same envelopes
   travel inside this link, which adds what a real network needs and the
   loopback never did:

   - authentication and encryption. Both players hold a 32-byte key derived
     from the session password (by the launcher, PBKDF2-HMAC-SHA256). The key
     never travels. Each connection makes fresh keys from an ephemeral ECDH
     P-256 exchange that is bound to the password key; every datagram after
     that is AES-256-GCM. All primitives are Windows CNG (bcrypt.dll); none is
     implemented here.
   - an address that is learned, not configured: the peer is whoever proves
     the key, at whatever address its datagrams come from (a NAT, a VPN).
   - datagrams of at most XCX_NATIVE_NET_DATAGRAM bytes, so that none depends
     on IP fragmentation (a paired envelope is up to 1464 bytes).
   - retransmission of the local messaging service's datagrams, which have no
     retransmission of their own (coop_local_gsm.c is stop-and-wait and fails
     when one is lost). The original game's records are NOT retransmitted
     here: the original's own reliable layer does that.
   - a replay window, round-trip and loss figures.

   Nothing here reads a file, starts a process or interprets a datagram as
   anything but the fixed layouts below. Unauthenticated input can never end
   a session: it is counted and dropped. Windows only. */
#ifndef XCX_COOP_NATIVE_NET_H
#define XCX_COOP_NATIVE_NET_H
#include <stddef.h>
#include <stdint.h>

enum { XCX_NATIVE_NET_KEY_BYTES=32,
       /* Largest UDP payload sent: fits the IPv6 minimum MTU (1280) and the
          usual VPN interfaces (Tailscale 1280, ZeroTier, Radmin) with IPv4
          and UDP headers. */
       XCX_NATIVE_NET_DATAGRAM=1200,
       /* A paired envelope: the transport's 64-byte header and 1400 bytes. */
       XCX_NATIVE_NET_INNER=1464 };
enum { XCX_NATIVE_NET_IDLE=0,       /* no key or (guest) no host address yet */
       XCX_NATIVE_NET_LISTENING=1,  /* host: waiting for a guest */
       XCX_NATIVE_NET_CALLING=2,    /* guest: asking, no answer yet */
       XCX_NATIVE_NET_PROVING=3,    /* guest: host answered, proving the key */
       XCX_NATIVE_NET_ESTABLISHED=4,
       XCX_NATIVE_NET_REFUSED=5 };  /* guest: the host refused the key (wrong password) */
/* Which protocol carries the envelopes. Both ends must use the same one.
   CNG: the first link (V434 to V438), our own handshake over Windows CNG primitives.
   DTLS: DTLS 1.2 with the password-authenticated EC J-PAKE key exchange and AES-128-CCM, by Mbed TLS
   (deps/mbedtls); present only in a build with XCX_HAVE_MBEDTLS. */
enum { XCX_NATIVE_NET_LINK_CNG=0, XCX_NATIVE_NET_LINK_DTLS=1 };
typedef struct XcxNativeNet XcxNativeNet;
typedef struct XcxNativeNetStats {
    unsigned state,link;
    uint32_t peer_address; uint16_t peer_port; /* network byte order, 0 before any */
    uint32_t rtt_ms, jitter_ms;                /* smoothed; 0 before a measurement */
    uint64_t datagrams_sent, datagrams_received, messages_received;
    uint64_t missing;        /* counters never seen below the highest seen (loss, or still on the way) */
    uint64_t replayed;       /* authentic datagrams seen twice (duplication) */
    uint64_t unauthentic;    /* datagrams with our framing that did not verify */
    uint64_t foreign;        /* datagrams that are not ours at all */
    uint64_t incomplete;     /* large messages one half of which never came */
    uint64_t service_resent; /* messaging datagrams sent again */
    uint64_t refused_joins;  /* host: key proofs that did not verify */
    uint64_t answers;        /* guest: answers received from the host */
} XcxNativeNetStats;
/* 1 sent or harmlessly lost, 0 on a socket failure the caller must handle. */
typedef int (*XcxNativeNetSend)(void *context,const unsigned char *bytes,size_t size,
                                uint32_t address,uint16_t port);

/* role 1 host, 2 guest. key may be NULL (idle until configured). */
XcxNativeNet *xcx_native_net_create(unsigned role,const unsigned char *key,
                                    XcxNativeNetSend send,void *context);
XcxNativeNet *xcx_native_net_create_link(unsigned role,const unsigned char *key,
                                         XcxNativeNetSend send,void *context,unsigned link);
int xcx_native_net_link_available(unsigned link);
void xcx_native_net_destroy(XcxNativeNet *);
/* Before a connection is established: a new key and/or the other side's
   address (guest: the host; host: optional, where to send the datagrams that
   open its own NAT for the guest). Zero address leaves it unchanged. Ignored
   once established. Returns 1 if applied. */
int xcx_native_net_configure(XcxNativeNet *,const unsigned char *key,uint32_t address,uint16_t port);
/* Sends what is due: connection attempts, messaging retransmissions. */
int xcx_native_net_tick(XcxNativeNet *,uint64_t now_ms);
/* One received datagram. Returns 1 when it completes a paired envelope, which
   is then in out (at most XCX_NATIVE_NET_INNER bytes); *service_sequence is
   nonzero for a messaging datagram (delivered once each, in order). 0: nothing
   for the caller. Never fails the session. */
int xcx_native_net_receive(XcxNativeNet *,uint64_t now_ms,uint32_t address,uint16_t port,
                           const unsigned char *bytes,size_t size,
                           unsigned char *out,size_t *out_size,uint32_t *service_sequence);
/* One paired envelope. service: retransmitted until acknowledged. Returns 1
   sent (or dropped because nothing is established yet: the transport's own
   handshake repeats), 0 refused (messaging queue full, socket failure). */
int xcx_native_net_send(XcxNativeNet *,uint64_t now_ms,const unsigned char *inner,size_t size,int service);
int xcx_native_net_established(const XcxNativeNet *);
void xcx_native_net_stats(const XcxNativeNet *,XcxNativeNetStats *);
#endif
