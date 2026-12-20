#include "coop_native_session_transport.h"
#include "coop_native_session_packet.h"
#include "coop_native_player_packet.h"
#include "coop_native_joint_packet.h"
#include "coop_native_net.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Explicit framing options are sealed together before any socket is opened. */
enum { FRAME_PLAYERS=1u, FRAME_SEALED=2u, FRAME_ENEMIES=4u, FRAME_EVENTS=8u };
static atomic_uint framing_options;
static int framing_option(unsigned bit,int enabled) {
    unsigned old=atomic_load_explicit(&framing_options,memory_order_acquire);
    do {
        if(old&FRAME_SEALED)return 0;
    } while(!atomic_compare_exchange_weak_explicit(&framing_options,&old,
                enabled?old|bit:old&~bit,
                memory_order_acq_rel,memory_order_acquire));
    return 1;
}
int xcx_native_session_transport_players(int enabled) { return framing_option(FRAME_PLAYERS,enabled); }
int xcx_native_session_transport_enemies(int enabled) { return framing_option(FRAME_ENEMIES,enabled); }
int xcx_native_session_transport_events(int enabled) { return framing_option(FRAME_EVENTS,enabled); }
/* V434: the online link's settings, taken at initialize like the framing options. */
static XcxNativeSessionOnline online_settings;
int xcx_native_session_transport_online(const XcxNativeSessionOnline *settings) {
    if(atomic_load_explicit(&framing_options,memory_order_acquire)&FRAME_SEALED)return 0;
    if(settings)online_settings=*settings;else memset(&online_settings,0,sizeof online_settings);
    return 1;
}

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <wchar.h>

enum { HEADER=64, WIRE_CAPACITY=HEADER+XCX_NATIVE_SESSION_PACKET_CAPACITY,
       HELLO=1, ACK=2, HEARTBEAT=3, DATA=4, CLOSE=5, SERVICE=6, WORLD=7, WORLD_PAYLOAD=8,
       RIDING=8, RIDING_PAYLOAD=1, ENVIRONMENT=9, ENVIRONMENT_PAYLOAD=4,
       PLACEMENT=10, PLACEMENT_PAYLOAD=XCX_NATIVE_PLACEMENT_BYTES,
       GIMMICK=11, GIMMICK_PAYLOAD=XCX_NATIVE_GIMMICK_BYTES,     /* V465: coop_native_field_gimmick.h */
       AREA=12, AREA_PAYLOAD=XCX_NATIVE_AREA_BYTES,             /* the map each player is on (coop_map_markers.c) */
       TRIP=13, TRIP_PAYLOAD=XCX_NATIVE_TRIP_BYTES };           /* a party fast travel asked and answered (coop_travel_request.c) */
typedef struct SocketApi {
    HMODULE module;
    int (WSAAPI *startup)(WORD,LPWSADATA);
    int (WSAAPI *cleanup)(void);
    SOCKET (WSAAPI *socket_fn)(int,int,int);
    int (WSAAPI *close_fn)(SOCKET);
    int (WSAAPI *bind_fn)(SOCKET,const struct sockaddr *,int);
    int (WSAAPI *option_fn)(SOCKET,int,int,const char *,int);
    int (WSAAPI *ioctl_fn)(SOCKET,long,u_long *);
    int (WSAAPI *send_fn)(SOCKET,const char *,int,int,const struct sockaddr *,int);
    int (WSAAPI *recv_fn)(SOCKET,char *,int,int,struct sockaddr *,int *);
    int (WSAAPI *error_fn)(void);
} SocketApi;
struct XcxNativeSessionTransport {
    SocketApi api;
    SOCKET fd;
    XcxNativeNet *net; /* V434: non-NULL in online mode; NULL is the split-screen loopback pair, unchanged */
    int farewell;      /* V437, online: this game said goodbye; nothing more is sent */
    struct sockaddr_in peer;
    DWORD owner;
    uint32_t role;
    int started, bound;
    uint64_t token, frequency, opened_ms, last_ms, last_send_ms, peer_ms, handshake_ms;
    uint64_t control_tx, control_rx, control_source_ms, data_tx, data_rx, data_source_ms;
    XcxNativeSessionTransportStats stats;
    uint32_t world_tx, world_rx;
    uint16_t travel_tx_sequence, travel_tx_id, travel_rx_sequence, travel_rx_id; /* V187 coordinated fast travel */
    uint8_t riding_tx, riding_rx; /* V261: 0 unknown, 1 on foot, 2 riding */
    uint16_t minute_tx, weather_tx, minute_rx, weather_rx; uint8_t environment_tx, environment_rx; /* V262 */
    unsigned char placement_tx[XCX_NATIVE_PLACEMENT_BYTES], placement_rx[XCX_NATIVE_PLACEMENT_BYTES]; uint8_t placement_tx_set, placement_rx_set; /* V274 */
    unsigned char gimmick_tx[XCX_NATIVE_GIMMICK_BYTES], gimmick_rx[XCX_NATIVE_GIMMICK_BYTES]; uint8_t gimmick_tx_set, gimmick_rx_set; /* V465 */
    char area_tx[XCX_NATIVE_AREA_BYTES], area_rx[XCX_NATIVE_AREA_BYTES]; uint8_t area_tx_set, area_rx_set;
    unsigned char trip_tx[XCX_NATIVE_TRIP_BYTES], trip_rx[XCX_NATIVE_TRIP_BYTES]; uint8_t trip_tx_set, trip_rx_set;
    const char *failure;
    char failure_text[96];
    XcxNativeSessionPacket queue[XCX_NATIVE_SESSION_QUEUE_CAPACITY];
};
static void count(uint64_t *p) { if (*p!=UINT64_MAX) ++*p; }
static uint16_t u16(const unsigned char *p) { return (uint16_t)(p[0]|(uint16_t)p[1]<<8); }
static uint64_t u64(const unsigned char *p) {
    uint64_t v=0; for (unsigned i=0;i<8;++i) v|=(uint64_t)p[i]<<(8*i); return v;
}
static void put16(unsigned char *p,uint16_t v) { p[0]=(unsigned char)v;p[1]=(unsigned char)(v>>8); }
static void put64(unsigned char *p,uint64_t v) { for(unsigned i=0;i<8;++i)p[i]=(unsigned char)(v>>(8*i)); }
static uint16_t network16(uint16_t v) { return (uint16_t)((v<<8)|(v>>8)); }
static int owns(const XcxNativeSessionTransport *t) { return t && t->owner==GetCurrentThreadId(); }
static int fail(XcxNativeSessionTransport *t,const char *why) {
    if (!t->stats.failed) t->failure=why;
    t->stats.failed=1; t->stats.ready=0; t->stats.queued=0;
    return 0;
}
/* V182: a socket failure names its Winsock error (V181 manual: the guest
   closed with a bare 'UDP receive failed' while the host was still running). */
static int fail_socket(XcxNativeSessionTransport *t,const char *why,int error) {
    t->stats.socket_error=error;
    if (!t->stats.failed) {
        snprintf(t->failure_text,sizeof t->failure_text,"%s (Winsock error %d)",why,error);
        t->failure=t->failure_text;
    }
    return fail(t,t->failure_text);
}
/* V182: errors that only lose one datagram. UDP loss is the original
   reliable protocol's business (it retransmits); peer liveness is the lease.
   WSAEWOULDBLOCK on send: full send buffer during a long frame.
   WSAECONNRESET: an ICMP port-unreachable for an earlier datagram (Windows
   reports it on the next receive). WSAEMSGSIZE: a datagram larger than any
   our peer sends, dropped whole. */
static int datagram_lost(int error) {
    return error==WSAEWOULDBLOCK || error==WSAECONNRESET || error==WSAEMSGSIZE || error==WSAENETRESET;
}
static int now_ms(XcxNativeSessionTransport *t,uint64_t *out) {
    LARGE_INTEGER q;
    if (!QueryPerformanceCounter(&q) || q.QuadPart<0 || !t->frequency) return fail(t,"QPC unavailable");
    uint64_t value=(uint64_t)q.QuadPart;
    if (value/t->frequency>UINT64_MAX/1000) return fail(t,"QPC overflow");
    value=(value/t->frequency)*1000+((value%t->frequency)*1000)/t->frequency;
    if (value<t->last_ms) return fail(t,"QPC rollback");
    t->last_ms=value; *out=value; return 1;
}
static HMODULE system_library(const wchar_t *name) {
    wchar_t path[MAX_PATH]; UINT n=GetSystemDirectoryW(path,MAX_PATH); size_t tail=wcslen(name);
    if (!n || n>=MAX_PATH || tail>=MAX_PATH-n) return NULL;
    memcpy(path+n,name,(tail+1)*sizeof *path); return LoadLibraryW(path);
}
static int random_nonzero(uint64_t *out) {
    HMODULE dll=system_library(L"\\bcrypt.dll"); if(!dll)return 0;
    LONG (WINAPI *generate)(void *,unsigned char *,ULONG,ULONG)=NULL;
    FARPROC proc=GetProcAddress(dll,"BCryptGenRandom");
    _Static_assert(sizeof generate==sizeof proc,"function pointer width");
    if(proc)memcpy(&generate,&proc,sizeof proc);
    *out=0;
    if(generate)for(unsigned i=0;i<4 && !*out;++i)
        if(generate(NULL,(unsigned char *)out,sizeof *out,2)<0){*out=0;break;}
    FreeLibrary(dll);return *out!=0;
}
static int load_api(SocketApi *a) {
    a->module=system_library(L"\\ws2_32.dll"); if(!a->module)return 0;
#define LOAD(member,name) do { \
    FARPROC p=GetProcAddress(a->module,name);if(!p)return 0; \
    _Static_assert(sizeof a->member==sizeof p,"function pointer width");memcpy(&a->member,&p,sizeof p); \
} while(0)
    LOAD(startup,"WSAStartup");LOAD(cleanup,"WSACleanup");LOAD(socket_fn,"socket");
    LOAD(close_fn,"closesocket");LOAD(bind_fn,"bind");LOAD(option_fn,"setsockopt");
    LOAD(ioctl_fn,"ioctlsocket");LOAD(send_fn,"sendto");LOAD(recv_fn,"recvfrom");LOAD(error_fn,"WSAGetLastError");
#undef LOAD
    return 1;
}
/* V434: the online link's datagrams. A datagram the network did not take is
   lost like any other; the lease decides whether the peer is gone. */
static int net_out(void *context,const unsigned char *bytes,size_t size,uint32_t address,uint16_t port) {
    XcxNativeSessionTransport *t=context;
    struct sockaddr_in to={0};to.sin_family=AF_INET;to.sin_port=port;to.sin_addr.s_addr=address;
    int result=t->api.send_fn(t->fd,(const char *)bytes,(int)size,0,(const struct sockaddr *)&to,sizeof to);
    if(result==(int)size)return 1;
    int error=result==SOCKET_ERROR?t->api.error_fn():0;
    if(result==SOCKET_ERROR && (datagram_lost(error) || error==WSAEHOSTUNREACH || error==WSAENETUNREACH ||
       error==WSAENETDOWN || error==WSAEADDRNOTAVAIL)){t->stats.socket_error=error;count(&t->stats.dropped);return 1;}
    return fail_socket(t,"UDP send failed",error);
}
static int emit(XcxNativeSessionTransport *t,unsigned kind,const void *payload,size_t size,uint64_t stamp) {
    uint64_t *sequence=(kind==DATA || kind==SERVICE)?&t->data_tx:&t->control_tx;
    if(*sequence==UINT64_MAX)return fail(t,"transport sequence exhausted");
    unsigned char bytes[WIRE_CAPACITY]={0};
    memcpy(bytes,"XCNS",4);put16(bytes+4,1);bytes[6]=(unsigned char)kind;bytes[7]=(unsigned char)t->role;
    put64(bytes+8,t->token);put64(bytes+16,t->stats.session_nonce);
    put64(bytes+24,t->role==1?t->stats.local_incarnation:t->stats.remote_incarnation);
    put64(bytes+32,t->role==2?t->stats.local_incarnation:t->stats.remote_incarnation);
    put64(bytes+40,++*sequence);put64(bytes+48,stamp);put16(bytes+56,(uint16_t)size);
    if(size)memcpy(bytes+HEADER,payload,size);
    if(t->net && t->farewell && kind!=CLOSE)return 0;
    if(t->net){
        /* Online: the same envelope, inside the authenticated link. */
        if(!xcx_native_net_send(t->net,stamp,bytes,HEADER+size,kind==SERVICE))return 0;
        count(&t->stats.sent);return 1;
    }
    int result=t->api.send_fn(t->fd,(const char *)bytes,(int)(HEADER+size),0,
                              (const struct sockaddr *)&t->peer,sizeof t->peer);
    if(result==(int)(HEADER+size)){count(&t->stats.sent);return 1;}
    int error=result==SOCKET_ERROR?t->api.error_fn():0;
    if(result==SOCKET_ERROR && datagram_lost(error)){t->stats.socket_error=error;count(&t->stats.dropped);return 1;}
    return fail_socket(t,"UDP send failed",error);
}
/* 0 malformed,1 bounded event shape,2 held/unsupported event. Native manager
   lifetime, deque and callback admission remain the live caller's duty. */
static int native_shape(const unsigned char *p,size_t size) {
    if(!p || size<4 || size>XCX_NATIVE_SESSION_PACKET_CAPACITY || u16(p+2)!=size)return 0;
    unsigned event=u16(p);
    if(event==0x515) {
        XcxNativeSessionRosterPacket roster;
        if(xcx_native_session_roster_decode(p,size,&roster))return 1;
        unsigned options=atomic_load_explicit(&framing_options,memory_order_acquire);
        if(options&FRAME_PLAYERS) {
            XcxNativePlayerPacket player;
            if(xcx_native_player_packet_decode(p,size,&player))return 1;
            if((options&FRAME_ENEMIES) && xcx_native_joint_packet_framing(p,size))return 1;
        }
        /* V256: in passthrough (FRAME_EVENTS) a 0x515 carrier with an exact
           length prefix is carried like every other original event, whether
           or not our decoders read its sections (see coop_native_player_flow.c
           packet()). It used to be blocked here. */
        return (options&FRAME_EVENTS)?3:2;
    }
    if(event==0x44c || event==0x44d || (event>=0x4b1 && event<=0x4b4))return 1;
    /* V183 passthrough: any other original event with an exact length prefix
       is the native multiplayer's own traffic; carry it (V182 manual: 269
       outbound events were blocked here, purpose unknown). */
    return (atomic_load_explicit(&framing_options,memory_order_acquire)&FRAME_EVENTS)?3:2;
}
/* Distinct event IDs carried by the passthrough rule, per direction. */
static void note_event(XcxNativeSessionTransport *t,const unsigned char *p,int outbound) {
    uint16_t event=u16(p);unsigned *n=outbound?&t->stats.event_ids_sent:&t->stats.event_ids_received;
    uint16_t *ids=outbound?t->stats.events_sent:t->stats.events_received;
    for(unsigned i=0;i<*n;i++)if(ids[i]==event)return;
    if(*n<XCX_NATIVE_SESSION_EVENT_IDS)ids[(*n)++]=event;
}
static int consume_envelope(XcxNativeSessionTransport *t,const unsigned char *b,size_t size,uint64_t now,uint32_t ordered) {
    if(size<HEADER || memcmp(b,"XCNS",4) || u64(b+8)!=t->token){count(&t->stats.rejected);return 1;}
    unsigned kind=b[6],role=b[7];size_t payload=u16(b+56);
    if(u16(b+4)!=1 || role!=3-t->role || kind<HELLO || kind>TRIP || u16(b+58) ||
       b[60] || b[61] || b[62] || b[63] || payload>XCX_NATIVE_SESSION_PACKET_CAPACITY ||
       size!=HEADER+payload || ((kind==DATA || kind==SERVICE) ? payload<4 : kind==WORLD ? payload!=WORLD_PAYLOAD :
        kind==RIDING ? payload!=RIDING_PAYLOAD || !(b[HEADER]&3) || (b[HEADER]&3)>2 :
        kind==ENVIRONMENT ? payload!=ENVIRONMENT_PAYLOAD || role!=1 || u16(b+HEADER)>=1440 :
        kind==PLACEMENT ? payload!=PLACEMENT_PAYLOAD || role!=2 :
        kind==GIMMICK ? payload!=GIMMICK_PAYLOAD : kind==AREA ? payload!=AREA_PAYLOAD :
        kind==TRIP ? payload!=TRIP_PAYLOAD : payload!=0) ||
       /* V187: WORLD bytes 4-5 carry the host's latest fast-travel destination
          and 6-7 its sequence; a destination without a sequence is malformed. */
       (kind==WORLD && (role!=1 || ((b[HEADER+4] || b[HEADER+5]) && !b[HEADER+6] && !b[HEADER+7]))))return fail(t,"malformed paired envelope");
    uint64_t session=u64(b+16),host=u64(b+24),guest=u64(b+32),sequence=u64(b+40),stamp=u64(b+48);
    if(!sequence || !stamp)return fail(t,"zero paired sequence/time");
    if(t->net){
        /* V434: the other computer's clock has another origin, so its stamp
           says nothing here; the envelope's time is its arrival. A messaging
           envelope comes from the link once and in order under the link's own
           sequence (it may be a retransmission, with an old envelope sequence). */
        stamp=now;
        if((kind==SERVICE)!=(ordered!=0)){count(&t->stats.rejected);return 1;}
        if(ordered)sequence=ordered;
    }
    if(stamp>now)return fail(t,"future paired timestamp");
    if(now-stamp>XCX_NATIVE_SESSION_MAX_AGE_MS){count(&t->stats.rejected);return 1;}
    uint64_t remote=t->role==1?guest:host;
    if((role==1 && (!host || !session)) || (role==2 && (!guest || (!!host!=!!session))) ||
       (kind!=HELLO && (!host || !guest || !session)))return fail(t,"incomplete paired identity");
    if((t->role==1 && host && (host!=t->stats.local_incarnation || session!=t->stats.session_nonce)) ||
       (t->role==2 && guest && guest!=t->stats.local_incarnation))return fail(t,"wrong addressed incarnation");
    if(t->bound && (remote!=t->stats.remote_incarnation ||
       (session && session!=t->stats.session_nonce)))return fail(t,"paired process/session replaced");
    if(!t->bound){
        if(kind!=HELLO && kind!=ACK){count(&t->stats.rejected);return 1;}
        t->stats.remote_incarnation=remote;
        if(t->role==2)t->stats.session_nonce=session;
        t->bound=1;
    }
    uint64_t *last=(kind==DATA || kind==SERVICE)?&t->data_rx:&t->control_rx;
    uint64_t *last_stamp=(kind==DATA || kind==SERVICE)?&t->data_source_ms:&t->control_source_ms;
    if(!ordered){
        if(sequence<=*last){count(&t->stats.replayed);return 1;}
        if(stamp<*last_stamp)return fail(t,"paired source clock rollback");
        *last=sequence;*last_stamp=stamp;
    }
    t->peer_ms=now; /* receipt time renews the lease */
    /* A full echoed identity proves that the peer saw this process incarnation.
       ACK, heartbeat or data all carry that same proof; data is still guarded
       and queued before any backend/native consumer can see it. */
    if(kind!=HELLO)t->stats.ready=1;
    if(kind==CLOSE)return fail(t,"peer closed");
    if(kind==WORLD){
        uint32_t generation=(uint32_t)b[HEADER]|(uint32_t)b[HEADER+1]<<8|(uint32_t)b[HEADER+2]<<16|(uint32_t)b[HEADER+3]<<24;
        if(generation>t->world_rx)t->world_rx=generation; /* repeated state; never lowers */
        uint16_t travel=u16(b+HEADER+6);
        if(travel){t->travel_rx_sequence=travel;t->travel_rx_id=u16(b+HEADER+4);} /* latest state */
        return 1;
    }
    if(kind==ENVIRONMENT){t->minute_rx=u16(b+HEADER);t->weather_rx=u16(b+HEADER+2);t->environment_rx=1;return 1;} /* repeated state */
    if(kind==PLACEMENT){memcpy(t->placement_rx,b+HEADER,PLACEMENT_PAYLOAD);t->placement_rx_set=1;return 1;} /* repeated state */
    if(kind==GIMMICK){memcpy(t->gimmick_rx,b+HEADER,GIMMICK_PAYLOAD);t->gimmick_rx_set=1;return 1;} /* repeated state, both roles */
    if(kind==AREA){memcpy(t->area_rx,b+HEADER,AREA_PAYLOAD);t->area_rx_set=1;return 1;} /* repeated state, both roles */
    if(kind==TRIP){memcpy(t->trip_rx,b+HEADER,TRIP_PAYLOAD);t->trip_rx_set=1;return 1;} /* repeated state, both roles */
    if(kind==RIDING){t->riding_rx=b[HEADER];return 1;} /* repeated state: 1 on foot, 2 riding */
    if(kind!=DATA && kind!=SERVICE)return 1;
    int shape=kind==SERVICE?1:native_shape(b+HEADER,payload);
    if(!shape)return fail(t,"malformed native event prefix");
    if(shape==2){count(&t->stats.blocked_events);return 1;}
    if(shape==3)note_event(t,b+HEADER,0);
    if(t->stats.queued==XCX_NATIVE_SESSION_QUEUE_CAPACITY)return fail(t,"receive queue overflow");
    XcxNativeSessionPacket *p=&t->queue[t->stats.queued++];
    p->peer_id=3-t->role;p->sequence=sequence;p->source_ms=stamp;p->size=payload;
    p->service=kind==SERVICE;
    memcpy(p->bytes,b+HEADER,payload);count(&t->stats.received);return 1;
}
/* The split-screen pair: an envelope straight from the socket. */
static int consume(XcxNativeSessionTransport *t,const unsigned char *b,size_t size,uint64_t now) {
    return consume_envelope(t,b,size,now,0);
}
XcxNativeSessionTransport *xcx_native_session_transport_initialize(uint32_t role,uint64_t token) {
    if((role!=1 && role!=2) || !token)return NULL;
    atomic_fetch_or_explicit(&framing_options,FRAME_SEALED,memory_order_acq_rel);
    XcxNativeSessionTransport *t=calloc(1,sizeof *t);if(!t)return NULL;
    t->owner=GetCurrentThreadId();t->role=role;t->token=token;t->fd=INVALID_SOCKET;
    LARGE_INTEGER frequency;
    if(!QueryPerformanceFrequency(&frequency) || frequency.QuadPart<=0 ||
       (uint64_t)frequency.QuadPart>UINT64_MAX/1000)goto bad;
    t->frequency=(uint64_t)frequency.QuadPart;
    if(!now_ms(t,&t->opened_ms) || !random_nonzero(&t->stats.local_incarnation) ||
       (role==1 && !random_nonzero(&t->stats.session_nonce)) || !load_api(&t->api))goto bad;
    WSADATA data;
    if(t->api.startup(MAKEWORD(2,2),&data))goto bad;
    t->started=1;if(data.wVersion!=MAKEWORD(2,2))goto bad;
    t->fd=t->api.socket_fn(AF_INET,SOCK_DGRAM,IPPROTO_UDP);if(t->fd==INVALID_SOCKET)goto bad;
    BOOL exclusive=TRUE;u_long nonblocking=1;
    if(t->api.option_fn(t->fd,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,(const char *)&exclusive,sizeof exclusive) ||
       t->api.ioctl_fn(t->fd,FIONBIO,&nonblocking))goto bad;
    /* V182: 4 MiB socket buffers carry a long frame's traffic (best effort). */
    int buffer=4<<20;
    (void)t->api.option_fn(t->fd,SOL_SOCKET,SO_RCVBUF,(const char *)&buffer,sizeof buffer);
    (void)t->api.option_fn(t->fd,SOL_SOCKET,SO_SNDBUF,(const char *)&buffer,sizeof buffer);
    struct sockaddr_in local={0};local.sin_family=AF_INET;
    if(online_settings.enabled){
        /* V434 online: the host listens on its configured port, the guest on
           any port; the peer is whoever proves the session key
           (coop_native_net.h). No fixed peer address, no loopback. */
        local.sin_addr.s_addr=online_settings.bind_address;
        local.sin_port=online_settings.bind_port?online_settings.bind_port:role==1?network16(XCX_NATIVE_SESSION_HOST_PORT):0;
        if(t->api.bind_fn(t->fd,(const struct sockaddr *)&local,sizeof local))goto bad;
        t->net=xcx_native_net_create_link(role,online_settings.have_key?online_settings.key:NULL,net_out,t,online_settings.link);
        if(!t->net)goto bad;
        (void)xcx_native_net_configure(t->net,NULL,online_settings.peer_address,online_settings.peer_port);
        return t;
    }
    local.sin_port=network16(role==1?XCX_NATIVE_SESSION_HOST_PORT:XCX_NATIVE_SESSION_GUEST_PORT);
    const unsigned char address[4]={127,0,0,1};memcpy(&local.sin_addr.s_addr,address,sizeof address);
    if(t->api.bind_fn(t->fd,(const struct sockaddr *)&local,sizeof local))goto bad;
    t->peer=local;t->peer.sin_port=network16(role==1?XCX_NATIVE_SESSION_GUEST_PORT:XCX_NATIVE_SESSION_HOST_PORT);
    return t;
bad:
    xcx_native_session_transport_close(t);return NULL;
}
void xcx_native_session_transport_close(XcxNativeSessionTransport *t) {
    if(!owns(t))return;
    if(t->fd!=INVALID_SOCKET && t->bound && t->stats.session_nonce && !t->farewell){
        uint64_t now;if(now_ms(t,&now))emit(t,CLOSE,NULL,0,now);
    }
    xcx_native_net_destroy(t->net);t->net=NULL;
    if(t->fd!=INVALID_SOCKET && t->api.close_fn)t->api.close_fn(t->fd);
    if(t->started)t->api.cleanup();
    if(t->api.module)FreeLibrary(t->api.module);
    free(t);
}
uint64_t xcx_native_session_transport_local_id(const XcxNativeSessionTransport *t){return owns(t)?t->role:0;}
uint64_t xcx_native_session_transport_remote_id(const XcxNativeSessionTransport *t){return owns(t)?3-t->role:0;}
int xcx_native_session_transport_ready(const XcxNativeSessionTransport *t){return owns(t) && t->stats.ready && !t->stats.failed;}
int xcx_native_session_transport_poll(XcxNativeSessionTransport *t) {
    if(!owns(t) || t->stats.failed)return 0;
    uint64_t now;if(!now_ms(t,&now))return 0;
    if(!t->last_send_ms || now-t->last_send_ms>=100){
        if(!emit(t,t->stats.ready?HEARTBEAT:t->bound?ACK:HELLO,NULL,0,now))return 0;
        if(t->role==1 && t->stats.ready && (t->world_tx || t->travel_tx_sequence)) {
            unsigned char world[WORLD_PAYLOAD]={(unsigned char)t->world_tx,(unsigned char)(t->world_tx>>8),
                (unsigned char)(t->world_tx>>16),(unsigned char)(t->world_tx>>24),
                (unsigned char)t->travel_tx_id,(unsigned char)(t->travel_tx_id>>8),
                (unsigned char)t->travel_tx_sequence,(unsigned char)(t->travel_tx_sequence>>8)};
            if(!emit(t,WORLD,world,sizeof world,now))return 0;
        }
        if(t->stats.ready && (t->riding_tx&3) && !emit(t,RIDING,&t->riding_tx,RIDING_PAYLOAD,now))return 0;
        if(t->role==1 && t->stats.ready && t->environment_tx) {
            unsigned char e[ENVIRONMENT_PAYLOAD]={(unsigned char)t->minute_tx,(unsigned char)(t->minute_tx>>8),
                (unsigned char)t->weather_tx,(unsigned char)(t->weather_tx>>8)};
            if(!emit(t,ENVIRONMENT,e,sizeof e,now))return 0;
        }
        if(t->role==2 && t->stats.ready && t->placement_tx_set && !emit(t,PLACEMENT,t->placement_tx,PLACEMENT_PAYLOAD,now))return 0;
        if(t->stats.ready && t->gimmick_tx_set && !emit(t,GIMMICK,t->gimmick_tx,GIMMICK_PAYLOAD,now))return 0;
        if(t->stats.ready && t->area_tx_set && !emit(t,AREA,t->area_tx,AREA_PAYLOAD,now))return 0;
        if(t->stats.ready && t->trip_tx_set && !emit(t,TRIP,t->trip_tx,TRIP_PAYLOAD,now))return 0;
        t->last_send_ms=now;
    }
    if(t->net && !xcx_native_net_tick(t->net,now))return t->stats.failed?0:fail(t,"online link send failed");
    /* Online, a large envelope is two datagrams and connection datagrams carry none. */
    for(unsigned i=0;i<(t->net?3u*XCX_NATIVE_SESSION_POLL_LIMIT:(unsigned)XCX_NATIVE_SESSION_POLL_LIMIT);++i){
        /* A full queue leaves datagrams in the socket until the session pump
           drains it (backpressure, not a failure). */
        if(t->stats.queued==XCX_NATIVE_SESSION_QUEUE_CAPACITY)break;
        unsigned char bytes[WIRE_CAPACITY+1];struct sockaddr_in from={0};int n=sizeof from;
        int size=t->api.recv_fn(t->fd,(char *)bytes,sizeof bytes,0,(struct sockaddr *)&from,&n);
        if(size==SOCKET_ERROR){
            int error=t->api.error_fn();
            if(error==WSAEWOULDBLOCK)break;
            /* An initial datagram may reach a not-yet-open peer port. ICMP port
               unreachable is not evidence of a paired process before READY. */
            if(error==WSAECONNRESET && !t->stats.ready){count(&t->stats.rejected);continue;}
            if(datagram_lost(error)){t->stats.socket_error=error;count(&t->stats.dropped);continue;}
            return fail_socket(t,"UDP receive failed",error);
        }
        if(t->net){
            unsigned char inner[XCX_NATIVE_NET_INNER];size_t inner_size=0;uint32_t ordered=0;
            if(n!=sizeof from || from.sin_family!=AF_INET || size>XCX_NATIVE_NET_DATAGRAM){count(&t->stats.rejected);continue;}
            if(!now_ms(t,&now))return 0;
            if(xcx_native_net_receive(t->net,now,from.sin_addr.s_addr,from.sin_port,bytes,(size_t)size,inner,&inner_size,&ordered)==1 &&
               !consume_envelope(t,inner,inner_size,now,ordered))return 0;
            continue;
        }
        if(n!=sizeof from || from.sin_family!=AF_INET || from.sin_port!=t->peer.sin_port ||
           from.sin_addr.s_addr!=t->peer.sin_addr.s_addr){count(&t->stats.rejected);continue;}
        if(!now_ms(t,&now))return 0;
        if(size>WIRE_CAPACITY)return fail(t,"oversized paired datagram");
        if(!consume(t,bytes,(size_t)size,now))return 0;
    }
    if(!now_ms(t,&now))return 0;
    /* V434 online: before a connection there is nothing to give up; the game
       stays single-player and keeps listening or calling, and a wrong
       password or address can be corrected (online_update) without a restart. */
    if(t->net && !t->stats.ready)return 1;
    if(t->stats.ready ? now-t->peer_ms>(t->net && online_settings.silence_ms?online_settings.silence_ms:(uint64_t)XCX_NATIVE_SESSION_LEASE_MS) : now-t->opened_ms>(t->handshake_ms?t->handshake_ms:90000))
        return fail(t,t->stats.ready?"paired peer lease expired":"startup handshake timed out");
    return 1;
}
int xcx_native_session_transport_recv(XcxNativeSessionTransport *t,XcxNativeSessionPacket *out) {
    if(out)memset(out,0,sizeof *out);
    if(!owns(t) || !out || t->stats.failed)return -1;
    if(!t->stats.queued)return 0;
    uint64_t now;if(!now_ms(t,&now))return -1;
    /* V180: a packet that waited through a long local frame is delivered; the
       original reliable layer decides what is current. Only one older than
       the lease is dropped (counted as rejected), never a session failure. */
    while(t->stats.queued){
        if(now<t->queue[0].source_ms){fail(t,"queued native packet from the future");return -1;}
        int stale=now-t->queue[0].source_ms>XCX_NATIVE_SESSION_MAX_AGE_MS;
        if(!stale)*out=t->queue[0];
        --t->stats.queued;memmove(t->queue,t->queue+1,t->stats.queued*sizeof *t->queue);
        if(!stale)return 1;
        count(&t->stats.rejected);
    }
    return 0;
}
int xcx_native_session_transport_send(XcxNativeSessionTransport *t,uint64_t peer,const void *bytes,size_t size) {
    if(!owns(t) || t->stats.failed || !t->stats.ready)return 0;
    int shape=native_shape(bytes,size);
    if(peer!=3-t->role || (shape!=1 && shape!=3)){
        if(shape==2){
            count(&t->stats.blocked_events);
            /* V184: the last blocked packet's head, for the session log. */
            t->stats.blocked_size=size;
            memcpy(t->stats.blocked_head,bytes,size<sizeof t->stats.blocked_head?size:sizeof t->stats.blocked_head);
        } else count(&t->stats.rejected);
        return 0;
    }
    if(shape==3)note_event(t,bytes,1);
    uint64_t now;if(!now_ms(t,&now))return 0;
    return emit(t,DATA,bytes,size,now);
}
const char *xcx_native_session_transport_last_failure(const XcxNativeSessionTransport *t) {
    return !t?"transport unavailable":!owns(t)?"wrong transport owner":t->failure?t->failure:"";
}
int xcx_native_session_transport_send_service(XcxNativeSessionTransport *t,uint64_t peer,const void *bytes,size_t size) {
    if(!owns(t) || t->stats.failed || !t->stats.ready || peer!=3-t->role ||
       !bytes || size<4 || size>XCX_NATIVE_SESSION_PACKET_CAPACITY)return 0;
    uint64_t now;if(!now_ms(t,&now))return 0;
    return emit(t,SERVICE,bytes,size,now);
}
int xcx_native_session_transport_stats(const XcxNativeSessionTransport *t,XcxNativeSessionTransportStats *out) {
    if(out)memset(out,0,sizeof *out);
    if(!owns(t) || !out)return 0;
    *out=t->stats;return 1;
}
int xcx_native_session_transport_set_world(XcxNativeSessionTransport *t,uint32_t generation) {
    if(!owns(t) || t->role!=1 || generation<t->world_tx)return 0;
    t->world_tx=generation;return 1;
}
uint32_t xcx_native_session_transport_remote_world(const XcxNativeSessionTransport *t) {
    return owns(t) && t->role==2?t->world_rx:0;
}
int xcx_native_session_transport_set_travel(XcxNativeSessionTransport *t,uint16_t sequence,uint16_t id) {
    if(!owns(t) || t->role!=1 || !sequence)return 0;
    t->travel_tx_sequence=sequence;t->travel_tx_id=id;return 1;
}
int xcx_native_session_transport_remote_travel(const XcxNativeSessionTransport *t,uint16_t *sequence,uint16_t *id) {
    if(sequence)*sequence=0;
    if(id)*id=0;
    if(!owns(t) || t->role!=2 || !t->travel_rx_sequence)return 0;
    if(sequence)*sequence=t->travel_rx_sequence;
    if(id)*id=t->travel_rx_id;
    return 1;
}
int xcx_native_session_transport_set_environment(XcxNativeSessionTransport *t,uint16_t minute,uint16_t weather) {
    if(!owns(t) || t->role!=1 || minute>=1440)return 0;
    t->minute_tx=minute;t->weather_tx=weather;t->environment_tx=1;return 1;
}
int xcx_native_session_transport_remote_environment(const XcxNativeSessionTransport *t,uint16_t *minute,uint16_t *weather) {
    if(!owns(t) || t->role!=2 || !t->environment_rx)return 0;
    if(minute)*minute=t->minute_rx;
    if(weather)*weather=t->weather_rx;
    return 1;
}
int xcx_native_session_transport_set_area(XcxNativeSessionTransport *t,const char *map) {
    if(!owns(t))return 0;
    if(!map){t->area_tx_set=0;return 1;}
    memcpy(t->area_tx,map,XCX_NATIVE_AREA_BYTES);t->area_tx_set=1;return 1;
}
int xcx_native_session_transport_remote_area(const XcxNativeSessionTransport *t,char *map) {
    if(!owns(t) || !t->area_rx_set)return 0;
    if(map)memcpy(map,t->area_rx,XCX_NATIVE_AREA_BYTES);
    return 1;
}
int xcx_native_session_transport_set_trip(XcxNativeSessionTransport *t,const unsigned char *bytes) {
    if(!owns(t))return 0;
    if(!bytes){t->trip_tx_set=0;return 1;}
    memcpy(t->trip_tx,bytes,TRIP_PAYLOAD);t->trip_tx_set=1;return 1;
}
int xcx_native_session_transport_remote_trip(const XcxNativeSessionTransport *t,unsigned char *bytes) {
    if(!owns(t) || !t->trip_rx_set)return 0;
    if(bytes)memcpy(bytes,t->trip_rx,TRIP_PAYLOAD);
    return 1;
}
int xcx_native_session_transport_set_placement(XcxNativeSessionTransport *t,const unsigned char *bytes) {
    if(!owns(t) || t->role!=2 || !bytes)return 0;
    memcpy(t->placement_tx,bytes,PLACEMENT_PAYLOAD);t->placement_tx_set=1;return 1;
}
int xcx_native_session_transport_set_gimmick(XcxNativeSessionTransport *t,const unsigned char *bytes) {
    if(!owns(t) || !bytes)return 0;
    memcpy(t->gimmick_tx,bytes,GIMMICK_PAYLOAD);t->gimmick_tx_set=1;return 1;
}
int xcx_native_session_transport_remote_gimmick(const XcxNativeSessionTransport *t,unsigned char *bytes) {
    if(!owns(t) || !t->gimmick_rx_set || !bytes)return 0;
    memcpy(bytes,t->gimmick_rx,GIMMICK_PAYLOAD);return 1;
}
int xcx_native_session_transport_remote_placement(const XcxNativeSessionTransport *t,unsigned char *bytes) {
    if(!owns(t) || t->role!=1 || !t->placement_rx_set || !bytes)return 0;
    memcpy(bytes,t->placement_rx,PLACEMENT_PAYLOAD);return 1;
}
/* Bits 2 and 3 of the existing party heartbeat name the host's reserved
   human slot. Zero means the host has yet to reserve it. */
unsigned xcx_native_session_transport_join_slot(XcxNativeSessionTransport *t,unsigned slot) {
    if (!owns(t)) return 0;
    if (t->role == 1) t->riding_tx = (uint8_t)((t->riding_tx & ~12u) | ((slot & 3u) << 2));
    return (t->riding_rx >> 2) & 3u;
}
int xcx_native_session_transport_set_riding(XcxNativeSessionTransport *t,int riding) {
    if(!owns(t))return 0;
    t->riding_tx=(uint8_t)((t->riding_tx&0xfcu)|(riding?2:1));return 1;
}
/* V332: the same state byte also carries, in bits 4 to 6, whether the members
   in this game's party slots 1 to 3 ride, and bit 7 says those bits are set. */
int xcx_native_session_transport_set_riding_slots(XcxNativeSessionTransport *t,unsigned mask) {
    if(!owns(t))return 0;
    t->riding_tx=(uint8_t)((t->riding_tx&15u)|0x80u|((mask&0xeu)<<3));return 1;
}
int xcx_native_session_transport_remote_riding_slots(const XcxNativeSessionTransport *t,unsigned *mask) {
    if(mask)*mask=0;
    if(!owns(t) || !(t->riding_rx&0x80u))return 0;
    if(mask)*mask=(t->riding_rx>>3)&0xeu;
    return 1;
}
int xcx_native_session_transport_remote_riding(const XcxNativeSessionTransport *t,int *riding) {
    if(riding)*riding=0;
    if(!owns(t) || !(t->riding_rx&3))return 0;
    if(riding)*riding=(t->riding_rx&3)==2;
    return 1;
}
void xcx_native_session_transport_set_handshake_ms(XcxNativeSessionTransport *t,uint64_t ms) {
    if(owns(t) && !t->stats.ready && ms>=90000 && ms<=UINT64_C(3600000))t->handshake_ms=ms;
}
int xcx_native_session_transport_online_update(XcxNativeSessionTransport *t,const unsigned char *key,uint32_t address,uint16_t port) {
    return owns(t) && t->net && !t->stats.failed && xcx_native_net_configure(t->net,key,address,port);
}
uint64_t xcx_native_session_transport_silent_ms(XcxNativeSessionTransport *t) {
    uint64_t now;
    if(!owns(t) || !t->stats.ready || t->stats.failed || !now_ms(t,&now))return 0;
    return now-t->peer_ms;
}
int xcx_native_session_transport_farewell(XcxNativeSessionTransport *t) {
    if(!owns(t) || !t->net || t->farewell || !t->bound || !t->stats.session_nonce)return 0;
    uint64_t now;if(!now_ms(t,&now))return 0;
    t->farewell=1;
    int sent=0;
    for(unsigned i=0;i<3;i++)sent|=emit(t,CLOSE,NULL,0,now);
    return sent;
}
int xcx_native_session_transport_net_stats(const XcxNativeSessionTransport *t,XcxNativeNetStats *out) {
    if(out)memset(out,0,sizeof *out);
    if(!owns(t) || !t->net || !out)return 0;
    xcx_native_net_stats(t->net,out);return 1;
}
#else
int xcx_native_session_transport_online(const XcxNativeSessionOnline *s){(void)s;return 0;}
int xcx_native_session_transport_farewell(XcxNativeSessionTransport *t){(void)t;return 0;}
uint64_t xcx_native_session_transport_silent_ms(XcxNativeSessionTransport *t){(void)t;return 0;}
int xcx_native_session_transport_online_update(XcxNativeSessionTransport *t,const unsigned char *k,uint32_t a,uint16_t p){(void)t;(void)k;(void)a;(void)p;return 0;}
int xcx_native_session_transport_net_stats(const XcxNativeSessionTransport *t,XcxNativeNetStats *s){(void)t;if(s)memset(s,0,sizeof *s);return 0;}
void xcx_native_session_transport_set_handshake_ms(XcxNativeSessionTransport *t,uint64_t ms){(void)t;(void)ms;}
struct XcxNativeSessionTransport { int unavailable; };
XcxNativeSessionTransport *xcx_native_session_transport_initialize(uint32_t r,uint64_t t){(void)r;(void)t;return NULL;}
void xcx_native_session_transport_close(XcxNativeSessionTransport *t){(void)t;}
uint64_t xcx_native_session_transport_local_id(const XcxNativeSessionTransport *t){(void)t;return 0;}
uint64_t xcx_native_session_transport_remote_id(const XcxNativeSessionTransport *t){(void)t;return 0;}
int xcx_native_session_transport_poll(XcxNativeSessionTransport *t){(void)t;return 0;}
int xcx_native_session_transport_ready(const XcxNativeSessionTransport *t){(void)t;return 0;}
int xcx_native_session_transport_recv(XcxNativeSessionTransport *t,XcxNativeSessionPacket *p){(void)t;if(p)memset(p,0,sizeof *p);return -1;}
int xcx_native_session_transport_send(XcxNativeSessionTransport *t,uint64_t p,const void *b,size_t s){(void)t;(void)p;(void)b;(void)s;return 0;}
int xcx_native_session_transport_send_service(XcxNativeSessionTransport *t,uint64_t p,const void *b,size_t s){(void)t;(void)p;(void)b;(void)s;return 0;}
const char *xcx_native_session_transport_last_failure(const XcxNativeSessionTransport *t){(void)t;return "Windows transport unavailable";}
int xcx_native_session_transport_stats(const XcxNativeSessionTransport *t,XcxNativeSessionTransportStats *s){(void)t;if(s)memset(s,0,sizeof *s);return 0;}
int xcx_native_session_transport_set_world(XcxNativeSessionTransport *t,uint32_t g){(void)t;(void)g;return 0;}
uint32_t xcx_native_session_transport_remote_world(const XcxNativeSessionTransport *t){(void)t;return 0;}
int xcx_native_session_transport_set_travel(XcxNativeSessionTransport *t,uint16_t s,uint16_t i){(void)t;(void)s;(void)i;return 0;}
int xcx_native_session_transport_remote_travel(const XcxNativeSessionTransport *t,uint16_t *s,uint16_t *i){(void)t;if(s)*s=0;if(i)*i=0;return 0;}
unsigned xcx_native_session_transport_join_slot(XcxNativeSessionTransport *t,unsigned slot){(void)t;(void)slot;return 0;}
int xcx_native_session_transport_set_riding(XcxNativeSessionTransport *t,int r){(void)t;(void)r;return 0;}
int xcx_native_session_transport_set_riding_slots(XcxNativeSessionTransport *t,unsigned m){(void)t;(void)m;return 0;}
int xcx_native_session_transport_remote_riding_slots(const XcxNativeSessionTransport *t,unsigned *m){(void)t;if(m)*m=0;return 0;}
int xcx_native_session_transport_set_environment(XcxNativeSessionTransport *t,uint16_t m,uint16_t w){(void)t;(void)m;(void)w;return 0;}
int xcx_native_session_transport_remote_environment(const XcxNativeSessionTransport *t,uint16_t *m,uint16_t *w){(void)t;(void)m;(void)w;return 0;}
int xcx_native_session_transport_set_area(XcxNativeSessionTransport *t,const char *m){(void)t;(void)m;return 0;}
int xcx_native_session_transport_remote_area(const XcxNativeSessionTransport *t,char *m){(void)t;(void)m;return 0;}
int xcx_native_session_transport_set_trip(XcxNativeSessionTransport *t,const unsigned char *b){(void)t;(void)b;return 0;}
int xcx_native_session_transport_remote_trip(const XcxNativeSessionTransport *t,unsigned char *b){(void)t;(void)b;return 0;}
int xcx_native_session_transport_set_placement(XcxNativeSessionTransport *t,const unsigned char *b){(void)t;(void)b;return 0;}
int xcx_native_session_transport_remote_placement(const XcxNativeSessionTransport *t,unsigned char *b){(void)t;(void)b;return 0;}
int xcx_native_session_transport_set_gimmick(XcxNativeSessionTransport *t,const unsigned char *b){(void)t;(void)b;return 0;}
int xcx_native_session_transport_remote_gimmick(const XcxNativeSessionTransport *t,unsigned char *b){(void)t;(void)b;return 0;}
int xcx_native_session_transport_remote_riding(const XcxNativeSessionTransport *t,int *r){(void)t;if(r)*r=0;return 0;}
#endif
