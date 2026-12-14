#include "coop_native_cost.h"
#include "coop_native_session.h"
#include "coop_native_action_sender.h"
#include "coop_native_player_probe.h"
#include "coop_native_players.h"
#include "coop_native_fast_travel.h"
#include "session_state.h"
#include "coop_native_player_flow.h"
#include "coop_native_world_observe.h"
#include "coop_native_world_follow.h"
#include "coop_native_enemies.h"
#include "coop_native_enemy_receive.h"
#include "coop_native_session_start.h"
#include "coop_native_session_transport.h"
#include "coop_native_session_assembly.h"
#include "coop_native_session_roster.h"
#include "coop_native_session_packet.h"
#include "coop_native_combat_runtime.h"
#include "coop_native_combat_drain.h"
#include "coop_native_action_drain.h"
#include "coop_native_action_runtime.h"
#include "coop_native_enemy_action_runtime.h"
#include "coop_native_enemy_damage_runtime.h"
#include "coop_native_enemy_damage_drain.h"
#include "coop_local_gsm.h"
#include "coop_local_backend.h"
#include "coop_native_admission.h"
#include "coop_area_gate.h"
#include "coop_native_clock_guard.h"
#include "coop_squad_screen.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
static struct {
    unsigned enabled,role,started,connected,closing,closed,announced,initialized,caller_pin,quarantined,gsm_created,held_logged,dispatch_refusals;
    uint64_t token,owner,tls,guest_thread,controller,controller_control;
    uint64_t begin_ms,last_log,last_status,close_ms,seen_actor,settled_ms;
    XcxCoopAreaGate area;
    XcxLocalProvider *provider;
    XcxLocalControl *control;
    XcxLocalBackendPair backend;
    XcxNativeSessionTransport *transport;
} live;
static atomic_flag busy=ATOMIC_FLAG_INIT;

static int read_at(uint64_t a,void *out,size_t n) {
    return a>=0x10000 && a<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-a && plat_mem_read(a,out,n);
}
static uint64_t field(uint64_t p,unsigned offset) {
    uint64_t x=0;if(p>=0x10000 && !(p&7) && p<RT_ADDRESS_LIMIT-0x10000)
        (void)read_at(p+offset,&x,8);
    return x;
}
static uint32_t word(uint64_t p,unsigned offset) {
    uint32_t x=0;if(p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000)
        (void)read_at(p+offset,&x,4);
    return x;
}
static int roster_ready(uint64_t controller,unsigned role,const XcxNativeSessionStatus *status) {
    /* Native45d6b0 appends dense 0x3a0-byte profiles; native45db20 compacts
       removals. Native45d840 records local ID at +48 and local slot at +398.
       Controller+92c0 is the host's allocation table, not a guest local ID. */
    struct { uint64_t count,id[2];uint32_t local_slot;uint16_t slot[2]; } sample[2]={{0}};
    if((role!=1 && role!=2) || status->participant_count!=2 || status->participant_slot>=4)return 0;
    for(unsigned pass=0;pass<2;pass++) {
        if(!read_at(controller+0x92b0,&sample[pass].count,8) ||
           !read_at(controller+0x92b8,&sample[pass].local_slot,4))return 0;
        for(unsigned i=0;i<2;i++) {
            uint64_t profile=controller+0x8430+0x3a0*i;
            if(!read_at(profile+0x48,&sample[pass].id[i],8) ||
               !read_at(profile+0x398,&sample[pass].slot[i],2))return 0;
        }
    }
    if(memcmp(&sample[0],&sample[1],sizeof sample[0]) || sample[0].count!=2 ||
       sample[0].local_slot!=status->participant_slot || sample[0].slot[0]>=4 ||
       sample[0].slot[1]>=4 || sample[0].slot[0]==sample[0].slot[1])return 0;
    if(!((sample[0].id[0]==1 && sample[0].id[1]==2) ||
         (sample[0].id[0]==2 && sample[0].id[1]==1)))return 0;
    return sample[0].slot[sample[0].id[0]==role?0:1]==sample[0].local_slot;
}
static int listener_present(uint64_t controller,unsigned count_offset,unsigned entries_offset,uint64_t vtable) {
    uint64_t count,again;
    if(!read_at(controller+count_offset,&count,8) || count>8)return 0;
    for(uint64_t i=0;i<count;i++) {
        uint64_t entry=controller+entries_offset+0x40*i,first[8],second[8];
        if(!read_at(entry,first,sizeof first) || !read_at(entry,second,sizeof second) ||
           memcmp(first,second,sizeof first))return 0;
        if(first[0]==UINT64_C(0x1e210319) && first[6]==entry+0x10 &&
           first[2]==vtable && first[3]==controller)
            return read_at(controller+count_offset,&again,8) && again==count;
    }
    return 0;
}
static int peer_listener_ready(void) {
    uint64_t session=field(live.controller,0x18);
    if(!session)return 0;
    if(live.role==2)return field(session,0xa8)==live.controller+0x10d8 &&
        field(live.controller,0x10d8)==MAIN(0x1c56c20) &&
        field(MAIN(0x1c56c20),0x10)==MAIN(0x45e4e0);
    uint8_t enabled=0;
    uint16_t slot=UINT16_MAX;
    return field(live.controller,0x92b0)==1 && word(live.controller,0x92b8)==0 &&
        field(live.controller,0x8430+0x48)==1 &&
        read_at(live.controller+0x8430+0x398,&slot,2) && slot==0 &&
        read_at(live.controller+0x8400,&enabled,1) && enabled==1 &&
        field(MAIN(0x1c57308),0x30)==MAIN(0x4621a0) &&
        field(MAIN(0x1c57350),0x30)==MAIN(0x462500) &&
        listener_present(live.controller,0x880,0x680,MAIN(0x1c57308)) &&
        listener_present(live.controller,0xa90,0x890,MAIN(0x1c57350));
}
static uint64_t resolve(uint32_t h) {
    uint8_t ready=0;uint32_t generation=0;uint64_t actor=0;
    if(!(h&0x7ffffu) || !read_at(MAIN(0x1df58c0),&ready,1) || !(ready&1))return 0;
    uint64_t p=MAIN(0x1dc1868)+(uint64_t)((h>>19)&0xfff)*0x18;
    if(h&0x80000000u)p+=0x1a028;
    if(!read_at(p+0x20,&generation,4) || generation!=(h&0x7ffffu) || !read_at(p+0x10,&actor,8))return 0;
    return actor;
}
/* Where this game's player last stood settled (x y z, yaw): the place its world is rebuilt at after a session
   when no actor of it is left. */
static float last_place[4];static int last_place_known;
/* 1 when this game's own player is settled; *settled_class then holds its area
   class (coop_area_gate.h): 1 the overworld, 2 an interior scene (the BLADE
   Barracks). */
static int settled(uint64_t now,uint32_t *settled_class) {
    unsigned char party[0x54],again[0x54];uint32_t h;uint8_t type;
    /* V215 (V214 trace: while riding, publishing still stalled): party entry
       +0xa (byte 0x16 for slot 0) is 0 while the player rides the Skell
       (0x174d14 then names the Skell at +0x10); the character at +0xc is
       still the player. Requiring 1 made every controller (players, enemies,
       received enemies) run 'not ready' for the whole ride. */
    if(!read_at(MAIN(0x1df58d0),party,sizeof party) || party[0x15]!=1 || party[0x16]>1)return 0;
    memcpy(&h,party+0xc,4);uint64_t actor=resolve(h);
    if(!actor || !read_at(actor+0xb4,&type,1) || type!=2 || word(actor,0x130)!=h ||
       (word(actor,0xd0)&((1u<<6)|(1u<<16))) || !field(actor,0x1f0) ||
       !read_at(MAIN(0x1df58d0),again,sizeof again) || memcmp(party,again,sizeof party))return 0;
    XcxCoopAreaSnapshot area;
    if(!xcx_coop_observe_area(MOD_MAIN_BASE,read_at,&area))return 0;
    uint32_t area_class=xcx_coop_area_gate_step(&live.area,now,actor,h,1.0f/30.0f,1,&area);
    if(!area_class)return 0;
    *settled_class=area_class;
    {float place[4];if(read_at(actor+0x50,place,12) && read_at(actor+0x64,place+3,4)){memcpy(last_place,place,sizeof place);last_place_known=1;}}
    if(live.seen_actor!=actor){live.seen_actor=actor;live.settled_ms=now;return 0;}
    return now>=live.settled_ms && now-live.settled_ms>=2000;
}
static uint32_t settled_area(uint64_t now) {uint32_t area_class=0;return settled(now,&area_class)?area_class:0;}
static int gameplay(uint64_t now) {return settled_area(now)==XCX_COOP_AREA_OBSERVED_OVERWORLD;}
static int boundary(Cpu *c,uint64_t controller) {
    static const uint64_t prefix[]={0x4dfb90,0x4e3a40,0x351bb8,0x30fb64,0x3122a4,0x13ea434};
    if(c!=kern_cpu() || c->x[19]!=controller || c->x[30]!=MAIN(0x45fd84) ||
       field(controller,0)!=MAIN(0x1c56bc0) || c->sp&15)return 0;
    uint64_t fp=c->x[29];
    for(unsigned i=0;i<sizeof prefix/sizeof *prefix;i++) {
        uint64_t frame[2],again[2];
        if(fp<c->sp || fp-c->sp>65536-16 || (fp&7) || !read_at(fp,frame,16) ||
           !read_at(fp,again,16) || memcmp(frame,again,16) || frame[1]!=MOD_MAIN_BASE+prefix[i])return 0;
        if(i+1<sizeof prefix/sizeof *prefix && frame[0]<=fp)return 0;
        fp=frame[0];
    }
    uint64_t root=field(MAIN(0x1e0cc48),0),world=field(root,0x78);
    return field(world,0xcf0)==controller && field(world,0xcf8)!=0 &&
        field(MAIN(0x1e0cc48),0)==root && field(root,0x78)==world;
}
static int online_link_enabled(void);
/* The close of a session, from close_request to the retirement of the original session objects.
   started: when it began. quiet: the modules were quiet once and the close was handed to the original (V443).
   forced: it was not finished CLOSE_WATCHDOG_MS later and the original session was closed without them
   (rt_coop_native_session_tick). */
enum { CLOSE_WATCHDOG_MS=15000 };
static struct { uint64_t started; int quiet,forced; } closing_state;
static void close_request(const char *why) {
    if(!live.closing)rt_log("native session: closing: %s",why);
    if(!live.closing){uint64_t now=plat_now_ms();closing_state.started=now?now:1;}
    /* V437 online: the other computer is told now (transport farewell). */
    if(!live.closing && online_link_enabled() && live.transport && xcx_native_session_transport_farewell(live.transport))
        rt_log("online: the other player was told that this game left the session");
    live.closing=1;
    if(live.control && !live.gsm_created)(void)xcx_local_control_request_close(live.control);
}
/* V218: carriers this adapter did not send or did not admit, by the check that
   decided (the player-flow gate, or the roster-only admission of a carrier
   the gate left alone). V217 manual: every Skell-only carrier was dropped for
   two whole sessions behind the single "first refused outbound event" line. */
static struct {
    uint64_t count[2][2],logged[2];unsigned size[2],roster_only[2],reports;unsigned char head[2][4];
} carrier_refusals;
static void carrier_refused(int outbound,int roster_only,const void *bytes,size_t size) {
    unsigned d=!!outbound;
    carrier_refusals.count[d][!!roster_only]++;carrier_refusals.size[d]=(unsigned)size;
    carrier_refusals.roster_only[d]=!!roster_only;memset(carrier_refusals.head[d],0,4);
    if(bytes && size>=8) {
        uint32_t flags;memcpy(&flags,(const unsigned char *)bytes+4,4);size_t offset=flags?40:8;
        if(size>=offset+4)memcpy(carrier_refusals.head[d],(const unsigned char *)bytes+offset,4);
    }
}
static int send_packet(void *unused,uint64_t peer,const void *bytes,size_t size) {
    (void)unused;
    /* The guest while it closes: the packet is taken and dropped, not refused.
       The original's connection to the host probes the link when nothing has arrived for half a second
       (main+0xbea4a0 calls main+0xbeb480), and when the probe's send is refused it marks the host as failed
       (main+0xbeb650). A guest whose host has failed ends the session by itself at once ("first native close
       ... requested=0"). Our close refused every send from its first moment, so the guest's original session
       was gone about a second later, before the received enemies and the players had let go of it, and every
       guest close ended through the "kept until the process ends" fallback (run 20261204-232510, guest). An
       accepted send keeps the original session standing, as it stands through a silent link in play, until our
       modules are quiet and the close is handed to the original the ordinary way. Not past the watchdog: a
       close that does not finish must be able to end. The host is the session's owner; a failed guest does
       not end its session, and its close is as it was. */
    if(live.closing && live.role==2 && !closing_state.forced)return 1;
    uint16_t event=0;
    if(bytes && size>=2)memcpy(&event,bytes,2);
    int admitted=1,projected=0,stripped=0;
    unsigned char view[XCX_NATIVE_SESSION_PACKET_CAPACITY];size_t view_size=0;
    const void *wire=bytes;size_t wire_size=size;
    if(event==0x515) {
        XcxLocalBackendStatus backend={0};
        int players=xcx_native_player_flow_packet(1,peer,bytes,size,0);
        /* Relaxed: drop the retired enemy's removal records and admit the
           rest normally (V96: that one record refused every carrier). */
        if(!players && xcx_native_player_flow_strip_removal(bytes,size,view,sizeof view,&view_size) &&
           xcx_native_player_flow_packet(1,peer,view,view_size,0)==1) {
            wire=view;wire_size=view_size;players=1;stripped=1;
        }
        /* A refused property section is withheld (the native sender keeps it
           unacknowledged and retries), but the reliable roster messages in
           the same carrier go out under the roster-only rules. */
        else if(!players && xcx_native_player_flow_send_roster(bytes,size,view,sizeof view,&view_size)) {
            wire=view;wire_size=view_size;players=-1;projected=1;
        }
        admitted=!live.closing && peer==(live.role==1?2u:1u) &&
            xcx_local_backend_status(&backend) && !backend.faulted && !backend.retired &&
            (players>=0?players:xcx_native_session_roster_send_admit(live.controller,field(live.controller,0x18),
                backend.peer.object,backend.peer.control,live.role,peer,wire,wire_size,read_at));
        if(!admitted && !live.closing)carrier_refused(1,players<0,wire,wire_size);
    }
    int result=admitted && xcx_native_session_transport_send(live.transport,peer,wire,wire_size);
    if(result && event==0x515 && !projected &&
       xcx_native_player_flow_packet(1,peer,stripped?wire:bytes,stripped?wire_size:size,1)==0)return 0;
    if(!result && !live.held_logged && bytes && size>=8) {
        uint16_t event;uint32_t flags;uint64_t sections=0;
        memcpy(&event,bytes,2);memcpy(&flags,(const unsigned char *)bytes+4,4);
        size_t offset=flags?40:8;
        if(size>=offset+8)memcpy(&sections,(const unsigned char *)bytes+offset,8);
        live.held_logged=1;
        rt_log("native session: first refused outbound event %x bytes %llu flags %u section-header %llx",
            event,(unsigned long long)size,flags,(unsigned long long)sections);
    }
    return result;
}
static int send_service(void *unused,uint64_t peer,const void *bytes,size_t size) {
    (void)unused;return xcx_native_session_transport_send_service(live.transport,peer,bytes,size);
}
static int admit_packet(void *unused,uint64_t peer,const void *bytes,size_t size,uint64_t source,uint64_t now) {
    (void)unused;
    XcxLocalBackendStatus backend={0};
    /* V255: the 250 ms age of a received packet was a frame-time assumption
       (a packet read from the socket and not handed to the original reader
       within 250 ms was dropped; the original then retransmitted it). V180
       removed the same assumption from the backend, which keeps its own
       bound on stale queued packets (XCX_LOCAL_MAX_AGE_MS, 10 s); this second
       copy stayed. A host at 7 fps with a 300 ms hitch dropped every carrier
       that waited through it. Passthrough keeps the backend's bound only. */
    if(live.closing || source>now || (now-source>250 && !xcx_native_passthrough()) || peer!=(live.role==1?2u:1u) ||
       !xcx_local_backend_status(&backend) || backend.faulted || backend.retired)return 0;
    uint16_t event=0;
    if(bytes && size>=2)memcpy(&event,bytes,2);
    if(event==0x515) {
        int players=xcx_native_player_flow_packet(0,peer,bytes,size,0);
        int r=players>=0?players:xcx_native_session_roster_admit(live.controller,field(live.controller,0x18),
            backend.peer.object,backend.peer.control,live.role,peer,bytes,size,read_at);
        if(r!=1)carrier_refused(0,players<0,bytes,size);
        /* V73: a stall left only rising rejected counts because every
           authority logs each reason once. Name a carrier that keeps being
           refused, with every authority's latest reason and its bytes. */
        static unsigned consecutive,reports;
        if(r==1)consecutive=0;
        else if(++consecutive==16 || consecutive==256 || consecutive==4096){
            if(reports<24){
                reports++;static const char digits[]="0123456789abcdef";char hex[2*160+1];
                size_t n=size<160?size:160;const unsigned char *b=bytes;
                for(size_t i=0;i<n;i++){hex[2*i]=digits[b[i]>>4];hex[2*i+1]=digits[b[i]&15];}hex[2*n]=0;
                unsigned roster_value=0,roster_expected=0;
                const char *roster=xcx_native_session_roster_reason(&roster_value,&roster_expected);
                rt_log("native receive stall: ms %llu role %u consecutive %u size %zu player-flow %s roster %s value %u expected %u action %s combat %s enemy-action %s enemy-damage %s hex %s",
                    (unsigned long long)plat_now_ms(),live.role,consecutive,size,xcx_native_player_flow_refusal(),
                    roster,roster_value,roster_expected,
                    xcx_native_action_runtime_refusal(),xcx_native_combat_runtime_refusal(),
                    xcx_native_enemy_action_runtime_refusal(),xcx_native_enemy_damage_runtime_refusal(),hex);
            }
        }
        return r;
    }
    return xcx_native_session_assembly_admit(live.controller,field(live.controller,0x18),
        backend.peer.object,backend.peer.control,live.role,peer,bytes,size,read_at);
}
static int dispatch_packet(void *unused,Cpu *c,uint64_t peer,const void *bytes,size_t size,unsigned phase,int success) {
    (void)unused;
    if(!phase){
        XcxNativeSessionRosterPacket roster;
        if(xcx_native_session_roster_decode(bytes,size,&roster)){
            XcxLocalBackendStatus backend={0};
            if(live.closing || peer!=(live.role==1?2u:1u) ||
               !xcx_local_backend_status(&backend) || backend.faulted || backend.retired ||
               !xcx_native_session_roster_dispatch_admit(live.controller,field(live.controller,0x18),
                   backend.peer.object,backend.peer.control,live.role,peer,bytes,size,read_at))return 0;
        }
    }
    /* Mixed property packets perform the same PRE_DISPATCH check on their
       exact roster subrecord view inside the existing player-flow scope. */
    int r=xcx_native_player_flow_dispatch(NULL,c,peer,bytes,size,phase,success);
    if(!r && !phase){
        /* V126: a full carrier admitted at RECEIVE failed PRE and the backend
           closed the session. When only the property section failed, dispatch
           the re-admitted roster-only view instead; the property is retried. */
        const char *why=xcx_native_player_flow_refusal();
        unsigned char view[XCX_NATIVE_SESSION_PACKET_CAPACITY];size_t n=0;
        XcxNativeSessionRosterPacket roster;XcxLocalBackendStatus backend={0};
        if(xcx_native_player_flow_dispatch_roster(bytes,size,view,sizeof view,&n) &&
           xcx_native_session_roster_decode(view,n,&roster) && !live.closing &&
           xcx_local_backend_status(&backend) && !backend.faulted && !backend.retired &&
           xcx_native_session_roster_dispatch_admit(live.controller,field(live.controller,0x18),
               backend.peer.object,backend.peer.control,live.role,peer,view,n,read_at) &&
           xcx_native_player_flow_dispatch(NULL,c,peer,view,n,0,0)==1 &&
           xcx_local_backend_dispatch_replace(view,n))return 1;
        if(live.dispatch_refusals<8){
            live.dispatch_refusals++;
            rt_log("native session: PRE dispatch refused %llu bytes: %s",(unsigned long long)size,why?why:"unknown");
        }
    }
    return r;
}
/* V434 online mode (native_net = online): this game talks to a game on
   another computer. Settings (xcx.ini or the environment):
     native_net_bind    address[:port] to listen on (default: every address;
                        the host's default port is 27880, the guest's any)
     native_net_peer    address:port of the other game (guest: the host;
                        host: optional, only to open its own NAT for the guest)
     native_net_key     64 hex digits: the key the launcher derives from the
                        session password. Given in the environment
                        (XCX_NATIVE_NET_KEY), never written to a file.
     native_net_control a file the launcher may write before a connection
                        with corrected "key=" and "peer=" lines.
   Nothing else of the session differs from split-screen. */
static struct { int enabled; uint64_t control_checked,control_stamp,status_ms; unsigned state,quality_logged,interrupted,peer_generation; } online;
static int online_link_enabled(void) { return online.enabled; }
static int hex_key(const char *text,unsigned char *key) {
    if(!text || strlen(text)!=2*XCX_NATIVE_NET_KEY_BYTES)return 0;
    for(unsigned i=0;i<2*XCX_NATIVE_NET_KEY_BYTES;i++) {
        char ch=text[i];unsigned v=ch>='0'&&ch<='9'?(unsigned)(ch-'0'):ch>='a'&&ch<='f'?(unsigned)(ch-'a'+10):ch>='A'&&ch<='F'?(unsigned)(ch-'A'+10):16;
        if(v>15)return 0;
        if(i&1)key[i/2]|=(unsigned char)v;else key[i/2]=(unsigned char)(v<<4);
    }
    return 1;
}
/* "a.b.c.d" or "a.b.c.d:port", digits only, into network byte order. */
static int endpoint(const char *text,uint32_t *address,uint16_t *port,int port_required) {
    unsigned part[4]={0},digits=0,index=0,value=0;*address=0;*port=0;
    if(!text)return 0;
    const char *p=text;
    for(;;p++) {
        if(*p>='0' && *p<='9'){value=value*10+(unsigned)(*p-'0');if(++digits>3 || value>255)return 0;continue;}
        if(!digits)return 0;
        part[index++]=value;value=0;digits=0;
        if(*p=='.' && index<4)continue;
        break;
    }
    if(index!=4)return 0;
    unsigned char bytes[4]={(unsigned char)part[0],(unsigned char)part[1],(unsigned char)part[2],(unsigned char)part[3]};
    memcpy(address,bytes,4);
    if(*p==':') {
        unsigned long number=0;digits=0;
        for(p++;*p>='0' && *p<='9';p++){number=number*10+(unsigned long)(*p-'0');if(++digits>5 || number>65535)return 0;}
        if(!digits || !number)return 0;
        *port=(uint16_t)((number<<8)|(number>>8));
    } else if(port_required)return 0;
    while(*p==' ' || *p==13 || *p==10 || *p==9)p++;
    return !*p;
}
static void online_text(uint32_t address,uint16_t port,char *text,size_t size) {
    unsigned char b[4];memcpy(b,&address,4);
    snprintf(text,size,"%u.%u.%u.%u:%u",b[0],b[1],b[2],b[3],(unsigned)(uint16_t)((port<<8)|(port>>8)));
}
static void online_register(void) {
    const char *mode=cfg_get("XCX_NATIVE_NET");
    if(!mode || strcmp(mode,"online"))return;
    XcxNativeSessionOnline settings={0};settings.enabled=1;
    const char *bind=cfg_get("XCX_NATIVE_NET_BIND"),*peer=cfg_get("XCX_NATIVE_NET_PEER"),*key=cfg_get("XCX_NATIVE_NET_KEY");
    if(bind && *bind && !endpoint(bind,&settings.bind_address,&settings.bind_port,0))
        rt_log("online: native_net_bind is not an address[:port]; listening on every address");
    if(peer && *peer && !endpoint(peer,&settings.peer_address,&settings.peer_port,1))
        rt_log("online: native_net_peer is not an address:port; waiting for a corrected one");
    settings.have_key=hex_key(key,settings.key);
    /* The protocol of the link. DTLS (Mbed TLS: DTLS 1.2, EC J-PAKE, AES-CCM) where the build has it;
       native_net_link = cng selects the first link (V434 to V438), which is also the only one in a
       build without Mbed TLS. Both games must use the same. */
    const char *link=cfg_get("XCX_NATIVE_NET_LINK");
    settings.link=xcx_native_net_link_available(XCX_NATIVE_NET_LINK_DTLS)?XCX_NATIVE_NET_LINK_DTLS:XCX_NATIVE_NET_LINK_CNG;
    if(link && !strcmp(link,"cng"))settings.link=XCX_NATIVE_NET_LINK_CNG;
    else if(link && *link && strcmp(link,"dtls"))rt_log("online: native_net_link is neither dtls nor cng; using the default");
    else if(link && !strcmp(link,"dtls") && settings.link!=XCX_NATIVE_NET_LINK_DTLS)rt_log("online: this build has no DTLS link; using cng");
    rt_log("online: link protocol %s",settings.link==XCX_NATIVE_NET_LINK_DTLS?"dtls (DTLS 1.2, EC J-PAKE, AES-128-CCM; Mbed TLS)":"cng (first link)");
    /* How long a connected peer may be silent before the session ends.
       Split-screen: 10 s (two processes of one computer). Online 30 s: a
       session cannot be joined again without restarting both games, and
       home connections drop for longer than 10 s (Wi-Fi roaming, a router
       renegotiating). V437 runs: with 30 s, interruptions of 15 s and 25 s
       were bridged and both games agreed afterwards; with 10 s a 15 s
       interruption ended the session. native_net_silence_ms overrides. */
    settings.silence_ms=30000;
    const char *silence=cfg_get("XCX_NATIVE_NET_SILENCE_MS");
    if(silence && *silence)settings.silence_ms=strtoull(silence,NULL,10);
    rt_log("online: a silent peer ends the session after %llu ms",(unsigned long long)settings.silence_ms);
    if(key && *key && !settings.have_key)rt_log("online: the session key is not 64 hex digits; waiting for a corrected one");
    online.enabled=xcx_native_session_transport_online(&settings);
    memset(&settings,0,sizeof settings);
    if(!online.enabled){rt_log("online: the transport was already opened; online mode not applied");return;}
    /* Two computers: two clocks, and a round trip between a clock request
       and its response (coop_native_clock_guard.c, coop_local_gsm.c). */
    xcx_local_gsm_remote_clock(1);
    xcx_coop_native_clock_guard_window(2000); /* covers a 2 s round trip; a lost response frees the next request after 2 s */
    rt_log("online: mode on; role %s; key %s; peer %s",live.role==1?"host":"guest",key&&*key?"given":"not given yet",peer&&*peer?"given":"not given");
}
/* Once a second: the launcher's file. Before a connection it may hold
   corrected settings ("key=", "peer="); at any time "disconnect=1" ends the
   session the ordinary way (the same close as any other, after which this
   game goes on as a single-player game). */
static void close_request(const char *why);
static void online_control(uint64_t now) {
    const char *path=cfg_get("XCX_NATIVE_NET_CONTROL");
    if(!path || !*path || now-online.control_checked<1000)return;
    online.control_checked=now;
    FILE *file=fopen(path,"rb");if(!file)return;
    char text[512];size_t n=fread(text,1,sizeof text-1,file);fclose(file);text[n]=0;
    uint64_t stamp=1469598103934665603ull;
    for(size_t i=0;i<n;i++)stamp=(stamp^(unsigned char)text[i])*1099511628211ull;
    if(stamp==online.control_stamp)return;
    online.control_stamp=stamp;
    unsigned char key[XCX_NATIVE_NET_KEY_BYTES];int have_key=0,disconnect=0;uint32_t address=0;uint16_t port=0;
    for(char *line=text;line && *line;) {
        char *end=strchr(line,10);if(end)*end=0;
        size_t length=strlen(line);if(length && line[length-1]==13)line[length-1]=0;
        if(!strncmp(line,"key=",4))have_key=hex_key(line+4,key);
        else if(!strncmp(line,"peer=",5))(void)endpoint(line+5,&address,&port,1);
        else if(!strcmp(line,"disconnect=1"))disconnect=1;
        line=end?end+1:NULL;
    }
    if(disconnect) {
        memset(key,0,sizeof key);memset(text,0,sizeof text);
        rt_log("online: the player ended online co-op");
        close_request("the player disconnected");return;
    }
    if(!have_key && !address)return;
    int applied=xcx_native_session_transport_online_update(live.transport,have_key?key:NULL,address,port);
    memset(key,0,sizeof key);memset(text,0,sizeof text);
    rt_log("online: corrected settings %s (key %s, peer %s)",applied?"applied":"not applied: a connection exists",
        have_key?"given":"unchanged",address?"given":"unchanged");
}
/* The launcher reads these lines. One on every change of state, and the
   link's quality every two seconds while connected. */
static void online_status(uint64_t now) {
    static const char *const names[]={"idle","listening","calling","proving","connected","refused"};
    XcxNativeNetStats s;
    if(!xcx_native_session_transport_net_stats(live.transport,&s))return;
    char peer[32];online_text(s.peer_address,s.peer_port,peer,sizeof peer);
    if(s.state!=online.state) {
        online.state=s.state;online.status_ms=now;
        rt_log("online: state %s%s%s%s",names[s.state<6?s.state:0],
            s.state==XCX_NATIVE_NET_ESTABLISHED?" with ":"",s.state==XCX_NATIVE_NET_ESTABLISHED?peer:"",
            s.state==XCX_NATIVE_NET_REFUSED?": the host refused the password":
            s.state==XCX_NATIVE_NET_IDLE?": waiting for the password or the host's address":"");
    }
    /* Readout for the launcher: the connection is interrupted (nothing from
       the other game for three seconds) and when it is back. */
    uint64_t silent=live.closing?0:xcx_native_session_transport_silent_ms(live.transport);
    if(!online.interrupted && silent>=3000){online.interrupted=1;rt_log("online: contact interrupted; waiting for the other game");}
    else if(online.interrupted && silent<1000 && !live.closing){online.interrupted=0;rt_log("online: contact restored");}
    if(now-online.status_ms<2000)return;
    online.status_ms=now;
    if(s.state==XCX_NATIVE_NET_CALLING)
        rt_log("online: no answer from %s yet (%llu answers); check the address, the host's port forwarding and firewall",peer,(unsigned long long)s.answers);
    else if(s.state==XCX_NATIVE_NET_LISTENING && s.refused_joins)
        rt_log("online: listening; %llu join attempts refused (wrong password)",(unsigned long long)s.refused_joins);
    else if(s.state==XCX_NATIVE_NET_ESTABLISHED)
        rt_log("online: link round-trip %u ms jitter %u ms; datagrams sent %llu received %llu missing %llu repeated %llu unauthentic %llu foreign %llu incomplete %llu; messaging resent %llu",
            s.rtt_ms,s.jitter_ms,(unsigned long long)s.datagrams_sent,(unsigned long long)s.datagrams_received,
            (unsigned long long)s.missing,(unsigned long long)s.replayed,(unsigned long long)s.unauthentic,
            (unsigned long long)s.foreign,(unsigned long long)s.incomplete,(unsigned long long)s.service_resent);
}
void rt_coop_native_session_register(void) {
    const char *role=cfg_get("XCX_NATIVE_SESSION"),*mode=cfg_get("XCX_COOP_MODE");
    if(!role || !*role || !strcmp(role,"off"))return;
    if(!mode || strcmp(mode,"off") || (strcmp(role,"host") && strcmp(role,"guest"))) {
        rt_log("native session: invalid experiment configuration; disabled");return;
    }
    const char *token=cfg_get("XCX_NATIVE_SESSION_ID");char *end=NULL;
    live.token=token?strtoull(token,&end,16):0;
    if(!live.token || !end || *end){rt_log("native session: missing fresh run token; disabled");return;}
    live.role=!strcmp(role,"host")?1:2;
    /* V257 (docs/native-adapter-audit-20261123.md section 3.10). The strict
       and relaxed admission modes are retired: they are the validation
       stages that passthrough stopped running in V254 to V256 (queue walks,
       value shadows, message authorities, holds), and no build since V175
       runs them. A native session therefore starts only in passthrough, so
       that none of that code can come back into the live path through a
       configuration value. The milestone builds that used those modes
       (V63, V70, V76) are preserved as executables. */
    if(!xcx_native_passthrough()) {
        rt_log("native session: native_admission must be passthrough (strict and relaxed are retired since V257; milestone builds V63, V70 and V76 keep them); disabled");
        return;
    }
    const char *close=cfg_get("XCX_NATIVE_SESSION_CLOSE_MS");
    live.close_ms=close?strtoull(close,NULL,10):0;
    if(!xcx_local_backend_register(1) || !xcx_native_session_start_register(1) || !xcx_local_gsm_register(1))return;
    /* V233: passthrough gives the original builder the original transport's
       packet count per pass (coop_local_backend.h); other modes keep 1. */
    if(xcx_native_passthrough()) {
        xcx_local_backend_set_send_budget(XCX_LOCAL_SEND_BUDGET_ORIGINAL);
        rt_log("native session: packets per builder pass: %u (the original transport's count, 0xc01e70); other admission modes keep 1",(unsigned)XCX_LOCAL_SEND_BUDGET_ORIGINAL);
    }
    live.enabled=1;
    online_register();
    xcx_native_player_probe_register();
    xcx_native_players_register();
    xcx_native_enemies_register();
    xcx_native_enemy_receive_register();
    rt_native_combat_register(); /* Installs no authority unless explicitly living. */
    rt_native_action_register(); /* Separate opt-in basic-action authority. */
    rt_native_enemy_action_register(); /* Separate opt-in original enemy reservations. */
    rt_native_enemy_damage_register(); /* Separate opt-in original enemy to guest damage. */
    rt_log("native session: role %s registered; waiting for settled gameplay; native ID %u",role,live.role);
}
/* Experimental two-phase start. The coordinator grants permission only after both
   processes report an offline leader, follower and settled overworld. The marker
   is unique to the run. The original owns all opening transitions. */
static atomic_int opening_permission;
static int opening_reported;
int xcx_opening_connected(void) {
    return atomic_load_explicit(&opening_permission, memory_order_acquire);
}
void xcx_opening_offline_tick(Cpu *c, uint64_t controller) {
    if (xcx_opening_connected() || !live.enabled || !boundary(c, controller)) return;
    if (atomic_flag_test_and_set_explicit(&busy, memory_order_acquire)) return;
    uint64_t characters = field(MAIN(0x1f90530), 0);
    uint32_t follower = word(MAIN(0x1df58d0), 0x20);
    uint8_t leader_mode = 0, follower_mode = 0;
    int ready = characters && read_at(characters + 0x3a, &leader_mode, 1) &&
        read_at(characters + 0xea, &follower_mode, 1) && leader_mode == 5 &&
        (follower_mode == 2 || follower_mode == 10) && resolve(follower) &&
        gameplay(plat_now_ms());
    if (ready != opening_reported) {
        rt_log("opening offline: role %u ready %d leader-mode %u follower-mode %u follower %08x",
               live.role, ready, leader_mode, follower_mode, follower);
        if (ready && cfg_get("XCX_SHOTS_DIR")) {
            /* 0x34c570 rebuilds the offline party from these descriptors.
               Sample before permission so a join warp cannot affect the comparison. */
            uint64_t persistent=field(MAIN(0x1dc1408),0);
            unsigned char party[32];
            if (persistent && read_at(persistent+0x1b5dc,party,sizeof party)) {
                char hex[65];
                for (unsigned i=0;i<sizeof party;i++) snprintf(hex+2*i,3,"%02x",party[i]);
                rt_log("opening offline: role %u personal party before join %s",live.role,hex);
            }
        }
        opening_reported = ready;
    }
    if (ready) {
        const char *path = getenv("XCX_OPENING_CONNECT_FILE");
        FILE *permission = path && *path ? fopen(path, "rb") : NULL;
        /* The launcher's connect file, or the player's card on the game's own squad screen (coop_squad_screen.c). */
        if (permission || xcx_coop_squad_begun()) {
            if (permission) fclose(permission);
            atomic_store_explicit(&opening_permission, 1, memory_order_release);
            rt_log("opening offline: role %u activating multiplayer", live.role);
        }
    }
    atomic_flag_clear_explicit(&busy, memory_order_release);
}
/* V441: after a session has ended (native owners retired, transport closed), in online mode.
   What the session changed in this game's party is undone by the original itself: 0x34c570 rebuilds the four
   party records from the party list in this game's own save data (save +0x1b5dc; the original calls it at load
   and from its companion respawn, 0x126ed8), and the original coordinate travel to where the player stands
   rebuilds the world, which creates every member and Skell from those records. Nothing of the other game is
   copied or kept. Split-screen keeps its behaviour (the session's own slot restore only). */
static struct { unsigned stage,waiting_logged,transition; uint64_t since,checked; } after;
/* 1 while the launcher's control file says the player ended online co-op ("Disconnect"), or since the player left
   on the game's own details screen and has not chosen a card again (coop_squad_screen.c). */
static int online_disconnected(void) {
    if(xcx_coop_squad_left())return 1;
    const char *path=cfg_get("XCX_NATIVE_NET_CONTROL");
    FILE *file=path && *path?fopen(path,"rb"):NULL;if(!file)return 0;
    char text[512];size_t n=fread(text,1,sizeof text-1,file);fclose(file);text[n]=0;
    int found=0;
    for(char *line=text;line && *line;) {
        char *end=strchr(line,10);if(end)*end=0;
        size_t length=strlen(line);if(length && line[length-1]==13)line[length-1]=0;
        if(!strcmp(line,"disconnect=1"))found=1;
        line=end?end+1:NULL;
    }
    memset(text,0,sizeof text);return found;
}
static void after_session(Cpu *c,uint64_t subject) {
    if(after.stage>=4)return;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return;
    uint64_t now=plat_now_ms();
    {   /* readout: what the rebuild waits for, when that changes */
        static int logged=-1;int b=boundary(c,subject),t=plat_thread_id()==live.owner,g=b && t && gameplay(now);
        int key=b|t<<1|g<<2|(int)after.stage<<3;
        if(key!=logged){logged=key;
            uint64_t party=MAIN(0x1df58d0);uint32_t h=word(party,0xc);uint64_t a=resolve(h);uint8_t type=0,m15=0,m16=0;
            (void)read_at(party+0x15,&m15,1);(void)read_at(party+0x16,&m16,1);if(a)(void)read_at(a+0xb4,&type,1);
            rt_log("native session end: stage %u; controller boundary %d, session thread %d, settled in the overworld %d (area class %u); own party entry: handle %08x actor %llx type %u flags %08x model %llx bytes +0x15 %u +0x16 %u",
                after.stage,b,t,g,b && t?(unsigned)settled_area(now):0u,h,(unsigned long long)a,type,a?word(a,0xd0):0u,
                (unsigned long long)(a?field(a,0x1f0):0),m15,m16);}
    }
    if(!boundary(c,subject) || plat_thread_id()!=live.owner)goto done;
    if(after.stage==3)xcx_native_test_travel_tick(c,live.role);   /* test aid: also between sessions */
    if(after.stage==0) {
        /* The rebuild starts when this game's player is settled, or five seconds after the close: on the guest
           of run native-auto-v444-20261127-090434 the player was never "settled" again after the session (the
           readout above says why), and the rebuild is what puts that right. */
        if(!after.since)after.since=now?now:1;
        /* A world change that is under way (a fast travel or map jump begun just before the session ended)
           is left to finish: the game drops a travel asked for during a load, and the party records are
           read by the load. Once one was seen the wait is for the settled overworld, 40 s at most. */
        {XcxCoopAreaSnapshot area;
         if(!after.transition && xcx_coop_observe_area(MOD_MAIN_BASE,read_at,&area) && area.transition_active) {
             after.transition=1;rt_log("native session end: a world change is under way; the rebuild waits for it to finish");
         }}
        if(!gameplay(now) && now-after.since<(after.transition?40000u:5000u))goto done;
        uint64_t actor=resolve(word(field(MAIN(0x1df5960),0),0x20));
        Cpu saved=*c;
        (void)rt_call(c,MAIN(0x34c570),0);
        *c=saved;rt_fpcr_sync(c);
        rt_log("native session end: party records rebuilt from this game's own party list (original 0x34c570)");
        if(!xcx_native_fast_travel_here(c,actor,last_place_known?last_place:NULL)) {
            after.stage=3;after.checked=now;
            rt_log("native session end: no in-place travel (no actor and no remembered place); the party is rebuilt at the next world change");
            goto done;
        }
        after.stage=1;after.since=now;
    } else if(after.stage==1) {
        if(!gameplay(now)){after.stage=2;after.since=now;}
        else if(now-after.since>20000){after.stage=3;after.checked=now;rt_log("native session end: the in-place travel did not start within 20 s");}
    } else if(after.stage==3) {
        /* V444: ready for another session. The modules' static state is put back as it was before the first
           session (session_state.c) and the ordinary start runs again: the host listens, the guest calls.
           After the player's own "Disconnect" that waits until the launcher's control file no longer says so
           ("Connect again"). */
        if(now-after.checked<1000)goto done;
        after.checked=now;
        if(!xcx_session_state_saved()){after.stage=4;rt_log("native session end: this build cannot start another session in the same process");goto done;}
        if(online_disconnected()) {
            if(!after.waiting_logged){after.waiting_logged=1;rt_log("online: offline after the player's disconnect; another session starts when the launcher says to connect again");}
            goto done;
        }
        rt_log("native session end: the session modules are put back to their state before the first session; a new session can start");
        /* The host's table of this world's local placements is not session state: it is carried over
           (coop_native_enemies.c xcx_native_enemies_placements_take). */
        xcx_native_enemy_receive_release_kept(c);
        void *placements=xcx_native_enemies_placements_take();
        (void)xcx_session_state_restore();
        xcx_native_enemies_placements_put(placements);
        /* everything static in this file is now as it was just before the first initialization, busy held */
        goto done;
    } else if(after.stage==2 && gameplay(now)) {
        after.stage=3;
        uint64_t party=MAIN(0x1df58d0);
        rt_log("native session end: world rebuilt after %llu ms; party %08x/%08x %08x/%08x %08x/%08x %08x/%08x (character/Skell); single-player play continues",
            (unsigned long long)(now-after.since),word(party,0xc),word(party,0x10),word(party,0x20),word(party,0x24),
            word(party,0x34),word(party,0x38),word(party,0x48),word(party,0x4c));
    }
done:
    atomic_flag_clear_explicit(&busy,memory_order_release);
}
void rt_coop_native_session_tick(Cpu *c,uint64_t subject,unsigned kind) {
    if(!live.enabled || kind!=1 || live.quarantined)return;
    if(live.closed){if(online.enabled){
        /* online.state is still the ended session's link (it is put back with the modules' state): a join chosen
           now is answered by the next session's link, not this one */
        after_session(c,subject);
        /* until the world is rebuilt (stage 3), no new session can begin: a card chosen meanwhile is refused */
        xcx_coop_squad_progress(XCX_NATIVE_NET_IDLE,0,0,after.stage<3);}return;}
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return;
    if(!boundary(c,subject))goto done;
    uint64_t now=plat_now_ms(),tid=plat_thread_id();
    if(live.owner && (live.owner!=tid || live.tls!=c->tpidr || live.guest_thread!=(uint64_t)(uintptr_t)c->thread ||
       live.controller!=subject || field(field(field(MAIN(0x1e0cc48),0),0x78),0xcf8)!=live.controller_control)) {
        close_request("controller or execution owner changed; native ownership quarantined until exit");
        if(live.owner==tid) {xcx_native_session_transport_close(live.transport);live.transport=NULL;}
        live.quarantined=1;goto done;
    }
    if(!live.owner && !gameplay(now)){xcx_native_test_travel_tick(c,live.role);goto done;}   /* test aid: also before a session */
    Cpu saved=*c;
    if(!live.owner) {
        /* V444: the copy another session in this process starts from (session_state.c). */
        if(online.enabled && !xcx_session_state_saved() && xcx_session_state_save())
            rt_log("native session: %llu bytes of module state saved; another session can start in this process after this one",
                (unsigned long long)xcx_session_state_bytes());
        live.owner=tid;live.tls=c->tpidr;live.guest_thread=(uint64_t)(uintptr_t)c->thread;
        live.controller=subject;live.controller_control=field(field(field(MAIN(0x1e0cc48),0),0x78),0xcf8);
        live.begin_ms=now;
        if(rt_call(c,MAIN(0x1732d30),1,live.controller_control)!=live.controller_control) {
            close_request("controller pin failed");live.quarantined=1;goto restore;
        }
        live.transport=xcx_native_session_transport_initialize(live.role,live.token);
        /* Milestone 2 late join (relaxed): the host plays its world while it
           waits up to 30 minutes for a guest to join. */
        {const char *admission=cfg_get("XCX_NATIVE_ADMISSION");
         if(live.role==1 && admission && (!strcmp(admission,"relaxed")||!strcmp(admission,"passthrough")))
             xcx_native_session_transport_set_handshake_ms(live.transport,UINT64_C(1800000));}
        live.provider=xcx_local_create(1,tid,live.role,live.role==1?2:1);
        live.control=live.provider?xcx_local_control_create(live.provider,tid):NULL;
        if(!live.transport || !live.control || !xcx_local_backend_create(1,c,live.provider,live.control,&live.backend)) {
            close_request("backend initialization failed; resources retained until process exit");
            xcx_native_session_transport_close(live.transport);live.transport=NULL;live.quarantined=1;goto restore;
        }
        live.initialized=1;live.caller_pin=1;
        XcxLocalGsmPair context={0};
        if(!xcx_local_gsm_create(1,c,MAIN(0x1d81d78),live.role,live.role==1?2:1,send_service,NULL,&context)) {
            close_request("local messaging context initialization failed");
        } else {
            live.gsm_created=1;
            XcxLocalBackendPair transfer={context.object,context.control};
            if(!xcx_local_backend_install_context(c,&transfer)) {
                close_request("messaging owner transfer failed; owned context retained until exit");
            }
        }
        if(!xcx_local_backend_configure(c,send_packet,NULL,admit_packet,NULL))close_request("backend configuration failed");
        if(!xcx_local_backend_configure_dispatch(c,dispatch_packet,NULL))close_request("player dispatch bracket configuration failed");
        if(!xcx_local_backend_stage_start(c))close_request("staged local startup configuration failed");
        rt_log("native session: backend created at retained controller %llx; tid %llu",(unsigned long long)subject,(unsigned long long)tid);
    }
    if(live.close_ms && now-live.begin_ms>=live.close_ms)close_request("bounded test close requested");
    if(online.enabled && !live.closing && live.transport)online_control(now);
    /* The host's address the guest typed in the game (coop_squad_screen.c). online is put back with the modules'
       state after a session, so each new session's transport is given it again. */
    {char typed[32];uint32_t address=0;uint16_t port=0;
     if(online.enabled && !live.closing && live.transport && xcx_coop_squad_peer(&online.peer_generation,typed,sizeof typed) &&
        endpoint(typed,&address,&port,1))
         rt_log("online: the host's address from Play in Private Squad %s",
             xcx_native_session_transport_online_update(live.transport,NULL,address,port)?"applied":"not applied: a connection exists");
     memset(typed,0,sizeof typed);}
    if(online.enabled && !live.closing && live.transport && xcx_coop_squad_take_leave())
        close_request("the player left on the details screen");
    if(!live.closing && !xcx_native_session_transport_poll(live.transport))
        close_request(xcx_native_session_transport_last_failure(live.transport));
    if(online.enabled && live.transport)online_status(now);
    int join_slot_ready=!xcx_opening_connected() || (!live.closing && xcx_native_player_flow_exchange_slot(live.transport,live.role));
    if(!live.started && !live.closing && join_slot_ready && xcx_native_session_transport_ready(live.transport)) {
        live.started=1;
        int r=xcx_native_session_start_request(c,subject,live.role==1,live.control,live.backend.object,live.backend.control,live.role);
        rt_call(c,MOD_SDK_BASE+UINT64_C(0x5b7970),1,live.backend.control);live.caller_pin=0;
        if(r!=1)close_request("native start transaction failed");
        else if(!xcx_local_backend_connect(c))close_request("provider connect failed");
        else {live.connected=1;rt_log("native session: original %s start returned; local backend connected",live.role==1?"host":"join");}
    }
    int enemies_quiet,received_quiet;
    xcx_native_enemies_guest_joined(live.role==2 && live.announced && !live.closed);
    {XCX_COST_BEGIN;enemies_quiet=xcx_native_enemies_controller(c,live.controller,live.role,
        live.announced && !live.closing && gameplay(now),live.closing);XCX_COST_END(XCX_COST_ENEMIES);}
    {XCX_COST_BEGIN;received_quiet=xcx_native_enemy_receive_controller(c,live.controller,live.role,
        live.announced && !live.closing && gameplay(now),live.closing);XCX_COST_END(XCX_COST_RECEIVE);}
    enemies_quiet=enemies_quiet && received_quiet;
    /* Dependent native enemies must release their ownership while the player
       and world context are still retained. Disabled mode is already quiet. */
    int players_quiet;
    /* V284 (coop_native_presence.h): a player who has settled in the interior tells the other game. */
    xcx_native_players_interior(live.announced && !live.closing && settled_area(now)==XCX_COOP_AREA_OBSERVED_INTERIOR);
    {XCX_COST_BEGIN;players_quiet=xcx_native_players_controller(c,live.controller,live.role,
        live.announced && !live.closing && gameplay(now),live.closing && enemies_quiet);XCX_COST_END(XCX_COST_PLAYERS);}
    players_quiet=players_quiet && enemies_quiet;
    if(live.closing){xcx_native_test_travel_tick(c,live.role);if(xcx_native_test_close_stuck())players_quiet=0;}   /* test aid */
    if(live.announced)xcx_native_world_observe_tick(c,live.controller,live.role);
    if(live.announced && !live.closing){xcx_native_battle_probe(live.role);
        xcx_native_ai_watch(live.role,live.role==1?xcx_native_enemies_nearest_handle():xcx_native_enemy_receive_nearest_handle());}
    if(live.announced && !live.closing)xcx_native_world_follow_tick(c,live.transport,live.role,settled_area(now));
    uint64_t xcx_cost_drains=plat_now_ns();
    /* V273: with native_action_sender = original the pool is published by
       the original itself (coop_native_action_sender.c, at the entry of the
       original's discard, later in this same controller update); the three
       drains, which select, re-frame and consume the batches, do not run. */
    xcx_native_action_sender_live(live.announced && !live.closing,live.role);
    if(!xcx_native_action_sender_original()) {
    if(live.announced && !live.closing && rt_native_combat_drain(c,live.controller)<0)
        close_request("native combat queue consumer changed unexpectedly");
    if(live.announced && !live.closing && rt_native_action_drain(c,live.controller)<0)
        close_request("native action queue handoff changed unexpectedly");
    if(live.announced && !live.closing && rt_native_enemy_damage_drain(c,live.controller)<0)
        close_request("native enemy damage queue handoff changed unexpectedly");
    }
    xcx_native_cost_ns[XCX_COST_DRAINS]+=plat_now_ns()-xcx_cost_drains;
    int service_quiet=!live.gsm_created && players_quiet;
    if(live.closing && players_quiet && live.gsm_created)service_quiet=xcx_local_gsm_close(c)==1;
    /* V443. The modules were quiet when the close was handed to the original. What they report afterwards is
       about the session object that is now gone (run native-auto-v442-20261127-085235, host: "native enemy:
       quarantined: world or native session owner changed" after the detach, and the close then waited for
       them for the rest of the process), so the first quiet answer stands. */
    if(live.closing && service_quiet)closing_state.quiet=1;
    if(live.closing && closing_state.quiet)service_quiet=1;
    /* A close that is not quiet CLOSE_WATCHDOG_MS after it began does not wait for ever: the original session
       is closed without the modules (the controller's own close, main+0x4dd2ec, through start_close). The end
       is then the one below for a session the original ended first: the transport is closed, what the modules
       still hold stays allocated until the process ends, and after_session rebuilds party and world. Before
       this a module that could not let go (a remote player whose slot release was refused, an enemy slot in a
       changed world) held the close for the rest of the process. */
    if(live.closing && !live.closed && !service_quiet && !closing_state.forced && closing_state.started &&
       now>closing_state.started && now-closing_state.started>=CLOSE_WATCHDOG_MS) {   /* started may be later than this tick's now */
        closing_state.forced=1;
        rt_log("native session: the close is not finished after %u s (enemies quiet %d, received quiet %d, players quiet %d); the original session is closed without them",
            (unsigned)(CLOSE_WATCHDOG_MS/1000),enemies_quiet,received_quiet,players_quiet);
        if(live.control)(void)xcx_local_control_request_close(live.control);
        if(live.started)(void)xcx_native_session_start_close(c);
    }
    if(live.closing && service_quiet) {
        if(live.control)(void)xcx_local_control_request_close(live.control);
        if(live.started)(void)xcx_native_session_start_close(c);
    }
    if(live.control)(void)xcx_local_control_service(live.control,tid);
    if(live.initialized) {
        (void)xcx_local_backend_pump(c,plat_now_ms());
        if(live.gsm_created && !live.closing)(void)xcx_local_gsm_pump(c,live.controller,plat_now_ms());
        XcxLocalBackendStatus startup={0};
        (void)xcx_local_backend_status(&startup);
        if(!live.closing && startup.control.provider.state==2 && startup.control.operation==1 &&
           !startup.control.provider.peer_admitted && peer_listener_ready()) {
            if(xcx_local_backend_admit_peer(c)!=1)close_request("native peer admission failed");
            else rt_log("native session: original roster listeners installed; admitting configured peer once");
            (void)xcx_local_backend_pump(c,plat_now_ms());
            (void)xcx_local_backend_status(&startup);
        }
        XcxNativeSessionPacket p;
        /* Reuse the transport's bounded FIFO until native PEER has created its
           children. Packets older than XCX_NATIVE_SESSION_MAX_AGE_MS are
           dropped (V180: was a 250 ms fatal expiry); no restamp, second queue
           or callback retry. GSM callbacks continue local pumping. */
        for(unsigned i=0;i<8 && live.connected && !live.closing && startup.control.provider.peer_published;i++) {
            int got=xcx_native_session_transport_recv(live.transport,&p);if(got<=0)break;
            if(p.service) {
                if(!live.gsm_created || xcx_local_gsm_receive(c,p.peer_id,p.sequence,p.source_ms,plat_now_ms(),p.bytes,p.size)!=1)
                    close_request("local messaging delivery refused");
            } else {
                unsigned char roster[XCX_NATIVE_SESSION_PACKET_CAPACITY];size_t roster_size=0;
                int projected=xcx_native_player_flow_receive_roster(p.peer_id,p.bytes,p.size,
                    roster,sizeof roster,&roster_size);
                (void)xcx_local_backend_receive(c,p.peer_id,p.sequence,p.source_ms,plat_now_ms(),
                    projected?roster:p.bytes,projected?roster_size:p.size);
            }
            (void)xcx_local_backend_pump(c,plat_now_ms());
            if(live.gsm_created && !live.closing)(void)xcx_local_gsm_pump(c,live.controller,plat_now_ms());
        }
        (void)xcx_local_backend_pump(c,plat_now_ms());
    }
    if(live.control)(void)xcx_local_control_service(live.control,tid);
    XcxNativeSessionStatus s={0};XcxLocalBackendStatus b={0};XcxLocalGsmStatus gsm={0};
    (void)xcx_native_session_start_status(c,&s);(void)xcx_local_backend_status(&b);
    if(live.gsm_created)(void)xcx_local_gsm_status(&gsm);
    if(online.enabled)xcx_coop_squad_progress(online.state,s.participant_count,!live.closing,0);
    if(s.faulted || b.faulted || gsm.faulted) {
        if(!live.closing)rt_log("native session: fault owners start %u backend %u messaging %u",
                               s.faulted,b.faulted,gsm.faulted);
        close_request("native, messaging, or backend uncertainty");
    }
    if(live.started && s.constructed && !s.attached && !live.closing)
        close_request("original controller detached the session; no retry");
    uint32_t gsm_state=gsm.bound && !gsm.retired?word(gsm.subscriber,0x140):0;
    uint8_t gsm_work=1;
    if(gsm.bound && !gsm.retired)(void)read_at(gsm.subscriber+0x40,&gsm_work,1);
    int gsm_drained=gsm.bound && !gsm_work && !field(gsm.subscriber,0x78) && !field(gsm.subscriber,0xb8);
    uint8_t clock=0;uint64_t companion=s.native_owners_released?0:field(s.session,0x88);
    if(companion)(void)read_at(companion+0x31,&clock,1);
    uint64_t status_key=s.attached | (uint64_t)s.ready<<1 | (uint64_t)clock<<2 |
        (uint64_t)b.control.provider.state<<8 | (uint64_t)b.control.operation<<12 |
        (uint64_t)s.participant_count<<16 | (uint64_t)s.participant_slot<<32;
    if(now-live.last_log>=2000 || status_key!=live.last_status) {
        live.last_status=status_key;
        live.last_log=now;
        XcxNativeSessionTransportStats transport={0};
        (void)xcx_native_session_transport_stats(live.transport,&transport);
        rt_log("native session: role %u attached %u ready %u clock %u participants %u slot %u world-pending %u controller-pending %u native-session %llx callbacks %llu packets %llu rejected %llu closing %u",
            live.role,s.attached,s.ready,clock,s.participant_count,s.participant_slot,s.world_pending,s.controller_pending,
            (unsigned long long)s.session,(unsigned long long)b.callbacks,(unsigned long long)b.packets,
            (unsigned long long)b.rejected,live.closing);
        rt_log("native session transport: ready %u sent %llu received %llu held %llu rejected %llu dropped %llu (last Winsock error %d) failure %u",
            transport.ready,(unsigned long long)transport.sent,(unsigned long long)transport.received,
            (unsigned long long)transport.blocked_events,(unsigned long long)transport.rejected,
            (unsigned long long)transport.dropped,transport.socket_error,transport.failed);
        {   uint64_t out=carrier_refusals.count[1][0]+carrier_refusals.count[1][1],
                in=carrier_refusals.count[0][0]+carrier_refusals.count[0][1];
            if((out!=carrier_refusals.logged[1] || in!=carrier_refusals.logged[0]) && carrier_refusals.reports<60) {
                carrier_refusals.reports++;carrier_refusals.logged[1]=out;carrier_refusals.logged[0]=in;
                unsigned value=0,expected=0;const char *roster=xcx_native_session_roster_reason(&value,&expected);
                const unsigned char *o=carrier_refusals.head[1],*i=carrier_refusals.head[0];
                rt_log("native session: carriers refused so far: outbound %llu (player gate %llu, roster-only %llu; last %u bytes by %s: property acks %u, roster acks %u, fragments %u, property records %u), inbound %llu (player gate %llu, roster-only %llu; last %u bytes by %s: property acks %u, roster acks %u, fragments %u, property records %u); latest reasons: player gate %s, roster %s value %u expected %u",
                    (unsigned long long)out,(unsigned long long)carrier_refusals.count[1][0],(unsigned long long)carrier_refusals.count[1][1],
                    carrier_refusals.size[1],carrier_refusals.roster_only[1]?"roster-only":"player gate",o[0],o[1],o[2],o[3],
                    (unsigned long long)in,(unsigned long long)carrier_refusals.count[0][0],(unsigned long long)carrier_refusals.count[0][1],
                    carrier_refusals.size[0],carrier_refusals.roster_only[0]?"roster-only":"player gate",i[0],i[1],i[2],i[3],
                    xcx_native_player_flow_refusal()?xcx_native_player_flow_refusal():"-",roster?roster:"-",value,expected);
            }
        }
        {   static uint64_t logged_blocked;static unsigned blocked_reports;
            if(transport.blocked_events!=logged_blocked && blocked_reports<40){
                blocked_reports++;logged_blocked=transport.blocked_events;
                static const char digits[]="0123456789abcdef";char hex[2*sizeof transport.blocked_head+1];
                size_t n=transport.blocked_size<sizeof transport.blocked_head?transport.blocked_size:sizeof transport.blocked_head;
                for(size_t i=0;i<n;i++){hex[2*i]=digits[transport.blocked_head[i]>>4];hex[2*i+1]=digits[transport.blocked_head[i]&15];}
                hex[2*n]=0;
                rt_log("native session transport: blocked outbound native packet (%llu so far) size %llu head %s",
                    (unsigned long long)transport.blocked_events,(unsigned long long)transport.blocked_size,hex);
            }
        }
        {   static unsigned logged_sent,logged_received;
            if(transport.event_ids_sent!=logged_sent || transport.event_ids_received!=logged_received) {
                char text[400];int n=snprintf(text,sizeof text,"sent");
                for(unsigned i=0;i<transport.event_ids_sent && n>0 && (size_t)n<sizeof text;i++)
                    n+=snprintf(text+n,sizeof text-(size_t)n," %03x",transport.events_sent[i]);
                if(n>0 && (size_t)n<sizeof text)n+=snprintf(text+n,sizeof text-(size_t)n,"; received");
                for(unsigned i=0;i<transport.event_ids_received && n>0 && (size_t)n<sizeof text;i++)
                    n+=snprintf(text+n,sizeof text-(size_t)n," %03x",transport.events_received[i]);
                rt_log("native session transport: passthrough original events %s",text);
                logged_sent=transport.event_ids_sent;logged_received=transport.event_ids_received;
            }
        }
        {static uint64_t cost_last[XCX_COST_COUNT];uint64_t d[XCX_COST_COUNT];
         for(unsigned i=0;i<XCX_COST_COUNT;i++){d[i]=xcx_native_cost_ns[i]-cost_last[i];cost_last[i]=xcx_native_cost_ns[i];}
         rt_log("native cost: ms since last report: enemies %llu receive %llu players %llu drains %llu actor-enemy %llu actor-players %llu flow-packet %llu flow-receive %llu flow-dispatch %llu",
             (unsigned long long)(d[0]/1000000),(unsigned long long)(d[1]/1000000),(unsigned long long)(d[2]/1000000),(unsigned long long)(d[3]/1000000),
             (unsigned long long)(d[4]/1000000),(unsigned long long)(d[5]/1000000),(unsigned long long)(d[6]/1000000),(unsigned long long)(d[7]/1000000),
             (unsigned long long)(d[8]/1000000));}
        rt_log("native session lifecycle: provider %u operation %u close-mailbox %u task-done %u controller-session %llx admitted %u published %u",
            b.control.provider.state,b.control.operation,b.control.close_requested,s.session_task_done,
            (unsigned long long)field(live.controller,0x18),b.control.provider.peer_admitted,b.control.provider.peer_published);
        rt_log("native session messaging: state %u bound %u published %llu received %llu acknowledged %llu pending %u incoming %u closed %u quiescent %u",
            gsm_state,gsm.bound,(unsigned long long)gsm.published,(unsigned long long)gsm.received,
            (unsigned long long)gsm.acknowledged,gsm.pending,gsm.incoming,gsm.closed,gsm.quiescent);
    }
    int roster=roster_ready(live.controller,live.role,&s);
    if(!live.announced && !live.closing && s.attached && s.ready && clock && roster &&
       gsm_drained && gsm_state==2 && !gsm.closed && !gsm.faulted && !gsm.pending && !gsm.incoming && !s.controller_pending && !s.world_pending) {
        live.announced=1;rt_log("native session: TWO-PEER INITIALIZATION COMPLETE; role %u; gameplay remains active",live.role);
    }
    if(live.closing && live.caller_pin) {
        rt_call(c,MOD_SDK_BASE+UINT64_C(0x5b7970),1,live.backend.control);live.caller_pin=0;
    }
    if(live.closing) {   /* V442 readout: what the end of the close waits for */
        static int logged=-1;int key=enemies_quiet|received_quiet<<1|players_quiet<<2|service_quiet<<3|(int)s.attempted<<4|(int)s.native_owners_released<<5;
        if(key!=logged){logged=key;rt_log("native session close: enemies quiet %d received quiet %d players quiet %d service quiet %d start attempted %u native owners released %u",
            enemies_quiet,received_quiet,players_quiet,service_quiet,s.attempted,s.native_owners_released);}
    }
    /* V443. The original can end the session before our modules are quiet (same run, guest: its peer fault
       writer 0xbeb650 and "first native close ... requested=0" 150 ms after the disconnect, then "native
       players: quarantined" while the companion's respawn was queued). The session is then gone on the native
       side whatever our modules still hold; ten seconds after it is detached and its task is done, the close
       is finished without the orderly retirement: the references our modules kept stay allocated until the
       process ends, and the party and the world are rebuilt by the original (after_session). After the
       watchdog above closed the session nothing more is expected of the modules, and two seconds are enough. */
    static uint64_t detached_ms;
    if(live.closing && live.started && s.attempted && !s.attached && s.session_task_done && !field(live.controller,0x18)) {
        if(!detached_ms)detached_ms=now?now:1;
    } else detached_ms=0;
    if(live.closing && !live.closed && detached_ms && now-detached_ms>=(closing_state.forced?2000u:10000u) &&
       !(service_quiet && s.native_owners_released)) {
        if(live.caller_pin){rt_call(c,MOD_SDK_BASE+UINT64_C(0x5b7970),1,live.backend.control);live.caller_pin=0;}
        xcx_native_session_transport_close(live.transport);live.transport=NULL;live.closed=1;xcx_native_enemies_guest_joined(0);
        rt_log("native session: the original session ended before every module was quiet (enemies %d received %d players %d service %d); transport closed, what the modules still hold is kept until the process ends",
            enemies_quiet,received_quiet,players_quiet,service_quiet);
        goto restore;
    }
    if(live.closing && service_quiet && (!live.started || !s.attempted || xcx_native_session_start_retire(c)==1) && xcx_local_backend_retire(c,1)==1) {
        if(live.gsm_created) {
            int native_gsm_released=!field(live.controller,0x28) && !field(live.controller,0x30);
            int retired=xcx_local_gsm_retire(c,native_gsm_released);
            rt_log("native session: messaging quiescent; retired %u; remaining native GSM owners preserved",retired==1);
        }
        (void)xcx_local_control_release(live.control);live.control=NULL;
        rt_call(c,MOD_SDK_BASE+UINT64_C(0x5b7970),1,live.controller_control);
        xcx_native_session_transport_close(live.transport);live.transport=NULL;live.closed=1;xcx_native_enemies_guest_joined(0);
        rt_log("native session: native owners retired and local transport closed");
    }
restore:
    *c=saved;rt_fpcr_sync(c);
done:
    atomic_flag_clear_explicit(&busy,memory_order_release);
}
