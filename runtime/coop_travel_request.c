/* Request fast travel (docs/coop.md, "Request fast travel").

   A player who picks Fast Travel on the map is asked by the game's own window whether to travel alone or to ask the
   party (coop_travel_request_ui.c). Alone is the solo fast travel. Ask the party:
   - on the host, the original fast travel runs and is sent to the guest, who repeats it
     (coop_native_fast_travel.c xcx_native_fast_travel_party_next);
   - on the guest, nothing travels yet: a request goes to the host, whose game asks its player with the game's own
     Yes/No window. Yes: the host makes the original fast travel to that destination as a party travel, and the
     guest repeats it as above. No, B, no answer within ANSWER_MS, or a Yes the game refuses at that moment (the
     host in a battle or on a screen such as Battle Spoils): no one travels, and the guest gets a notice that says
     which.

   Both games keep their latest trip state in the session link's TRIP message (40 bytes, repeated with every
   heartbeat, coop_native_session_transport.h): byte 0 the kind (ASK from the guest, ANSWER from the host,
   WITHDRAW from a guest that stopped waiting), byte 1 the answer (YES, NO, NOT_NOW or NO_ANSWER), bytes 2-3 the request's sequence,
   bytes 4-5 the destination (the id the map's fast travel hands to the original warp main+0x128bc0), bytes 8-39
   the asking player's name (empty when it is not plain ASCII). The host's question names that player and the place
   (coop_travel_request_ui.c xcx_coop_travel_ui_place_name), or says "Your partner" and leaves the place out. The host
   answers each sequence once; the guest's first sequence comes from the clock so a guest that joins again does
   not repeat a number the host already answered. */
#include "coop_travel_request.h"
#include "coop_travel_request_ui.h"
#include "coop_native_fast_travel.h"
#include "host.h"
#include "platform/platform.h"
#include <stdio.h>
#include <string.h>

/* The answer byte: Yes; No; Yes, but the game refused the travel then (a screen such as Battle Spoils open, or a
   battle); or no answer in time. */
enum { ASK=1, ANSWER=2, WITHDRAW=3, YES=1, NO=2, NOT_NOW=3, NO_ANSWER=4, NAME_AT=8, NAME_BYTES=XCX_NATIVE_TRIP_BYTES-NAME_AT };
enum { ANSWER_MS=20000, WAIT_MS=25000 };   /* the host's window stays this long; the guest waits a little more */

static void trip_put(unsigned char b[XCX_NATIVE_TRIP_BYTES],unsigned kind,unsigned answer,uint16_t sequence,uint16_t destination) {
    memset(b,0,XCX_NATIVE_TRIP_BYTES);
    b[0]=(unsigned char)kind;b[1]=(unsigned char)answer;
    b[2]=(unsigned char)sequence;b[3]=(unsigned char)(sequence>>8);
    b[4]=(unsigned char)destination;b[5]=(unsigned char)(destination>>8);
    if(kind==ASK)(void)xcx_coop_travel_ui_own_name((char *)b+NAME_AT,NAME_BYTES);
}
static uint16_t u16(const unsigned char *b){return (uint16_t)(b[0]|b[1]<<8);}

/* One notice waiting for the toast (an earlier one of ours may still be showing). */
static char toast_waiting[XCX_TRAVEL_UI_TOAST_MAX+1];
static void notice(const char *text){snprintf(toast_waiting,sizeof toast_waiting,"%s",text);}
static void notice_tick(Cpu *c){if(toast_waiting[0] && xcx_coop_travel_ui_toast(c,toast_waiting))toast_waiting[0]=0;}

/* Guest */
static struct { uint16_t sequence,destination; uint64_t since; int waiting; } asked;
/* Host */
static struct { uint16_t sequence,destination; uint64_t since; int open; uint16_t answered; } incoming;

/* The host's party fast travel to `destination`: the original travel, sent to the guest. 1 when it began. */
static int host_party_travel(Cpu *c,uint16_t destination) {
    xcx_native_fast_travel_party_next();
    if(xcx_coop_travel_ui_travel(c,destination))return 1;
    xcx_native_fast_travel_party_cancel();
    return 0;
}

static void choice_tick(Cpu *c,XcxNativeSessionTransport *t,unsigned role) {
    unsigned destination=0;
    if(!xcx_coop_travel_ui_party_choice(&destination))return;
    if(role==1) {
        if(host_party_travel(c,(uint16_t)destination))
            rt_log("travel request: host chose a party fast travel to destination %u; the guest follows",destination);
        else {
            notice("Fast travel is not available right now.");
            rt_log("travel request: host chose a party fast travel to destination %u, but the game refused it",destination);
        }
        return;
    }
    if(asked.waiting) {
        notice("A fast travel request is already waiting.");
        return;
    }
    if(!asked.sequence)asked.sequence=(uint16_t)plat_now_ms();
    asked.sequence=(uint16_t)(asked.sequence+1);if(!asked.sequence)asked.sequence=1;
    asked.destination=(uint16_t)destination;asked.since=plat_now_ms();asked.waiting=1;
    unsigned char b[XCX_NATIVE_TRIP_BYTES];trip_put(b,ASK,0,asked.sequence,asked.destination);
    (void)xcx_native_session_transport_set_trip(t,b);
    notice("Fast travel request sent to the host.");
    rt_log("travel request: guest asks the host for a party fast travel to destination %u (request %u)",destination,asked.sequence);
}

static void guest_tick(XcxNativeSessionTransport *t) {
    if(!asked.waiting)return;
    unsigned char r[XCX_NATIVE_TRIP_BYTES];
    if(xcx_native_session_transport_remote_trip(t,r) && r[0]==ANSWER && u16(r+2)==asked.sequence) {
        asked.waiting=0;
        if(r[1]==YES)rt_log("travel request: the host agreed to request %u; the party travels with the host",asked.sequence);
        else {
            notice(r[1]==NOT_NOW?"The host can't fast travel right now.":
                   r[1]==NO_ANSWER?"The host didn't answer the fast travel request.":"The host declined the fast travel.");
            rt_log("travel request: the host declined request %u (answer %u)",asked.sequence,(unsigned)r[1]);
        }
        (void)xcx_native_session_transport_set_trip(t,NULL);
        return;
    }
    if(plat_now_ms()-asked.since<WAIT_MS)return;
    asked.waiting=0;
    unsigned char b[XCX_NATIVE_TRIP_BYTES];trip_put(b,WITHDRAW,0,asked.sequence,asked.destination);
    (void)xcx_native_session_transport_set_trip(t,b);
    notice("No answer from the host.");
    rt_log("travel request: no answer to request %u within %u ms; withdrawn",asked.sequence,(unsigned)WAIT_MS);
}

static void host_answer(XcxNativeSessionTransport *t,unsigned answer) {
    unsigned char b[XCX_NATIVE_TRIP_BYTES];trip_put(b,ANSWER,answer,incoming.sequence,incoming.destination);
    (void)xcx_native_session_transport_set_trip(t,b);
    incoming.answered=incoming.sequence;incoming.open=0;
}
static void host_tick(Cpu *c,XcxNativeSessionTransport *t) {
    unsigned char r[XCX_NATIVE_TRIP_BYTES];
    int known=xcx_native_session_transport_remote_trip(t,r);
    uint16_t sequence=known?u16(r+2):0;
    if(incoming.open) {
        if(known && r[0]==WITHDRAW && sequence==incoming.sequence) {
            xcx_coop_travel_ui_withdraw(c);
            incoming.open=0;incoming.answered=sequence;
            notice("The fast travel request was withdrawn.");
            rt_log("travel request: the guest withdrew request %u",sequence);
            return;
        }
        int answer=xcx_coop_travel_ui_answer(c);
        if(answer==XCX_TRAVEL_UI_OPEN) {
            if(plat_now_ms()-incoming.since<ANSWER_MS)return;
            xcx_coop_travel_ui_withdraw(c);
            host_answer(t,NO_ANSWER);
            rt_log("travel request: request %u not answered within %u ms; declined",incoming.sequence,(unsigned)ANSWER_MS);
            return;
        }
        if(answer==XCX_TRAVEL_UI_FIRST) {
            if(host_party_travel(c,incoming.destination)) {
                host_answer(t,YES);
                rt_log("travel request: host agreed to request %u; party fast travel to destination %u",incoming.sequence,incoming.destination);
            } else {
                host_answer(t,NOT_NOW);
                notice("Fast travel is not available right now.");
                rt_log("travel request: host agreed to request %u, but the game refused the fast travel now; declined",incoming.sequence);
            }
            return;
        }
        host_answer(t,NO);   /* No, B, or the window went away without an answer */
        rt_log("travel request: host declined request %u (window answer %d)",incoming.sequence,answer);
        return;
    }
    if(!known || r[0]!=ASK || !sequence || sequence==incoming.answered)return;
    char who[NAME_BYTES+1]={0},place[64],text[XCX_TRAVEL_UI_TEXT_MAX+1];
    memcpy(who,r+NAME_AT,NAME_BYTES);
    for(unsigned i=0;who[i];i++)if(who[i]<32 || who[i]>126){who[0]=0;break;}
    if(!who[0])snprintf(who,sizeof who,"Your partner");
    if(xcx_coop_travel_ui_place_name(c,u16(r+4),place,sizeof place))
        snprintf(text,sizeof text,"%s asks to fast travel the party to %s.\nTravel together?",who,place);
    else snprintf(text,sizeof text,"%s asks to fast travel the party.\nTravel together?",who);
    if(!xcx_coop_travel_ui_ask(c,text,"Yes","No"))return;   /* busy: next tick */
    incoming.sequence=sequence;incoming.destination=u16(r+4);incoming.since=plat_now_ms();incoming.open=1;
    rt_log("travel request: guest request %u for destination %u; asking the host's player",sequence,incoming.destination);
}

void xcx_travel_request_tick(Cpu *c,XcxNativeSessionTransport *t,unsigned role) {
    if(!c || !t || (role!=1 && role!=2))return;
    choice_tick(c,t,role);
    if(role==1)host_tick(c,t);
    else guest_tick(t);
    notice_tick(c);
}
