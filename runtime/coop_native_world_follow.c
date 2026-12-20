#include "coop_native_field_gimmick.h"
#include "coop_native_own_party.h"
#include "coop_native_world_follow.h"
#include "coop_native_fast_travel.h"
#include "coop_native_skell.h"
#include "coop_native_environment.h"
#include "coop_native_quest_placement.h"
#include "coop_map_markers.h"
#include "coop_travel_request.h"
#include "coop_travel_request_ui.h"
#include "coop_native_session_transport.h"
#include "coop_native_players.h"
#include "coop_native_player_flow.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <string.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))

XcxWorldFollowDecision xcx_native_world_follow_decide(XcxNativeWorldFollow *f,uint32_t host_generation,
    unsigned local_rebinds,int local_resetting,uint64_t local_reset_ms,uint64_t now_ms) {
    if(!f)return XCX_WORLD_FOLLOW_NONE;
    if(!f->start_ms)f->start_ms=now_ms?now_ms:1;
    /* A generation already present shortly after the session started is the
       host's history (resets before this guest joined), not a reset to follow. */
    if(now_ms-f->start_ms<XCX_WORLD_FOLLOW_ARM_MS) {
        if(host_generation>f->handled)f->handled=host_generation;
        return XCX_WORLD_FOLLOW_NONE;
    }
    if(host_generation<=f->handled && !f->pending)return XCX_WORLD_FOLLOW_NONE;
    if(host_generation>f->pending) {
        if(!f->pending){f->notice_ms=now_ms;f->rebinds_at_notice=local_rebinds;}
        f->pending=host_generation;
    }
    /* Party wipe: this guest's own world reset began, completed, or was
       noticed shortly before the host's announcement. */
    if(local_resetting || local_rebinds!=f->rebinds_at_notice ||
       (local_reset_ms && local_reset_ms+XCX_WORLD_FOLLOW_RECENT_MS>=f->notice_ms)) {
        f->handled=f->pending;f->pending=0;f->skipped++;
        return XCX_WORLD_FOLLOW_ALREADY;
    }
    if(now_ms-f->notice_ms<XCX_WORLD_FOLLOW_GRACE_MS)return XCX_WORLD_FOLLOW_WAIT;
    f->handled=f->pending;f->pending=0;f->requests++;
    return XCX_WORLD_FOLLOW_REQUEST;
}

static XcxNativeWorldFollow follow;
static uint32_t announced;
static int spectator(void) {
    const char *opt=cfg_get("XCX_NATIVE_WORLD_SPECTATOR");
    return opt && !strcmp(opt,"1");
}
static int enabled(void) {
    const char *opt=cfg_get("XCX_NATIVE_WORLD_FOLLOW"),*mode=cfg_get("XCX_NATIVE_ADMISSION");
    return opt && !strcmp(opt,"1") && mode && (!strcmp(mode,"relaxed")||!strcmp(mode,"passthrough"));
}
/* The original game-over handler calls 1231e0 with x0 pointing at a u32
   request word; 0 requests the full reset (world+0x10 bit 7) that ecaf0 then
   consumes. 1231e0 reads the word at entry, after saving registers in its
   0x80-byte frame, so a word 0x200 below the caller's stack pointer is read
   before anything can overwrite it. */
void xcx_native_world_request_reset(Cpu *c) {
    uint64_t word=(c->sp-0x200)&~UINT64_C(15);
    if(!plat_mem_readable(word,4)){rt_log("native world follow: request word not mapped; no reset requested");return;}
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    ST32(word,0);
    (void)rt_call(c,MAIN(0x1231e0),1,word);
    *c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
}
/* Spectator countdown (V105). The native downed/game-over state machine
   (f_7000094980, run every frame from the field update 676a4) works on the
   object G = *(MAIN+0x1f91e30): u32 state at G+0x8 (jump table at
   MAIN+0x17ed793: 0 start, 1 other, 2 init timers -> 3, 3 downed waiting,
   4 game-over sequence 94e64 -> scripted warp 128bc0 -> continue transition
   12d030 -> queued world reset 1231e0), float G+0x10 a first-phase delay and
   float G+0xc the main countdown; in state 3 the countdown is decremented by
   the frame time and, at <= 0, the state becomes 4. The HUD gauge
   (MAIN+0x1f7ac34) is computed from G+0xc (92e940). On the guest, while its
   own HP is 0, the host's avatar is alive and G is in state 3, G+0xc is kept
   at its value from when the hold began (at least 3 s): the 3 -> 4 transition
   is deferred and the original downed state, gauge and Help Up stay intact.
   Help Up (guest HP rises) or the host going down too ends the hold and the
   original transitions run. G's state and timers are logged every 2 s while
   the local player is down, on both games. */
#define GAMEOVER_SLOT MAIN(0x1f91e30)
static int countdown_held;
static float countdown_value;
static uint64_t countdown_log_ms,countdown_since_ms;
static void countdown_tick(unsigned role,uint32_t host_generation) {
    int32_t local_hp=-1,remote_hp=-1;
    int local_known=xcx_native_players_local_hp(&local_hp);
    int remote_known=xcx_native_player_flow_remote_hp(&remote_hp);
    uint64_t g=0;uint32_t state=UINT32_MAX;float timer=-1,pre=-1;
    int readable=plat_mem_read(GAMEOVER_SLOT,&g,8) && g>=0x10000 && !(g&3) && plat_mem_readable(g,0x18) &&
        plat_mem_read(g+0x8,&state,4) && plat_mem_read(g+0xc,&timer,4) && plat_mem_read(g+0x10,&pre,4);
    uint64_t now=plat_now_ms();
    int downed=local_known && local_hp==0;
    if(downed && now-countdown_log_ms>=2000) {
        countdown_log_ms=now;
        rt_log("native world follow: downed - game-over state %u countdown %.3f delay %.3f local hp %d teammate hp %d%s",
            readable?state:UINT32_MAX,timer,pre,local_hp,remote_known?remote_hp:-1,countdown_held?" (held)":"");
    }
    /* A host world reset (death, wipe or fast travel) that this guest has not
       followed yet ends the hold for good: world follow then brings the guest
       along (V105 manual: the respawned host's HP re-engaged the hold in the
       old world). */
    int host_moved=host_generation>follow.handled || follow.pending;
    int hold=spectator() && role==2 && downed && remote_known && remote_hp>0 && !host_moved && readable && state==3 && timer>0.0f;
    if(hold && !countdown_held) {
        countdown_held=1;countdown_value=timer<3.0f?3.0f:timer;countdown_since_ms=now;
        rt_log("native world follow: spectator - guest down with the host alive; game-over countdown held at %.3f (state 3 kept)",
            countdown_value);
    } else if(!hold && countdown_held) {
        countdown_held=0;
        rt_log("native world follow: spectator - countdown released after %llu ms (%s)",(unsigned long long)(now-countdown_since_ms),
            !downed?"guest revived or respawned":host_moved?"host world reset; following":!remote_known||remote_hp<=0?"host down too":
            state!=3?"game-over state left 3 natively":"state changed");
    }
    if(countdown_held && readable && state==3){uint32_t bits;memcpy(&bits,&countdown_value,4);ST32(g+0xc,bits);}
}
void xcx_native_world_follow_tick(Cpu *c,XcxNativeSessionTransport *t,unsigned role,unsigned area_class) {
    if(!c || !t || !enabled())return;
    int gameplay=area_class==XCX_COOP_AREA_OBSERVED_OVERWORLD;
    countdown_tick(role,role==2?xcx_native_session_transport_remote_world(t):0);
    unsigned rebinds=0;int resetting=0;uint64_t reset_ms=0;
    xcx_native_players_world_state(&rebinds,&resetting,&reset_ms);
    xcx_native_fast_travel_tick(c,t,role,area_class);
    {   /* V261: the riding state each game reports about its own player, read
           only while that player is settled (not in the middle of a world
           reset, where the party entry is being rebuilt). */
        unsigned char entry[0x17];int riding=0;
        if(area_class && plat_mem_read(MAIN(0x1df58d0),entry,sizeof entry) && entry[0x15]==1 && entry[0x16]<=1)
            (void)xcx_native_session_transport_set_riding(t,!entry[0x16]);
        if(xcx_native_session_transport_remote_riding(t,&riding))xcx_native_skell_teammate_riding(riding);
        {   /* V332: the same for the members of party slots 1 to 3 (the host's followers). */
            unsigned char party[0x5c];unsigned mask=0,theirs=0;
            if(area_class && plat_mem_read(MAIN(0x1df58d0),party,sizeof party)) {
                for(unsigned i=1;i<4;i++) {
                    const unsigned char *e=party+0xc+0x14*i;uint32_t skell;memcpy(&skell,e+4,4);
                    /* V334 (V333 readout: the mask stayed empty while both followers rode,
                       selector 0 in the party table): a follower's entry does not carry the
                       byte +9 = 1 the local player's does; a member, its Skell and selector 0. */
                    uint32_t member;memcpy(&member,e,4);
                    if(member && skell && e[0xa]==0)mask|=1u<<i;
                }
                (void)xcx_native_session_transport_set_riding_slots(t,mask);
            }
            if(xcx_native_session_transport_remote_riding_slots(t,&theirs))xcx_native_skell_teammate_riding_slots(theirs);
        }
    }
    xcx_native_environment_tick(c,t,role,area_class);
    {   /* Each game tells the other which map its player is on, so the map screen draws the other player's marker
           only on the map they are on (coop_map_markers.c xcx_coop_map_markers_map). Not while between areas. */
        char map[XCX_NATIVE_AREA_BYTES],theirs[XCX_NATIVE_AREA_BYTES];
        if(area_class && xcx_coop_map_markers_own_map(map))(void)xcx_native_session_transport_set_area(t,map);
        else (void)xcx_native_session_transport_set_area(t,NULL);
        xcx_coop_map_markers_peer_map(xcx_native_session_transport_remote_area(t,theirs)?theirs:NULL);
    }
    xcx_native_quest_placement_tick(c,t,role,area_class);
    xcx_native_field_gimmick_tick(t,role);   /* V465: one lift for both players (coop_native_field_gimmick.h) */
    xcx_native_test_travel_tick(c,role);     /* V465: test-only coordinate travel (coop_native_fast_travel.c) */
    xcx_coop_travel_ui_tick(c,role);         /* the fast travel choice window and toast (coop_travel_request_ui.h) */
    xcx_travel_request_tick(c,t,role);       /* request fast travel: ask, answer, party travel (coop_travel_request.h) */
    xcx_native_own_party_tick(role,1);   /* V463: the guest's own party list (coop_native_own_party.h) */
    if(role==1) {
        /* V263: only a world reset that ends the host's own game over is
           announced (the purpose of this file, see the header). A reset the
           host's own quest script makes (a scene in another place) belongs to
           the host's quest and leaves the guest where it is; a fast travel is
           followed by coop_native_fast_travel.c. */
        static unsigned seen_rebinds=UINT32_MAX;static int downed_latch;static uint32_t followable;
        int32_t hp=-1;int hp_known=xcx_native_players_local_hp(&hp);
        uint64_t g=0;uint32_t state=0;
        int state_known=plat_mem_read(GAMEOVER_SLOT,&g,8) && g>=0x10000 && !(g&3) && plat_mem_read(g+0x8,&state,4);
        downed_latch=xcx_native_world_follow_gameover_latch(downed_latch,hp_known,hp,state_known,state,resetting);
        if(seen_rebinds==UINT32_MAX)seen_rebinds=rebinds;
        if(rebinds>seen_rebinds) {
            seen_rebinds=rebinds;
            if(downed_latch) {
                downed_latch=0;followable++;
                rt_log("native world follow: host world reset %u ended the host's game over; announced to the guest as generation %u",rebinds,followable);
            } else
                rt_log("native world follow: host world reset %u did not follow a game over of the host (quest scene or travel); not announced, the guest keeps its world",rebinds);
        }
        if(followable>announced && xcx_native_session_transport_set_world(t,followable))announced=followable;
        return;
    }
    if(role!=2 || !gameplay)return;
    uint32_t host=xcx_native_session_transport_remote_world(t);
    uint32_t before=follow.pending;
    XcxWorldFollowDecision d=xcx_native_world_follow_decide(&follow,host,rebinds,resetting,reset_ms,plat_now_ms());
    if(d==XCX_WORLD_FOLLOW_WAIT && !before)
        rt_log("native world follow: host world reset generation %u; waiting %u ms for this guest's own reset",
            host,(unsigned)XCX_WORLD_FOLLOW_GRACE_MS);
    else if(d==XCX_WORLD_FOLLOW_ALREADY) {
        rt_log("native world follow: host generation %u matched by this guest's own reset (rebinds %u%s); no request",
            follow.handled,rebinds,resetting?", reset in progress":"");
        xcx_native_fast_travel_join_again(resetting || !rebinds?(int)rebinds:(int)rebinds-1);   /* V386 */
    } else if(d==XCX_WORLD_FOLLOW_REQUEST) {
        /* V387: the guest's reset is its travel to the host (coop_native_fast_travel.c);
           the in-place reset 0x1231e0 with request word 0 rebuilt nothing in V386's runs. */
        rt_log("native world follow: host generation %u and no guest reset; the guest travels to the host's restart point, request %u",
            follow.handled,follow.requests);
        xcx_native_fast_travel_join_again(-1);
    }
}
