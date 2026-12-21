#include "coop_native_skell.h"
#include <stdlib.h>
#include "coop_native_follower_models.h"
#include "coop_native_admission.h"
#include "coop_native_fast_travel.h"
#include "battle_actors.h"
#include "input.h"
#include "coop_map_markers.h"
#include "coop_travel_request_ui.h"
#include "coop_native_rewards.h"
#include "coop_native_players.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <math.h>
#include <string.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))

int xcx_native_fast_travel_bypass(unsigned role,uint64_t main,uint64_t lr,uint64_t saved_lr) {
    /* V190 (V189 manual: the write watch caught 0x4162a8 storing field+0x210d0
       = 0xf0cb0(), which tail-calls 0xf0b44, so 0xf0b44's saved return address
       is 0x4162dc): the per-frame fast-travel state and the check itself.
       Return to Skell (0xf16b0, which calls 0xf0b44 at 0xf16bc) belongs to each player's own Skell. Since solo
       fast travel each player also travels alone, so all three read "no session" on the host and the guest. */
    if(lr!=main+0xf0c14 || (role!=1 && role!=2))return 0;
    return saved_lr==main+0xf16c0 || saved_lr==main+0x562cb8 || saved_lr==main+0x4162dc;
}
int xcx_native_fast_travel_follow_decide(XcxNativeFastTravelFollow *f,uint16_t sequence,uint64_t now_ms) {
    if(!f)return 0;
    if(!f->start_ms)f->start_ms=now_ms?now_ms:1;
    if(!sequence || sequence==f->handled)return 0;
    f->handled=sequence;
    if(now_ms-f->start_ms<XCX_FAST_TRAVEL_ARM_MS)return 0;
    f->requests++;
    return 1;
}

int xcx_native_fast_travel_follow_ready(unsigned area_class) {
    return area_class==XCX_COOP_AREA_OBSERVED_OVERWORLD || area_class==XCX_COOP_AREA_OBSERVED_INTERIOR;
}

static int enabled(void) {
    const char *opt=cfg_get("XCX_NATIVE_WORLD_FOLLOW"),*mode=cfg_get("XCX_NATIVE_ADMISSION");
    return opt && !strcmp(opt,"1") && mode && (!strcmp(mode,"relaxed")||!strcmp(mode,"passthrough"));
}
static unsigned local_role(void) {
    const char *s=cfg_get("XCX_NATIVE_SESSION");
    return !s?0:!strcmp(s,"host")?1:!strcmp(s,"guest")?2:0;
}
int xcx_native_fast_travel_session_check(Cpu *c) {
    /* V239: the kill-reward routines' session term (coop_native_rewards.h). */
    if(xcx_native_rewards_session_check(c))return 1;
    /* V305: an AI follower's models (coop_native_follower_models.h). */
    if(c) {
        unsigned reg=0;int site=xcx_native_follower_models_site(MOD_MAIN_BASE,c->x[30],&reg);
        if(site && local_role() && xcx_native_passthrough()) {
            static int from_session=-1;static unsigned answers[4],kept[4];
            if(from_session<0){const char *v=cfg_get("XCX_NATIVE_FOLLOWER_MODELS");from_session=v && !strcmp(v,"session");
                if(from_session)rt_log("native follower models: the original's session answer is kept for followers (native_follower_models = session)");}
            unsigned slot=(unsigned)(uint32_t)c->x[reg];uint64_t characters=0;uint8_t mode=0;
            int readable=slot<=3 && plat_mem_read(MOD_MAIN_BASE+UINT64_C(0x1f90530),&characters,8) && characters &&
                plat_mem_read(characters+0x28+UINT64_C(0xb0)*slot+0x12,&mode,1);
            if(xcx_native_follower_models_offline(site,slot,readable,mode,from_session)) {
                if(answers[site]<4 || !(answers[site]&1023))
                    rt_log("native follower models: %s of party slot %u (record mode %u, a follower): the session question is answered \"no session\", the original takes its ordinary path for the member; answer %u",
                        site==1?"character model name 0xc3b54":site==2?"Skell model name 0xc3fbc":"NPC form 0xc5af0",slot,mode,answers[site]+1);
                answers[site]++;c->x[0]=0;return 1;
            }
            if(kept[site]<2){kept[site]++;
                rt_log("native follower models: %s of party slot %u (record mode %u, readable %d): not a follower, the original's own answer stands",
                    site==1?"character model name 0xc3b54":site==2?"Skell model name 0xc3fbc":"NPC form 0xc5af0",slot,mode,readable);}
        }
    }
    /* V457 (user's V456 session 2026-11-27, FN Site 418: "guest can't unlock this FN
       site. It gets stuck when I'm holding A", the gauge at 0 %). The gauge of a field
       action that is held (object with its progress at +0xc8 and its full value at
       +0xcc) is advanced by 0xe5300(object, dt): without a session it adds dt to the
       progress (0xe53d4..0xe53f8); in a session the session's host does that and
       publishes it (0xe5368), and every other game sends the host a request instead
       (0xe5410 -> 0x45ea90) and waits for the host's answer. The same question is
       asked where the gauge is made (0xe6398, 0xe64f0), where it runs down (0xe5844),
       where its timer counts (0xe56ac) and where its state bits change (0xe55ec,
       0xe6764, 0xe6af0). The original shares one mission world, in which the host
       owns such an object's state. Here each player has its own save: an FN Site is
       unlocked in the save of the player who plants its probe, and the host, whose
       site may be unlocked already, has nothing to answer the guest with; the guest's
       gauge never moved. On the guest these eight questions of the gauge object are
       answered "no session", so its own game runs the gauge and what follows it by
       the original's ordinary path and writes its own save. The host is not changed
       (its branch already advances its own gauge). native_guest_field_gauge = session
       keeps the original's answer. */
    if(c && local_role()==2 && xcx_native_passthrough()) {
        static const uint64_t returns[]={0xe5358,0xe5848,0xe55f0,0xe56b0,0xe639c,0xe64f4,0xe6768,0xe6af4};
        uint64_t lr=c->x[30]-MOD_MAIN_BASE;unsigned i=0;
        while(i<sizeof returns/sizeof returns[0] && returns[i]!=lr)i++;
        if(i<sizeof returns/sizeof returns[0]) {
            static int keep=-1;static unsigned answers;
            if(keep<0){const char *v=cfg_get("XCX_NATIVE_GUEST_FIELD_GAUGE");keep=v && !strcmp(v,"session");
                rt_log("native field gauge: the guest's own field gauge (FN Site probe): the session question of the gauge object is %s (native_guest_field_gauge)",
                    keep?"left to the original (the host owns the gauge)":"answered \"no session\", each player's game runs its own gauge and writes its own save");}
            if(!keep) {
                if(answers<8 || !(answers&1023))
                    rt_log("native field gauge: guest: caller main+%llx asked the online-session term; answered \"no session\", answer %u",(unsigned long long)lr,answers+1);
                answers++;c->x[0]=0;return 1;
            }
        }
    }
    /* V310, diagnostic only (the main menu's "Active Members" is greyed out
       while connected and no caller asks the session question for the first
       time when the menu opens): native_session_answer_no = hex,hex,... in
       xcx.ini answers "no session" to the listed callers (offsets of their
       return addresses in main), to find by experiment which answer the menu
       depends on. Not set in any launcher. */
    if(c) {
        static uint64_t list[32];static int count=-1;static unsigned hits[32];
        if(count<0) {
            count=0;const char *v=cfg_get("XCX_NATIVE_SESSION_ANSWER_NO");
            while(v && *v && count<32) {
                char *end=NULL;unsigned long long x=strtoull(v,&end,16);
                if(end==v)break;
                list[count++]=x;v=*end?end+1:end;
            }
            if(count)rt_log("native session question: DIAGNOSTIC: %d caller(s) are answered \"no session\" (native_session_answer_no)",count);
        }
        for(int i=0;i<count;i++)if(c->x[30]-MOD_MAIN_BASE==list[i]) {
            if(!hits[i]++)rt_log("native session question: DIAGNOSTIC: caller %llx answered \"no session\" for the first time",(unsigned long long)list[i]);
            c->x[0]=0;return 1;
        }
    }
    /* V355, diagnostic only (Active Members stays greyed out with every caller
       tried so far answered "no session"): native_session_answer_no_ticks =
       A-B answers "no session" to EVERY caller on the host while the game's
       60 Hz tick count is inside the window, and names each caller once. If
       the entry is available with the menu opened inside the window, the
       condition is one of the named callers; if not, it is not this question.
       Not set in any launcher. */
    if(c) {
        static long long from=-1,to=-1;static uint64_t named[96];static unsigned named_count;
        if(from==-1) {
            from=to=-2;const char *v=cfg_get("XCX_NATIVE_SESSION_ANSWER_NO_TICKS");
            if(v && sscanf(v,"%lld-%lld",&from,&to)==2)rt_log("native session question: DIAGNOSTIC: every caller is answered \"no session\" on the host in ticks %lld to %lld",from,to);
            else from=to=-2;
        }
        if(from>=0 && local_role()==1) {
            long long tick=(long long)frame_step_ticks();
            if(tick>=from && tick<=to) {
                uint64_t lr=c->x[30]-MOD_MAIN_BASE;unsigned i=0;
                while(i<named_count && named[i]!=lr)i++;
                if(i==named_count && named_count<96){named[named_count++]=lr;
                    rt_log("native session question: DIAGNOSTIC: tick %lld caller %llx answered \"no session\" (window)",tick,(unsigned long long)lr);}
                c->x[0]=0;return 1;
            }
        }
    }
    /* Cheap filter first: 0x45e710 has dozens of callers every frame. */
    if(!c || c->x[30]!=MAIN(0xf0c14))return 0;
    uint64_t saved=0;
    if(!plat_mem_read(c->sp+0x18,&saved,8) || !enabled() ||
       !xcx_native_fast_travel_bypass(local_role(),MOD_MAIN_BASE,c->x[30],saved))return 0;
    static unsigned reports;
    if(reports<8 || !(reports&63))
        rt_log("native fast travel: %s availability check passes the original online-session term (shared world adapter; other conditions unchanged), check %u",saved==MAIN(0xf16c0)?"Return to Skell":"fast travel",reports);
    reports++;
    c->x[0]=0;
    return 1;
}
/* Host party fast travels: sequence in the high half, destination low. Set by warp_observe for the one original
   warp that follows xcx_native_fast_travel_party_next. */
static _Atomic uint32_t host_travel;
static _Atomic int party_next;
void xcx_native_fast_travel_party_next(void){atomic_store_explicit(&party_next,1,memory_order_release);}
void xcx_native_fast_travel_party_cancel(void){atomic_store_explicit(&party_next,0,memory_order_release);}
/* V188 diagnostic: what the game's fast-travel availability check decided and
   how far it got, on either game. 0x562be0's frame saves its caller's return
   address at sp+0x18 (0x562bbc: the warp 0x562ba8; 0x562d20: 0x562d0c, the map
   button state, whose own caller is at 0x562be0's sp+0x30+0x18). 0xf0b44 saves
   0x562cb8 at its sp+0x18 when 0x562be0 called it. */
static struct { unsigned stage,list_step,list_failed,known,list_result,destination_result,valid; uint64_t reason_ptr; } probe;
static struct { uint64_t caller,map; unsigned result,reason,stage,list_step,list_failed,known,list_result,destination_result; } probe_logged;
static unsigned probe_reports,probe_calls;
static uint64_t saved_lr(Cpu *c,uint64_t offset){uint64_t v=0;return plat_mem_read(c->sp+offset,&v,8)?v:0;}
int xcx_native_fast_travel_probe_562be0(Cpu *c){
    if(!c)return 0;
    memset(&probe,0,sizeof probe);probe.stage=1;probe.valid=1;probe.reason_ptr=c->x[1];probe_calls++;
    return 0;
}
#define PROBE_STAGE(addr,n) int xcx_native_fast_travel_probe_##addr(Cpu *c){ \
    if(!c || !probe.valid)return 0; probe.stage=n; \
    if(n==2)probe.known=(unsigned)(c->x[0]&1); \
    if(n==5)probe.list_result=(unsigned)(c->x[0]&1)+1; \
    if(n==6)probe.destination_result=(unsigned)(c->x[0]&1)+1; \
    return 0; }
PROBE_STAGE(562bfc,2)
PROBE_STAGE(562c94,3)
PROBE_STAGE(562cb4,4)
PROBE_STAGE(562cb8,5)
PROBE_STAGE(562cc4,6)
#define PROBE_LIST(addr,n) int xcx_native_fast_travel_probe_##addr(Cpu *c){ \
    if(!c || !probe.valid || saved_lr(c,0x18)!=MAIN(0x562cb8))return 0; \
    if(MAIN(0x##addr)==MAIN(0xf0c74))probe.list_failed=probe.list_step;else probe.list_step=n; \
    return 0; }
PROBE_LIST(f0b70,1)
PROBE_LIST(f0b7c,2)
PROBE_LIST(f0b88,3)
PROBE_LIST(f0b94,4)
PROBE_LIST(f0b9c,5)
PROBE_LIST(f0ba4,6)
PROBE_LIST(f0bbc,7)
PROBE_LIST(f0c08,8)
PROBE_LIST(f0c18,9)
PROBE_LIST(f0c30,10)
PROBE_LIST(f0c44,11)
PROBE_LIST(f0c60,12)
PROBE_LIST(f0c68,13)
PROBE_LIST(f0c88,14)
PROBE_LIST(f0c74,15)
static void probe_end(Cpu *c,uint64_t caller,uint64_t map,uint64_t reason_ptr){
    if(!probe.valid)return;
    probe.valid=0;
    uint32_t reason=0;if(reason_ptr)(void)plat_mem_read(reason_ptr,&reason,4);
    unsigned result=(unsigned)(c->x[0]&1);
    /* The map's two callers alternate every frame: the outcome alone decides. */
    int changed=(map!=0)!=(probe_logged.map!=0) || result!=probe_logged.result || reason!=probe_logged.reason ||
        probe.stage!=probe_logged.stage || probe.list_step!=probe_logged.list_step || probe.list_failed!=probe_logged.list_failed ||
        probe.known!=probe_logged.known || probe.list_result!=probe_logged.list_result || probe.destination_result!=probe_logged.destination_result;
    if(!changed && (probe_calls&1023))return;
    if(probe_reports>=300)return;
    probe_reports++;
    probe_logged.caller=caller;probe_logged.map=map;probe_logged.result=result;probe_logged.reason=reason;
    probe_logged.stage=probe.stage;probe_logged.list_step=probe.list_step;probe_logged.list_failed=probe.list_failed;
    probe_logged.known=probe.known;probe_logged.list_result=probe.list_result;probe_logged.destination_result=probe.destination_result;
    rt_log("native fast travel probe: role %u call %u via %llx (map caller %llx) result %u reason %u; last stage %u (known %u), not-now list returned %d after condition %u%s%u, destination check %d",
        local_role(),probe_calls,(unsigned long long)(caller-MOD_MAIN_BASE),(unsigned long long)(map?map-MOD_MAIN_BASE:0),result,reason,
        probe.stage,probe.known,(int)probe.list_result-1,probe.list_step,probe.list_failed?", failed after condition ":"",probe.list_failed,
        (int)probe.destination_result-1);
}
/* 0x562ba8 after 0x562be0 returned: the actual fast travel (x1 came from its caller). */
int xcx_native_fast_travel_probe_562bbc(Cpu *c){if(c)probe_end(c,MAIN(0x562bbc),0,probe.reason_ptr);return 0;}
/* 0x562d0c after 0x562be0 returned: the map's button state; reason at its x29-4. */
int xcx_native_fast_travel_probe_562d20(Cpu *c){if(c)probe_end(c,MAIN(0x562d20),saved_lr(c,0x18),c->x[29]-4);return 0;}
int xcx_native_fast_travel_warp_observe(Cpu *c) {
    if(c && local_role()==1){
        static unsigned warps;
        if(warps<32){warps++;rt_log("native fast travel probe: host original warp 0x128bc0 destination %u from %llx",
            (unsigned)c->x[0],(unsigned long long)(c->x[30]-MOD_MAIN_BASE));}
    }
    /* Solo fast travel: a player's own fast travel moves that player only. A party fast travel (the host chose it or
       agreed to the guest's request, coop_travel_request.c) is the one warp after party_next: the host publishes it
       for the guest to repeat (xcx_native_fast_travel_tick). */
    if(!c || c->x[30]!=MAIN(0x562bd0) || !local_role() || !enabled())return 0;
    if(local_role()==1 && atomic_exchange_explicit(&party_next,0,memory_order_acq_rel)) {
        uint32_t old=atomic_load_explicit(&host_travel,memory_order_acquire);
        uint16_t sequence=(uint16_t)((old>>16)+1);if(!sequence)sequence=1;
        atomic_store_explicit(&host_travel,(uint32_t)sequence<<16|(uint16_t)c->x[0],memory_order_release);
        rt_log("native fast travel: host party fast travel to destination %u (original warp 0x128bc0, travel %u); the guest follows",
            (unsigned)c->x[0],sequence);
        return 0;
    }
    rt_log("native fast travel: %s fast travel to destination %u (original warp 0x128bc0); the other player stays where they are",
        local_role()==1?"host":"guest",(unsigned)c->x[0]);
    return 0;
}
int xcx_native_flag_observe(Cpu *c){
    /* Last value per (type, index); 0x8000 open-addressed slots. */
    enum { SLOTS=0x8000 };
    static uint32_t keys[SLOTS],values[SLOTS];static unsigned reports;
    if(!c)return 0;
    uint32_t type=(uint32_t)c->x[0],index=(uint32_t)c->x[1],value=(uint32_t)c->x[2],notify=(uint32_t)c->x[3];
    if(!type || type>32)return 0;
    uint32_t key=(type<<24)^index^0x80000000u,h=(key*2654435761u)>>17;
    for(unsigned probe=0;probe<64;probe++,h=(h+1)&(SLOTS-1)){
        if(keys[h]==key){if(values[h]==value)return 0;values[h]=value;break;}
        if(!keys[h]){keys[h]=key;values[h]=value;break;}
    }
    if(reports>=800)return 0;
    reports++;
    rt_log("native flag: ms %llu role %u set type %u index %u value %u notify %u from %llx",
        (unsigned long long)plat_now_ms(),local_role(),type,index,value,notify,(unsigned long long)(c->x[30]-MOD_MAIN_BASE));
    return 0;
}
static XcxNativeFastTravelFollow follow;
static uint16_t published;
/* V189 diagnostic (V188 manual: on both games 0x562be0 stops at its third
   stage, the byte at field+0x210d0 of *(0x1df5978) being 0; no write to it was
   found statically). The field object's location struct +0x2107c..+0x210e0 is
   logged whenever it changes. Read-only. */
static void location_watch(void){
    uint64_t field=0;
    if(!plat_mem_read(MAIN(0x1df5978),&field,8) || field<0x10000 || (field&7))return;
    unsigned char now[0x64];
    if(!plat_mem_read(field+0x2107c,now,sizeof now))return;
    static unsigned char last[0x64];static int have;static unsigned reports;
    if(have && !memcmp(now,last,sizeof now))return;
    memcpy(last,now,sizeof now);have=1;
    if(reports>=200)return;
    reports++;
    char hex[2*sizeof now+1];static const char d[]="0123456789abcdef";
    for(unsigned i=0;i<sizeof now;i++){hex[2*i]=d[now[i]>>4];hex[2*i+1]=d[now[i]&15];}
    hex[2*sizeof now]=0;
    rt_log("native fast travel probe: field %llx location +0x2107c: %s (+0x210d0 = %02x)",(unsigned long long)field,hex,now[0x54]);
}
/* The opening admits two settled overworlds. The game's coordinate warp
   in 0x130864 builds this descriptor from actor position and yaw, then
   0x130258 submits it to the same transition machinery as landmark travel.
   The host actor here is the validated remote human on the guest. */
/* V386 (user 2026-11-25: when the host dies and is not revived, host and
   guest reset together): after the guest has followed a host game over
   (coop_native_world_follow.c) it travels to the host once more, by the same
   original coordinate travel as at the join, so that both stand at the
   host's restart point also when their saves restart in different places.
   The travel waits until this game's own world reset for that game over is
   complete (rebinds beyond after_rebinds and no reset in progress): the
   reset clears this game's battle state first, and the host's copy is then
   at the position the host restarted from. */
/* V387 (runs native-auto-v386-20261125-230129 and -231431: the guest's
   in-place world reset, request 0x1231e0 with word 0, was consumed and
   rebuilt nothing: same party handles afterwards, no rebind, so the travel
   that waited for it never ran). When the guest has no reset of its own
   under way, the travel is the guest's reset: the original coordinate
   travel rebuilds its world at the host's restart point, as at the join.
   after_rebinds < 0: at once (only "no reset in progress" is waited for). */
static int join_submitted,join_again,join_at_once;static unsigned join_after_rebinds;
/* The join's travel and the map screen. When the guest's map opened just as the join's travel began, the original
   took the request, set the world's "travel pending" bit (bit 0x4 of *(main+0x1df5960)+0x10) and built the world at
   the host, but never moved the guest's own player, which stayed where its save had left it; main+0xf0b44 then
   refused every fast travel while the bit stayed set. Asking for the travel again changed nothing (runs of
   2026-12-20: reproduced by pressing Y as the join happened). So the join's travel waits until the map screen has
   not run for JOIN_MAP_QUIET_MS, and the game gets no input (runtime/input.c input_lease) from JOIN_LEASE_LEAD_MS
   before the travel until the travel is done or JOIN_CHECK_MS have passed; join_check logs how it ended. */
static struct { float xyz[3]; int sent; uint64_t at_ms,hold_ms; } join_trip;
enum { JOIN_CHECK_MS=15000, JOIN_MAP_QUIET_MS=500, JOIN_LEASE_LEAD_MS=300, JOIN_LEASE_MS=500 };
#define JOIN_NEAR 150.0f
static void join_lease(void){input_lease(plat_now_ns()+JOIN_LEASE_MS*UINT64_C(1000000));}
/* Request byte +0x33 of a coordinate travel. A travel with the byte 1, as the original's coordinate warp
   main+0x130864 writes it, puts the player into its Skell: the guest sat in its Skell after every join, and
   both players after every session's end, also when they had been on foot (runs of 2026-12-04 and -05: own
   party entry byte +0x16, 1 on foot and 0 riding, was 1 before the travel and 0 after it; with the byte 0
   it stayed 1). The original's fast travel main+0x128bc0 leaves the byte 0. So the byte is 1 only when
   this game's player rides now, or when the caller asks for it (travel_riding, the join to a host that
   rides: its place is its Skell's, which may be in the air). */
static int travel_riding;
static unsigned char travel_byte33(void) {
    uint8_t on_foot=1;int riding=travel_riding || (plat_mem_read(MAIN(0x1df58d0)+0x16,&on_foot,1) && !on_foot);
    travel_riding=0;return riding?1:0;
}
void xcx_native_fast_travel_join_again(int after_rebinds) {
    join_again=1;join_at_once=after_rebinds<0;join_after_rebinds=after_rebinds<0?0u:(unsigned)after_rebinds;
    if(join_at_once)rt_log("native join: the guest follows a host game over by travelling to the host again (the original coordinate travel, as at the join)");
    else rt_log("native join: the guest followed a host game over with a reset of its own; it travels to the host once that reset is complete (rebinds beyond %u)",join_after_rebinds);
}
/* The original coordinate travel 0x130258 to the place and heading of an actor: the world is rebuilt there
   by the original, every party member from its slot record. 1 when the request was handed over. */
static int travel_to_place(Cpu *c,float xyz[3],float yaw);
static int travel_to_actor(Cpu *c,uint64_t actor,float xyz[3]) {
    float yaw;
    if (!actor || !plat_mem_read(actor+0x50,xyz,3*sizeof(float)) ||
        !plat_mem_read(actor+0x64,&yaw,sizeof yaw)) return 0;
    return travel_to_place(c,xyz,yaw);
}
static int travel_to_place(Cpu *c,float xyz[3],float yaw) {
    for (unsigned i=0;i<3;i++) if (!isfinite(xyz[i])) return 0;
    if (!isfinite(yaw)) return 0;
    uint64_t mode_root=0,mode_object=0;
    uint32_t area_mode=0;
    if (!plat_mem_read(MAIN(0x1d55148),&mode_root,8) ||
        !plat_mem_read(mode_root,&mode_object,8) ||
        !plat_mem_read(mode_object+0x140,&area_mode,4) || (area_mode!=0 && area_mode!=4)) return 0;
    unsigned char *request=mem_kernel_alloc(0x50,16);
    if (!request) return 0;
    memset(request,0,0x50);
    yaw*=57.29578f;
    memcpy(request,xyz,3*sizeof(float));
    memcpy(request+0x10,xyz,3*sizeof(float));
    memcpy(request+0x20,&yaw,4);
    memcpy(request+0x24,&yaw,4);
    memcpy(request+0x2c,&area_mode,4);
    request[0x33]=travel_byte33();
    memset(request+0x40,0xff,4);
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    (void)rt_call(c,MAIN(0x130258),2,(uint64_t)(uintptr_t)request,(uint64_t)0);
    *c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return 1;
}
/* After the join's travel: keeps the game's input held until the world's travel is no longer pending, then logs
   whether this game's player arrived. */
static void join_check(Cpu *c) {
    (void)c;
    if(!join_trip.sent)return;
    uint64_t world=0;uint32_t flags=0;float here[3]={0,0,0};
    int pending=plat_mem_read(MAIN(0x1df5960),&world,8) && world && plat_mem_read(world+0x10,&flags,4) && (flags&4);
    uint64_t elapsed=plat_now_ms()-join_trip.at_ms;
    if(pending && elapsed<JOIN_CHECK_MS){join_lease();return;}
    if(elapsed<2000){join_lease();return;}   /* the original may set the bit a few frames after the request */
    input_lease(0);join_trip.sent=0;
    uint64_t own=battle_actor_leader();
    int far=own && plat_mem_read(own+0x50,here,sizeof here) &&
        hypotf(hypotf(here[0]-join_trip.xyz[0],here[1]-join_trip.xyz[1]),here[2]-join_trip.xyz[2])>JOIN_NEAR;
    rt_log("native join: the join's travel %s after %llu ms (world flags %08x, the player at %.0f %.0f %.0f)",
        pending?"is still pending":far?"ended with the player away from the host":"is done",(unsigned long long)elapsed,
        flags,here[0],here[1],here[2]);
}
/* V441: after a session has ended, this game's world is rebuilt where its own player stands. */
int xcx_native_fast_travel_here(Cpu *c,uint64_t own_actor,const float last[4]) {
    float xyz[3];
    if (!c) return 0;
    /* on foot or riding stays as it is: travel_byte33 */
    if (!travel_to_actor(c,own_actor,xyz)) {
        /* no actor of this game's player exists (the guest after the original ended the session): the place it
           last stood at */
        if (!last) return 0;
        memcpy(xyz,last,sizeof xyz);
        if (!travel_to_place(c,xyz,last[3])) return 0;
    }
    rt_log("native session end: original coordinate travel requested in place %.2f %.2f %.2f",xyz[0],xyz[1],xyz[2]);
    return 1;
}
void xcx_native_fast_travel_join(Cpu *c,uint64_t host_actor) {
    float xyz[3];
    if (join_again) {
        unsigned rebinds=0;int resetting=0;
        xcx_native_players_world_state(&rebinds,&resetting,NULL);
        if ((!join_at_once && rebinds<=join_after_rebinds) || resetting) return;
        join_again=0;join_submitted=0;
    }
    if (join_submitted) {join_check(c);return;}
    /* V456: the host's place is its Skell's while it rides (coop_native_skell.c
       xcx_native_skell_teammate_place). The travel is the same original coordinate travel;
       only where it goes is taken from the body the host uses. A host on foot is handled
       exactly as before. Until the host's report (and, riding, its Skell object) has
       arrived the join is not sent: both come with the session's first records. */
    float place[3];int where=xcx_native_skell_teammate_place(place);
    if (!where) {
        static unsigned waits;
        if (!waits++) rt_log("native join: waiting for the host's riding report or its Skell object before the coordinate travel");
        return;
    }
    /* not while the map screen runs (its input still reaches it); then the game's input is held a moment first */
    uint64_t map_ms=xcx_coop_map_markers_map_seen_ms(),now_ms=plat_now_ms();
    if (map_ms && now_ms-map_ms<JOIN_MAP_QUIET_MS) {
        static unsigned map_waits;
        if (!map_waits++) rt_log("native join: waiting for the guest's map screen to close before the coordinate travel");
        join_trip.hold_ms=0;return;
    }
    join_lease();
    if (!join_trip.hold_ms) {join_trip.hold_ms=now_ms;return;}
    if (now_ms-join_trip.hold_ms<JOIN_LEASE_LEAD_MS) return;
    if (where==2) {
        float yaw=0;
        if (!host_actor || !plat_mem_read(host_actor+0x64,&yaw,sizeof yaw)) return;
        memcpy(xyz,place,sizeof xyz);
        travel_riding=1;   /* the host rides: the guest arrives in its Skell, as before */
        if (!travel_to_place(c,xyz,yaw)) {travel_riding=0;return;}
    } else if (!travel_to_actor(c,host_actor,xyz)) return;
    join_submitted=1;
    memcpy(join_trip.xyz,xyz,sizeof xyz);join_trip.sent=1;join_trip.hold_ms=0;join_trip.at_ms=plat_now_ms();
    rt_log("native join: guest requested original coordinate travel to host %.2f %.2f %.2f (%s)",xyz[0],xyz[1],xyz[2],
        where==2?"the host rides: its Skell's place":"the host is on foot: its character's place");
}
void xcx_native_fast_travel_tick(Cpu *c,XcxNativeSessionTransport *t,unsigned role,unsigned area_class) {
    if(!c || !t || !enabled())return;
    location_watch();
    if(role==1) {
        uint32_t travel=atomic_load_explicit(&host_travel,memory_order_acquire);
        uint16_t sequence=(uint16_t)(travel>>16);
        if(sequence && sequence!=published && xcx_native_session_transport_set_travel(t,sequence,(uint16_t)travel))
            published=sequence;
        return;
    }
    if(role!=2)return;
    uint16_t sequence=0,id=0;
    int known=xcx_native_session_transport_remote_travel(t,&sequence,&id);
    /* The baseline window starts with the first tick, travel or not. */
    if(!known){(void)xcx_native_fast_travel_follow_decide(&follow,0,plat_now_ms());return;}
    /* follow once this game's player is settled, in the overworld or an interior */
    if(!xcx_native_fast_travel_follow_ready(area_class) && sequence!=follow.handled && follow.start_ms)return;
    if(!xcx_native_fast_travel_follow_decide(&follow,sequence,plat_now_ms()))return;
    /* A guest still on the map that asked for this travel (request fast travel, coop_travel_request.c) travels through
       the map's own held action, which closes the map; a warp made under the open map waits until the player closes it. */
    if(xcx_coop_travel_ui_travel_held(c,id)) {
        rt_log("native fast travel: guest follows host fast travel %u to destination %u through its own map, request %u",
            sequence,id,follow.requests);
        return;
    }
    rt_log("native fast travel: guest follows host fast travel %u to destination %u (original warp 0x128bc0), request %u",
        sequence,id,follow.requests);
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    (void)rt_call(c,MAIN(0x128bc0),2,(uint64_t)id,(uint64_t)0);
    *c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
}

/* V465, TEST AID ONLY (campaign QA; user directive 2026-11-30: do not spend the playthrough on walking streets).
   A game started with test_travel_file = <path> in its xcx.ini reads that file once a second. A new line
       <serial> <x> <y> <z> [yaw degrees]
   asks the original coordinate travel 0x130258 for that place, the travel the join already uses (the world is
   rebuilt there by the original, every party member from its slot record). Nothing else is done: no flag, no
   quest state, no trigger. Without the setting (every launcher a player gets) this function returns at once.
   The serial must grow; a line whose serial is not above the last one handled is ignored.
   A line
       <serial> jump <id>
   asks the original fast travel 0x128bc0 for that skip-travel id instead (the call the map's fast travel makes;
   on the host the guest follows it as it follows any fast travel): the way a test reaches an interior. The
   scene type word (main+0x1f97dbc; 1 is an interior, coop_area_gate.c area_class) is logged when it changes.
   A line
       <serial> stuck
   makes this game's next close behave as if a module never became quiet (xcx_native_test_close_stuck, read by
   coop_native_session.c rt_coop_native_session_tick), to test the close watchdog.
   A line
       <serial> skell <x> <y> <z>
   is the coordinate travel with request byte +0x33 set (travel_riding), which puts this game's player into its
   Skell on arrival: the way a test reaches the riding state. */
static int test_close_stuck;
int xcx_native_test_close_stuck(void) {return test_close_stuck;}
#include <stdio.h>
/* The highest serial of the lines of a test file (a line's first number), 0 when it has none. */
unsigned long long xcx_test_travel_newest_serial(const char *text) {
    unsigned long long newest=0,q;
    for(const char *line=text;line && *line;) {
        if(sscanf(line,"%llu",&q)==1 && q>newest)newest=q;
        line=strchr(line,'\n');if(line)line++;
    }
    return newest;
}
void xcx_native_test_travel_tick(Cpu *c,unsigned role) {
    static const char *path;static int looked;static uint64_t last_ms;static unsigned long long handled;
    if(!looked){looked=1;path=cfg_get("XCX_TEST_TRAVEL_FILE");
        if(path && *path)rt_log("native test travel: TEST AID enabled, role %u reads %s",role,path);}
    if(!path || !*path || !c)return;
    uint64_t now=plat_now_ms();
    if(now-last_ms<1000)return;
    last_ms=now;
    {static uint32_t scene=~0u;uint32_t type=0;
        if(plat_mem_read(MAIN(0x1f97dbc),&type,4) && type!=scene){scene=type;
            rt_log("native test travel: TEST AID role %u scene type %u after request %llu",role,type,handled);}}
    FILE *file=fopen(path,"rb");if(!file)return;
    char text[4096];size_t n=fread(text,1,sizeof text-1,file);fclose(file);text[n]=0;
    /* Lines already in the file when this game first reads it were for an earlier run: a new game skips them
       instead of acting on the newest (a pair run's games both fast travelled at boot to the last "jump"). */
    {static int primed;if(!primed){primed=1;handled=xcx_test_travel_newest_serial(text);
        if(handled)rt_log("native test travel: TEST AID role %u skips the requests up to %llu left from an earlier run",role,handled);return;}}
    unsigned long long serial=0,best=0;float xyz[3]={0},yaw=0,pick[4]={0};unsigned jump=0;int skell=0;
    for(char *line=text;line && *line;) {
        char *end=strchr(line,'\n');
        float a=0,b=0,d=0,w=0;unsigned long long q=0;unsigned id=0;
        int got=sscanf(line,"%llu %f %f %f %f",&q,&a,&b,&d,&w);
        if(got>=4 && q>handled && q>=best){best=q;jump=0;skell=0;pick[0]=a;pick[1]=b;pick[2]=d;pick[3]=got>=5?w:0;}
        else if(sscanf(line,"%llu skell %f %f %f",&q,&a,&b,&d)==4 && q>handled && q>=best){best=q;jump=0;skell=1;pick[0]=a;pick[1]=b;pick[2]=d;pick[3]=0;}
        else if(sscanf(line,"%llu jump %u",&q,&id)==2 && id && id<=65535 && q>handled && q>=best){best=q;jump=id;}
        else if(sscanf(line,"%llu stuc%c",&q,(char[2]){0})==2 && q>handled && !test_close_stuck){test_close_stuck=1;
            rt_log("native test travel: TEST AID role %u request %llu: the next close is held as if a module never became quiet",role,q);}
        line=end?end+1:NULL;
    }
    if(!best)return;
    if(jump) {
        handled=best;
        Cpu saved=*c;
#if defined(__aarch64__)
        uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
        unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
        (void)rt_call(c,MAIN(0x128bc0),2,(uint64_t)jump,(uint64_t)0);
        *c=saved;
#if defined(__aarch64__)
        rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
        __builtin_ia32_ldmxcsr(mxcsr);
#endif
        rt_log("native test travel: TEST AID role %u request %llu: original fast travel 0x128bc0 to skip travel id %u requested",role,best,jump);
        return;
    }
    serial=best;handled=serial;xyz[0]=pick[0];xyz[1]=pick[1];xyz[2]=pick[2];yaw=pick[3]/57.29578f;
    travel_riding=skell;
    int ok=travel_to_place(c,xyz,yaw);travel_riding=0;
    rt_log("native test travel: TEST AID role %u request %llu: original coordinate travel 0x130258%s to %.2f %.2f %.2f %s",
        role,serial,skell?" into the Skell":"",xyz[0],xyz[1],xyz[2],ok?"requested":"NOT requested (not in the world, or not a finite place)");
}
