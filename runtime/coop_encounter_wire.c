#include "coop_encounter_wire.h"
#include "coop_combat_wire.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

static uint16_t get16(const unsigned char *p) { return (uint16_t)(p[0] | (uint16_t)p[1]<<8); }
static uint32_t get32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static uint64_t get64(const unsigned char *p) { return get32(p) | (uint64_t)get32(p+4)<<32; }
static void put16(unsigned char *p, uint16_t v) { p[0]=(unsigned char)v; p[1]=(unsigned char)(v>>8); }
static void put32(unsigned char *p, uint32_t v) {
    for (unsigned i=0; i<4; ++i) p[i]=(unsigned char)(v>>(8*i));
}
static void put64(unsigned char *p, uint64_t v) { put32(p,(uint32_t)v); put32(p+4,(uint32_t)(v>>32)); }

static int message_valid(const XcxCoopEncounterMessage *m) {
    if (!m) return 0;
    const XcxCoopEnemyAuthoritySnapshot *h=&m->snapshot;
    const XcxCoopEnemyAuthoritySpec *s=&h->spec;
    if (!m->session_token || !m->host_binding || !h->incarnation || !h->epoch || !h->sequence ||
        !h->source_ms || m->message_ms<h->source_ms || !s->test_context ||
        s->source_bank_id<1 || s->source_bank_id>2 || s->source_ordinal>=4096 ||
        s->member_count!=1 || !s->enemy_data_id || !s->level || s->max_hp<=0 ||
        h->hp<0 || h->hp>s->max_hp) return 0;
    if (m->type==XCX_COOP_ENCOUNTER_REVOKE) {
        if (h->ready || (!!m->guest_incarnation != !!m->guest_binding)) return 0;
        return m->sender_role==XCX_COOP_ENCOUNTER_HOST ||
            (m->sender_role==XCX_COOP_ENCOUNTER_GUEST && m->guest_incarnation);
    }
    if (h->ready!=1 || !h->hp) return 0;
    if (m->type==XCX_COOP_ENCOUNTER_OFFER)
        return m->sender_role==XCX_COOP_ENCOUNTER_HOST && !m->guest_incarnation && !m->guest_binding;
    if (!m->guest_incarnation || !m->guest_binding) return 0;
    if (m->type==XCX_COOP_ENCOUNTER_ADMIT_ACK) return m->sender_role==XCX_COOP_ENCOUNTER_GUEST;
    if (m->type==XCX_COOP_ENCOUNTER_OBSERVATION) return m->sender_role==XCX_COOP_ENCOUNTER_HOST;
    return 0;
}

int xcx_coop_encounter_wire_encode(const XcxCoopEncounterMessage *m, unsigned char *p, size_t size) {
    if (!p || size!=XCX_COOP_ENCOUNTER_WIRE_SIZE) return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    memset(p,0,size);
    if (!message_valid(m)) return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    memcpy(p,"XCEH",4); put16(p+4,1); p[6]=(unsigned char)m->type; p[7]=(unsigned char)m->sender_role;
    const XcxCoopEnemyAuthoritySnapshot *h=&m->snapshot;
    const XcxCoopEnemyAuthoritySpec *s=&h->spec;
    put64(p+8,m->session_token); put64(p+16,s->test_context); put64(p+24,h->incarnation);
    put64(p+32,m->guest_incarnation); put64(p+40,h->epoch); put64(p+48,h->sequence);
    put64(p+56,h->source_ms); put64(p+64,m->host_binding); put64(p+72,m->guest_binding);
    put64(p+80,m->message_ms); put32(p+88,s->source_bank_id); put32(p+92,s->source_ordinal);
    put32(p+96,s->group_key); put32(p+100,s->member_count); put16(p+104,s->enemy_data_id);
    put16(p+106,s->level); put32(p+108,(uint32_t)s->max_hp); put32(p+112,(uint32_t)h->hp);
    put32(p+116,h->ready);
    return XCX_COOP_ENCOUNTER_WIRE_PACKET;
}
int xcx_coop_encounter_wire_decode(const unsigned char *p, size_t size, XcxCoopEncounterMessage *out) {
    if (out) memset(out,0,sizeof *out);
    if (!p || !out) return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    if (size!=XCX_COOP_ENCOUNTER_WIRE_SIZE || memcmp(p,"XCEH",4) || get16(p+4)!=1 || get64(p+120))
        return XCX_COOP_ENCOUNTER_WIRE_REJECTED;
    uint32_t maximum=get32(p+108), hp=get32(p+112);
    if (maximum>INT32_MAX || hp>INT32_MAX) return XCX_COOP_ENCOUNTER_WIRE_REJECTED;
    XcxCoopEncounterMessage m={0};
    m.type=p[6]; m.sender_role=p[7]; m.session_token=get64(p+8); m.guest_incarnation=get64(p+32);
    m.host_binding=get64(p+64); m.guest_binding=get64(p+72); m.message_ms=get64(p+80);
    XcxCoopEnemyAuthoritySnapshot *h=&m.snapshot;
    XcxCoopEnemyAuthoritySpec *s=&h->spec;
    s->test_context=get64(p+16); h->incarnation=get64(p+24); h->epoch=get64(p+40);
    h->sequence=get64(p+48); h->source_ms=get64(p+56); s->source_bank_id=get32(p+88);
    s->source_ordinal=get32(p+92); s->group_key=get32(p+96); s->member_count=get32(p+100);
    s->enemy_data_id=get16(p+104); s->level=get16(p+106); s->max_hp=(int32_t)maximum;
    h->hp=(int32_t)hp; h->ready=get32(p+116);
    if (!message_valid(&m)) return XCX_COOP_ENCOUNTER_WIRE_REJECTED;
    *out=m;
    return XCX_COOP_ENCOUNTER_WIRE_PACKET;
}

static int death_message_valid(const XcxCoopEncounterMessage *m) {
    return m && m->sender_role==XCX_COOP_ENCOUNTER_HOST && m->guest_incarnation &&
        m->guest_binding && m->snapshot.ready==0 && m->snapshot.hp==0;
}
int xcx_coop_death_wire_encode(const XcxCoopEncounterMessage *m,unsigned char *p,size_t size) {
    if (!p || size!=XCX_COOP_ENCOUNTER_WIRE_SIZE) return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    memset(p,0,size);
    if (!m) return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    XcxCoopEncounterMessage copy=*m;
    if (copy.type==XCX_COOP_DEATH_MESSAGE) {
        if (!death_message_valid(m)) return XCX_COOP_ENCOUNTER_WIRE_INVALID;
        copy.type=XCX_COOP_ENCOUNTER_REVOKE;
    }
    int result=xcx_coop_encounter_wire_encode(&copy,p,size);
    if (result==XCX_COOP_ENCOUNTER_WIRE_PACKET) { memcpy(p,"XCED",4);p[6]=(unsigned char)m->type; }
    return result;
}
int xcx_coop_death_wire_decode(const unsigned char *p,size_t size,XcxCoopEncounterMessage *out) {
    if (out) memset(out,0,sizeof *out);
    if (!p || !out) return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    if (size!=XCX_COOP_ENCOUNTER_WIRE_SIZE || memcmp(p,"XCED",4)) return XCX_COOP_ENCOUNTER_WIRE_REJECTED;
    unsigned char copy[XCX_COOP_ENCOUNTER_WIRE_SIZE];memcpy(copy,p,size);memcpy(copy,"XCEH",4);
    if (p[6]==XCX_COOP_DEATH_MESSAGE) copy[6]=XCX_COOP_ENCOUNTER_REVOKE;
    XcxCoopEncounterMessage m;
    if (xcx_coop_encounter_wire_decode(copy,size,&m)!=XCX_COOP_ENCOUNTER_WIRE_PACKET)
        return XCX_COOP_ENCOUNTER_WIRE_REJECTED;
    if (p[6]==XCX_COOP_DEATH_MESSAGE) {
        m.type=XCX_COOP_DEATH_MESSAGE;
        if (!death_message_valid(&m)) return XCX_COOP_ENCOUNTER_WIRE_REJECTED;
    }
    *out=m;return XCX_COOP_ENCOUNTER_WIRE_PACKET;
}

int xcx_coop_combat_frame_decode(const unsigned char *p,size_t size,XcxCoopCombatFrame *out) {
    if (out) memset(out,0,sizeof *out);
    if (!p || !out || size!=XCX_COOP_COMBAT_FRAME_SIZE) return 0;
    /* No unbounded inner parser sees the data: exactly one known event. */
    if (get64(p)!=0 || get32(p+8)!=64 || get32(p+24)!=0x20506) return 0;
    XcxCoopCombatFrame f={0};
    const unsigned char *body=p+32;
    f.target_id=get64(body); f.source_id=get64(body+8);
    uint32_t amount=get32(body+28);
    if (!f.target_id || !f.source_id || f.target_id==f.source_id || !amount || amount>INT32_MAX) return 0;
    f.amount=(int32_t)amount; f.control=get32(body+32);
    if (f.control&0x18) return 0;
    for (unsigned i=0;i<3;i++) {
        f.float_bits[i]=get32(body+16+4*i);
        if ((f.float_bits[i]&0x7f800000u)==0x7f800000u) return 0;
    }
    *out=f; return 1;
}
static int combat_message_valid(const XcxCoopCombatMessage *m) {
    if (!m || m->has_frame>1 || !message_valid(&m->encounter)) return 0;
    if (!m->has_frame) {
        for (unsigned i=0;i<sizeof m->frame;i++) if(m->frame[i]) return 0;
        return 1;
    }
    XcxCoopCombatFrame f;
    return m->encounter.type==XCX_COOP_ENCOUNTER_OBSERVATION &&
        m->encounter.sender_role==XCX_COOP_ENCOUNTER_HOST &&
        xcx_coop_combat_frame_decode(m->frame,sizeof m->frame,&f) &&
        (int64_t)m->encounter.snapshot.hp+f.amount<=m->encounter.snapshot.spec.max_hp;
}
int xcx_coop_combat_wire_encode(const XcxCoopCombatMessage *m,unsigned char *p,size_t size) {
    if (!p || (size!=128 && size!=XCX_COOP_COMBAT_WIRE_SIZE)) return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    memset(p,0,size);
    if (!combat_message_valid(m) || size!=(m->has_frame?XCX_COOP_COMBAT_WIRE_SIZE:128))
        return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    if (xcx_coop_encounter_wire_encode(&m->encounter,p,128)!=XCX_COOP_ENCOUNTER_WIRE_PACKET)
        return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    memcpy(p,"XCCB",4);
    if(m->has_frame) memcpy(p+128,m->frame,sizeof m->frame);
    return XCX_COOP_ENCOUNTER_WIRE_PACKET;
}
int xcx_coop_combat_wire_decode(const unsigned char *p,size_t size,XcxCoopCombatMessage *out) {
    if (out) memset(out,0,sizeof *out);
    if (!p || !out) return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    if ((size!=128 && size!=XCX_COOP_COMBAT_WIRE_SIZE) || memcmp(p,"XCCB",4))
        return XCX_COOP_ENCOUNTER_WIRE_REJECTED;
    unsigned char prefix[128]; memcpy(prefix,p,sizeof prefix); memcpy(prefix,"XCEH",4);
    XcxCoopCombatMessage m={0};
    if (xcx_coop_encounter_wire_decode(prefix,sizeof prefix,&m.encounter)!=XCX_COOP_ENCOUNTER_WIRE_PACKET)
        return XCX_COOP_ENCOUNTER_WIRE_REJECTED;
    m.has_frame=size==XCX_COOP_COMBAT_WIRE_SIZE;
    if(m.has_frame) memcpy(m.frame,p+128,sizeof m.frame);
    if(!combat_message_valid(&m)) return XCX_COOP_ENCOUNTER_WIRE_REJECTED;
    *out=m; return XCX_COOP_ENCOUNTER_WIRE_PACKET;
}
int xcx_coop_combat_proposal_matches(const XcxCoopEnemyHpProposal *p,const XcxCoopCombatMessage *m,
    uint64_t target,uint64_t source) {
    if (!p || !m || !m->has_frame || !combat_message_valid(m)) return 0;
    XcxCoopCombatFrame f;
    if (!xcx_coop_combat_frame_decode(m->frame,sizeof m->frame,&f)) return 0;
    const XcxCoopEnemyAuthoritySnapshot *h=&m->encounter.snapshot;
    const XcxCoopEnemyAuthoritySpec *a=&p->spec,*b=&h->spec;
    return target && source && target==f.target_id && source==f.source_id &&
        p->incarnation==h->incarnation && p->epoch==h->epoch && p->sequence==h->sequence &&
        p->source_ms==h->source_ms && p->local_binding==m->encounter.guest_binding &&
        p->target_hp==h->hp && p->target_hp>0 && p->expected_guest_hp>p->target_hp &&
        (int64_t)p->expected_guest_hp-p->target_hp==f.amount &&
        a->test_context==b->test_context && a->source_bank_id==b->source_bank_id &&
        a->source_ordinal==b->source_ordinal && a->group_key==b->group_key &&
        a->member_count==b->member_count && a->enemy_data_id==b->enemy_data_id &&
        a->level==b->level && a->max_hp==b->max_hp;
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <wchar.h>

typedef struct EncounterSocketApi {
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
} EncounterSocketApi;
struct XcxCoopEncounterWire {
    EncounterSocketApi api;
    SOCKET fd;
    struct sockaddr_in peer;
    XcxCoopEncounterWireStats stats;
    uint64_t token, context, host_incarnation, guest_incarnation;
    uint32_t role;
    int started,death_dialect;
};
static void count(uint64_t *value) { if (*value!=UINT64_MAX) ++*value; }
static uint16_t network16(uint16_t v) { return (uint16_t)((v<<8)|(v>>8)); }
static HMODULE system_library(const wchar_t *name) {
    wchar_t path[MAX_PATH];
    UINT length=GetSystemDirectoryW(path,MAX_PATH);
    size_t tail=wcslen(name);
    if (!length || length>=MAX_PATH || tail>=MAX_PATH-length) return NULL;
    memcpy(path+length,name,(tail+1)*sizeof *path);
    return LoadLibraryW(path);
}
static int random_incarnation(uint64_t *out) {
    HMODULE module=system_library(L"\\bcrypt.dll");
    if (!module) return 0;
    LONG (WINAPI *generate)(void *,unsigned char *,ULONG,ULONG)=NULL;
    FARPROC proc=GetProcAddress(module,"BCryptGenRandom");
    _Static_assert(sizeof generate==sizeof proc,"function pointer width");
    if (proc) memcpy(&generate,&proc,sizeof proc);
    *out=0;
    if (generate) for (unsigned i=0;i<4 && !*out;++i)
        if (generate(NULL,(unsigned char *)out,sizeof *out,2)<0) { *out=0;break; }
    FreeLibrary(module);
    return *out!=0;
}
static int load_api(EncounterSocketApi *api) {
    api->module=system_library(L"\\ws2_32.dll");
    if (!api->module) return 0;
#define LOAD(member,symbol) do { \
    FARPROC proc=GetProcAddress(api->module,symbol); if (!proc) return 0; \
    _Static_assert(sizeof api->member==sizeof proc,"function pointer width"); \
    memcpy(&api->member,&proc,sizeof proc); \
} while (0)
    LOAD(startup,"WSAStartup"); LOAD(cleanup,"WSACleanup"); LOAD(socket_fn,"socket");
    LOAD(close_fn,"closesocket"); LOAD(bind_fn,"bind"); LOAD(option_fn,"setsockopt");
    LOAD(ioctl_fn,"ioctlsocket"); LOAD(send_fn,"sendto"); LOAD(recv_fn,"recvfrom");
    LOAD(error_fn,"WSAGetLastError");
#undef LOAD
    return 1;
}
static XcxCoopEncounterWire *wire_open(uint32_t role,
    uint64_t token,uint64_t context,uint64_t incarnation,int death_dialect) {
    if ((role!=XCX_COOP_ENCOUNTER_HOST && role!=XCX_COOP_ENCOUNTER_GUEST) ||
        !token || !context || !incarnation) return NULL;
    XcxCoopEncounterWire *w=calloc(1,sizeof *w);
    if (!w) return NULL;
    w->fd=INVALID_SOCKET; w->role=role; w->token=token; w->context=context; w->host_incarnation=incarnation;
    w->death_dialect=death_dialect;
    if (role==XCX_COOP_ENCOUNTER_GUEST && !random_incarnation(&w->guest_incarnation)) goto fail;
    if (!load_api(&w->api)) goto fail;
    WSADATA data;
    if (w->api.startup(MAKEWORD(2,2),&data)) goto fail;
    w->started=1;
    if (data.wVersion!=MAKEWORD(2,2)) goto fail;
    w->fd=w->api.socket_fn(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    if (w->fd==INVALID_SOCKET) goto fail;
    BOOL exclusive=TRUE;
    if (w->api.option_fn(w->fd,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,(const char *)&exclusive,sizeof exclusive)) goto fail;
    u_long nonblocking=1;
    if (w->api.ioctl_fn(w->fd,FIONBIO,&nonblocking)) goto fail;
    struct sockaddr_in address={0};
    address.sin_family=AF_INET;
    uint16_t host_port=death_dialect==2?XCX_COOP_COMBAT_HOST_PORT:
        death_dialect?XCX_COOP_DEATH_HOST_PORT:XCX_COOP_ENCOUNTER_HOST_PORT;
    uint16_t guest_port=death_dialect==2?XCX_COOP_COMBAT_GUEST_PORT:
        death_dialect?XCX_COOP_DEATH_GUEST_PORT:XCX_COOP_ENCOUNTER_GUEST_PORT;
    address.sin_port=network16(role==XCX_COOP_ENCOUNTER_HOST?host_port:guest_port);
    const unsigned char loopback[4]={127,0,0,1};
    memcpy(&address.sin_addr.s_addr,loopback,sizeof loopback);
    if (w->api.bind_fn(w->fd,(const struct sockaddr *)&address,sizeof address)) goto fail;
    w->peer=address;
    w->peer.sin_port=network16(role==XCX_COOP_ENCOUNTER_HOST?guest_port:host_port);
    return w;
fail:
    xcx_coop_encounter_wire_close(w);
    return NULL;
}
XcxCoopEncounterWire *xcx_coop_encounter_wire_open(uint32_t role,uint64_t token,uint64_t context,uint64_t incarnation) {
    return wire_open(role,token,context,incarnation,0);
}
XcxCoopEncounterWire *xcx_coop_death_wire_open(uint32_t role,uint64_t token,uint64_t context,uint64_t incarnation) {
    return wire_open(role,token,context,incarnation,1);
}
XcxCoopEncounterWire *xcx_coop_combat_wire_open(uint32_t role,uint64_t token,uint64_t context,uint64_t incarnation) {
    return wire_open(role,token,context,incarnation,2);
}
void xcx_coop_encounter_wire_close(XcxCoopEncounterWire *w) {
    if (!w) return;
    if (w->fd!=INVALID_SOCKET && w->api.close_fn) w->api.close_fn(w->fd);
    if (w->started) w->api.cleanup();
    if (w->api.module) FreeLibrary(w->api.module);
    free(w);
}
uint64_t xcx_coop_encounter_wire_guest_incarnation(const XcxCoopEncounterWire *w) {
    return w?w->guest_incarnation:0;
}
const XcxCoopEncounterWireStats *xcx_coop_encounter_wire_stats(const XcxCoopEncounterWire *w) {
    return w?&w->stats:NULL;
}
static int config_matches(const XcxCoopEncounterWire *w,const XcxCoopEncounterMessage *m,int incoming) {
    uint32_t role=incoming?(w->role==XCX_COOP_ENCOUNTER_HOST?XCX_COOP_ENCOUNTER_GUEST:XCX_COOP_ENCOUNTER_HOST):w->role;
    if (m->sender_role!=role || m->session_token!=w->token || m->snapshot.spec.test_context!=w->context ||
        m->snapshot.incarnation!=w->host_incarnation) return 0;
    if (w->role==XCX_COOP_ENCOUNTER_GUEST) {
        int unbound=incoming && (m->type==XCX_COOP_ENCOUNTER_OFFER || m->type==XCX_COOP_ENCOUNTER_REVOKE) &&
            !m->guest_incarnation;
        if (!unbound && m->guest_incarnation!=w->guest_incarnation) return 0;
    }
    return 1;
}
static int reject(XcxCoopEncounterWire *w,uint32_t why) {
    count(&w->stats.rejected); w->stats.last_reject=why;
    return XCX_COOP_ENCOUNTER_WIRE_REJECTED;
}
static int socket_error(XcxCoopEncounterWire *w,int error) {
    w->stats.last_socket_error=error;
    if (error==WSAEWOULDBLOCK) { count(&w->stats.would_block);return XCX_COOP_ENCOUNTER_WIRE_EMPTY; }
    if (error==WSAEMSGSIZE || error==WSAENOBUFS) { count(&w->stats.overflows);return XCX_COOP_ENCOUNTER_WIRE_OVERFLOW; }
    count(&w->stats.io_errors);
    return XCX_COOP_ENCOUNTER_WIRE_IO_ERROR;
}
int xcx_coop_encounter_wire_send(XcxCoopEncounterWire *w,const XcxCoopEncounterMessage *m) {
    if(w && w->death_dialect==2) return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    unsigned char bytes[XCX_COOP_ENCOUNTER_WIRE_SIZE];
    if (!w || (w->death_dialect?xcx_coop_death_wire_encode(m,bytes,sizeof bytes):
        xcx_coop_encounter_wire_encode(m,bytes,sizeof bytes))!=XCX_COOP_ENCOUNTER_WIRE_PACKET ||
        !config_matches(w,m,0)) return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    int sent=w->api.send_fn(w->fd,(const char *)bytes,sizeof bytes,0,(const struct sockaddr *)&w->peer,sizeof w->peer);
    if (sent==sizeof bytes) { count(&w->stats.sent);return XCX_COOP_ENCOUNTER_WIRE_PACKET; }
    if (sent==SOCKET_ERROR) return socket_error(w,w->api.error_fn());
    count(&w->stats.io_errors);
    return XCX_COOP_ENCOUNTER_WIRE_IO_ERROR;
}
int xcx_coop_encounter_wire_recv(XcxCoopEncounterWire *w,XcxCoopEncounterMessage *out) {
    if (out) memset(out,0,sizeof *out);
    if (!w || !out || w->death_dialect==2) return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    unsigned char bytes[XCX_COOP_ENCOUNTER_WIRE_SIZE+1];
    struct sockaddr_in from={0}; int length=sizeof from;
    int received=w->api.recv_fn(w->fd,(char *)bytes,sizeof bytes,0,(struct sockaddr *)&from,&length);
    if (received==SOCKET_ERROR) return socket_error(w,w->api.error_fn());
    if (received>XCX_COOP_ENCOUNTER_WIRE_SIZE) {
        count(&w->stats.overflows); w->stats.last_reject=XCX_COOP_ENCOUNTER_WIRE_REJECT_SIZE;
        return XCX_COOP_ENCOUNTER_WIRE_OVERFLOW;
    }
    if (length!=sizeof from || from.sin_family!=AF_INET || from.sin_addr.s_addr!=w->peer.sin_addr.s_addr ||
        from.sin_port!=w->peer.sin_port) return reject(w,XCX_COOP_ENCOUNTER_WIRE_REJECT_ENDPOINT);
    if (received!=XCX_COOP_ENCOUNTER_WIRE_SIZE) return reject(w,XCX_COOP_ENCOUNTER_WIRE_REJECT_SIZE);
    XcxCoopEncounterMessage m;
    if ((w->death_dialect?xcx_coop_death_wire_decode(bytes,sizeof bytes-1,&m):
        xcx_coop_encounter_wire_decode(bytes,sizeof bytes-1,&m))!=XCX_COOP_ENCOUNTER_WIRE_PACKET)
        return reject(w,XCX_COOP_ENCOUNTER_WIRE_REJECT_ENCODING);
    if (!config_matches(w,&m,1)) return reject(w,XCX_COOP_ENCOUNTER_WIRE_REJECT_CONFIG);
    *out=m; count(&w->stats.received);
    return XCX_COOP_ENCOUNTER_WIRE_PACKET;
}
int xcx_coop_combat_wire_send(XcxCoopEncounterWire *w,const XcxCoopCombatMessage *m) {
    unsigned char bytes[XCX_COOP_COMBAT_WIRE_SIZE];
    if(!w || w->death_dialect!=2 || !m) return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    size_t size=m->has_frame?sizeof bytes:128;
    if(xcx_coop_combat_wire_encode(m,bytes,size)!=XCX_COOP_ENCOUNTER_WIRE_PACKET ||
       !config_matches(w,&m->encounter,0)) return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    int sent=w->api.send_fn(w->fd,(const char *)bytes,(int)size,0,(const struct sockaddr *)&w->peer,sizeof w->peer);
    if(sent==(int)size) {count(&w->stats.sent);return XCX_COOP_ENCOUNTER_WIRE_PACKET;}
    if(sent==SOCKET_ERROR) return socket_error(w,w->api.error_fn());
    count(&w->stats.io_errors);return XCX_COOP_ENCOUNTER_WIRE_IO_ERROR;
}
int xcx_coop_combat_wire_recv(XcxCoopEncounterWire *w,XcxCoopCombatMessage *out) {
    if(out) memset(out,0,sizeof *out);
    if(!w || !out || w->death_dialect!=2) return XCX_COOP_ENCOUNTER_WIRE_INVALID;
    unsigned char bytes[XCX_COOP_COMBAT_WIRE_SIZE+1];
    struct sockaddr_in from={0};int length=sizeof from;
    int received=w->api.recv_fn(w->fd,(char *)bytes,sizeof bytes,0,(struct sockaddr *)&from,&length);
    if(received==SOCKET_ERROR) return socket_error(w,w->api.error_fn());
    if(received>XCX_COOP_COMBAT_WIRE_SIZE) {
        count(&w->stats.overflows);w->stats.last_reject=XCX_COOP_ENCOUNTER_WIRE_REJECT_SIZE;
        return XCX_COOP_ENCOUNTER_WIRE_OVERFLOW;
    }
    if(length!=sizeof from || from.sin_family!=AF_INET || from.sin_addr.s_addr!=w->peer.sin_addr.s_addr ||
       from.sin_port!=w->peer.sin_port) return reject(w,XCX_COOP_ENCOUNTER_WIRE_REJECT_ENDPOINT);
    if(received!=128 && received!=XCX_COOP_COMBAT_WIRE_SIZE) return reject(w,XCX_COOP_ENCOUNTER_WIRE_REJECT_SIZE);
    XcxCoopCombatMessage m;
    if(xcx_coop_combat_wire_decode(bytes,(size_t)received,&m)!=XCX_COOP_ENCOUNTER_WIRE_PACKET)
        return reject(w,XCX_COOP_ENCOUNTER_WIRE_REJECT_ENCODING);
    if(!config_matches(w,&m.encounter,1)) return reject(w,XCX_COOP_ENCOUNTER_WIRE_REJECT_CONFIG);
    *out=m;count(&w->stats.received);return XCX_COOP_ENCOUNTER_WIRE_PACKET;
}
#else
XcxCoopEncounterWire *xcx_coop_combat_wire_open(uint32_t role,uint64_t token,uint64_t context,uint64_t incarnation) {
    (void)role;(void)token;(void)context;(void)incarnation;return NULL;
}
int xcx_coop_combat_wire_send(XcxCoopEncounterWire *w,const XcxCoopCombatMessage *m) {
    (void)w;(void)m;return XCX_COOP_ENCOUNTER_WIRE_INVALID;
}
int xcx_coop_combat_wire_recv(XcxCoopEncounterWire *w,XcxCoopCombatMessage *out) {
    (void)w;if(out)memset(out,0,sizeof *out);return XCX_COOP_ENCOUNTER_WIRE_INVALID;
}
XcxCoopEncounterWire *xcx_coop_encounter_wire_open(uint32_t role,uint64_t token,uint64_t context,uint64_t incarnation) {
    (void)role;(void)token;(void)context;(void)incarnation;return NULL;
}
XcxCoopEncounterWire *xcx_coop_death_wire_open(uint32_t role,uint64_t token,uint64_t context,uint64_t incarnation) {
    (void)role;(void)token;(void)context;(void)incarnation;return NULL;
}
void xcx_coop_encounter_wire_close(XcxCoopEncounterWire *w) { (void)w; }
uint64_t xcx_coop_encounter_wire_guest_incarnation(const XcxCoopEncounterWire *w) { (void)w;return 0; }
const XcxCoopEncounterWireStats *xcx_coop_encounter_wire_stats(const XcxCoopEncounterWire *w) { (void)w;return NULL; }
int xcx_coop_encounter_wire_send(XcxCoopEncounterWire *w,const XcxCoopEncounterMessage *m) {
    (void)w;(void)m;return XCX_COOP_ENCOUNTER_WIRE_INVALID;
}
int xcx_coop_encounter_wire_recv(XcxCoopEncounterWire *w,XcxCoopEncounterMessage *out) {
    (void)w;if(out)memset(out,0,sizeof *out);return XCX_COOP_ENCOUNTER_WIRE_INVALID;
}
#endif
