/* Online co-op: the guest's own enemies while it is far from the host.

   In a session the host owns the enemies and shares the ones nearest itself; the guest turns its own placements away
   (coop_native_enemies.c xcx_native_enemies_natural_spawn) and gets the host's copies instead. A guest that went off
   on its own therefore found an empty world: the host shares nothing near the guest. Here the guest keeps a
   placement the game makes far from the host as an ordinary local enemy, as in single-player play, so each player has
   enemies around them. The host does not see these enemies and their fights are the guest's alone.

   - A placement more than FAR_M from the host (in the ground plane) spawns locally; nearer ones are turned away as
     before, so the host's shared copies are the only enemies around the host. The host's own spawners place enemies
     up to about 400 m out (the large ones), hence FAR_M.
   - When the host comes near a local enemy (within NEAR_M), the guest retires it with the game's own request
     (main+0x1ef7e0, as coop_native_enemies.c close_natural and natural_swap use it), so the host's copy of the same
     placement is the only one: once it is idle (full HP, no battle relationship, actor +0x2c0 == 0). A fight already
     running is left to end first. Its spawner then asks again, and that placement, now near the host, is turned away.
   - The gap between NEAR_M and FAR_M keeps an enemy at the edge from being placed and retired over and over.
   - Where the host is: coop_native_player_flow.c xcx_native_player_flow_teammate_place (its Skell while it rides).
     While that is unknown nothing changes: placements are turned away and no enemy is retired.

   XCX_NATIVE_GUEST_ENEMIES = off turns all of this off (the guest turns every placement away, as before).
   XCX_NATIVE_GUEST_ENEMIES = share (in both games) makes up to 16 of them (the slots 48 to 63) network enemies the host copies: the
   spawn runs with the session controller's byte +0x10e8 set for the one call (main+0x384c60 makes network enemies
   only where it is set, on the game that created the session) and publish_shared runs each one's update so its
   values reach the host. The host copies them into slots 48 to 63 (coop_native_enemy_spec.h). */
#include "coop_native_guest_enemies.h"
#include "coop_native_player_flow.h"
#include "coop_native_enemy_spec.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <math.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))

enum { FAR_M = 400, NEAR_M = 350, TICK_MS = 1000, LOCALS = 96 };

static int pointer(uint64_t p) { return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7); }
static int rd(uint64_t p,void *v,size_t n) {
    return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);
}
static uint64_t field(uint64_t p,unsigned off) { uint64_t v=0;if(pointer(p))(void)rd(p+off,&v,8);return v; }
static uint32_t word(uint64_t p,unsigned off) { uint32_t v=0;if(pointer(p))(void)rd(p+off,&v,4);return v; }
/* An actor handle to its actor (the game's handle table at main+0x1dc1868), as coop_native_enemies.c resolve. */
static uint64_t resolve(uint32_t h) {
    uint8_t ready;uint32_t generation;uint64_t actor;
    if(!(h&0x7ffffu) || !rd(MAIN(0x1df58c0),&ready,1) || !(ready&1))return 0;
    uint64_t p=MAIN(0x1dc1868)+(uint64_t)((h>>19)&0xfff)*0x18;
    if(h&0x80000000u)p+=0x1a028;
    return rd(p+0x20,&generation,4) && generation==(h&0x7ffffu) && rd(p+0x10,&actor,8) && pointer(actor)?actor:0;
}
/* A call into the game with one argument; the caller's registers and float state are kept. */
static void call1(Cpu *c,uint64_t fn,uint64_t a0) {
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    (void)rt_call(c,fn,1,a0,0,0,0,0,0,0,0);
    *c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
}

/* The local enemies this guest placed in the session: placement thread (created) and controller tick (tick) both
   write, under `busy`. */
static struct { uint64_t actor; uint32_t handle; uint8_t shared; } locals[LOCALS];   /* shared: a network enemy */
static unsigned local_count;
static atomic_flag busy=ATOMIC_FLAG_INIT;
static unsigned placed,turned,retired,reports;
static uint64_t tick_ms;
static unsigned shared_made;
/* Records an enemy of this guest's for the retirement near the host. */
static void remember(uint64_t actor,int shared) {
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return;
    unsigned at=local_count;
    for(unsigned i=0;i<local_count;i++)if(!locals[i].actor || resolve(locals[i].handle)!=locals[i].actor){at=i;break;}
    if(at<LOCALS) {
        locals[at].actor=actor;locals[at].handle=word(actor,0x130);locals[at].shared=(uint8_t)shared;
        if(at==local_count)local_count++;
    }
    atomic_flag_clear_explicit(&busy,memory_order_release);
}
/* This guest's network enemies alive now: at most the guest's slots on the host take copies
   (coop_native_enemy_spec.h XCX_NATIVE_GUEST_SLOT_FIRST). Read without the lock: a count, a frame late at worst. */
static unsigned shared_live(void) {
    unsigned n=0;
    for(unsigned i=0;i<local_count;i++)if(locals[i].shared && locals[i].actor && resolve(locals[i].handle)==locals[i].actor)n++;
    return n;
}

/* TEST AID (XCX_TEST_GUEST_SHARE=1): the first SHARE_TESTS far placements go down the game's network-enemy path
   (the spawn hook's x6 = 1, as the host shares its own), to learn whether the guest's game makes a network enemy of
   its own and whether the host's game reads it. Only logs what happens; nothing else uses those enemies. */
enum { SHARE_TESTS = 3 };
static unsigned share_tests;
static _Atomic uint64_t session_controller;   /* the controller the guest's ticks run with */
static uint64_t share_controller;   /* its +0x10e8 is 1 for the spawn call in progress */
static int share_test(void) {
    const char *v=cfg_get("XCX_TEST_GUEST_SHARE");
    return v && !strcmp(v,"1");
}
static void object_report(const char *where,uint64_t object) {
    uint64_t id=field(object,0x20);uint8_t local=0,state=0;
    (void)rd(object+0x30,&local,1);(void)rd(object+0x48,&state,1);
    rt_log("native guest enemies: %s: object %llx class main+0x%llx id %llx (namespace %u) peer %llu local %u state %u",
        where,(unsigned long long)object,(unsigned long long)(field(object,0)>=MOD_MAIN_BASE?field(object,0)-MOD_MAIN_BASE:0),
        (unsigned long long)id,(unsigned)(id>>48),(unsigned long long)field(object,0x28),(unsigned)local,(unsigned)state);
}
void xcx_native_guest_enemies_spawn_returned(Cpu *c) {
    if(!share_controller)return;
    *(volatile uint8_t *)(uintptr_t)(share_controller+0x10e8)=0;share_controller=0;
    uint64_t actor=c?c->x[0]:0,object=field(actor,0x1c8);
    if(pointer(actor) && pointer(object)) {
        remember(actor,1);shared_made++;
        if(shared_made<=8)object_report("the guest's network enemy made",object);
    } else {static unsigned empty;if(empty++<8)rt_log("native guest enemies: a shared spawn made no network enemy (actor %llx)",(unsigned long long)actor);}
}
void xcx_native_guest_enemies_read_probe(uint64_t object) {
    static unsigned reports;
    uint64_t id=field(object,0x20);
    if(reports>=16 || (id>>48)!=2 || !(share_test() || xcx_native_guest_enemies_shared()))return;
    reports++;object_report("an object of the guest's read here",object);
}

static int enabled(void) {
    const char *v=cfg_get("XCX_NATIVE_GUEST_ENEMIES");
    return !v || strcmp(v,"off");
}
/* TEST AID: XCX_TEST_GUEST_NEAR_M = <metres> retires the guest's own enemies only that near the host, so a test can
   look at the host's copies from close by. */
static float near_m(void) {
    const char *v=cfg_get("XCX_TEST_GUEST_NEAR_M");
    int m=v?atoi(v):0;
    return m>0 && m<NEAR_M?(float)m:(float)NEAR_M;
}
static float ground(const float a[3],const float b[3]) {
    float dx=a[0]-b[0],dz=a[2]-b[2];return sqrtf(dx*dx+dz*dz);
}


int xcx_native_guest_enemies_spawn(Cpu *c) {
    float at[3]={0},host[3]={0};
    static unsigned why_reports;
    int have_at=c && rd(c->x[4],at,sizeof at) && isfinite(at[0]) && isfinite(at[2]);
    int have_host=have_at && xcx_native_player_flow_teammate_place(host);
    float d=have_host?ground(at,host):0;
    if(!c || !enabled() || !have_host || d<=(float)FAR_M) {
        turned++;
        if(c && why_reports<12) {why_reports++;
            rt_log("native guest enemies: placement at %.0f %.0f turned away: %s (host %.0f %.0f, %.0f m)",at[0],at[2],
                !enabled()?"off":!have_at?"no place":!have_host?"the host's place is unknown":"near the host",host[0],host[2],d);}
        return 0;
    }
    placed++;
    /* native_guest_enemies = share: while the host's slots for them have room; the test aid: its first three */
    int share=!share_controller && ((xcx_native_guest_enemies_shared() &&
        shared_live()<(unsigned)(XCX_NATIVE_ENEMY_SLOTS-XCX_NATIVE_GUEST_SLOT_FIRST)) || (share_test() && share_tests<SHARE_TESTS));
    if(share) {
        /* The spawn makes a network enemy only on the game that created the session: 0x384c60 tests the session
           controller's byte +0x10e8 (set by the session's creation, main+0x45cb84) and returns no enemy when it
           is 0, as on the guest. It is set for this one call and put back when the call returns
           (xcx_native_guest_enemies_spawn_returned). */
        /* the controller the spawn's own lookup returns (main+0x46014c: the root at main+0x1e0cc48, +0x78, +0xcf0) */
        uint64_t controller=field(field(field(MAIN(0x1e0cc48),0),0x78),0xcf0);uint8_t was=1;
        uint64_t ticked=atomic_load_explicit(&session_controller,memory_order_relaxed);
        if(!pointer(controller) || controller!=ticked || !rd(controller+0x10e8,&was,1) || was) {
            share=0;static unsigned refusals;
            if(refusals++<8)rt_log("native guest enemies: no share: controller %llx (the ticks' %llx) byte %u",
                (unsigned long long)controller,(unsigned long long)ticked,(unsigned)was);
        }
        else {uint8_t one=1;share_controller=controller;share_tests++;*(volatile uint8_t *)(uintptr_t)(controller+0x10e8)=one;}
    }
    if(reports<24 || share) {reports++;
        rt_log("native guest enemies: placement %u ordinal %u data %u spawns here, %.0f m from the host%s",
            (unsigned)c->x[1],(unsigned)c->x[2],(unsigned)c->x[3],d,share?" (shared: down the network-enemy path)":"");}
    return share?2:1;
}

void xcx_native_guest_enemies_created(uint64_t actor) {
    /* a network enemy (its object at +0x1c8): a copy of the host's, or one of this guest's recorded at the spawn's return */
    if(!enabled() || !pointer(actor) || field(actor,0x1c8))return;
    uint8_t type=0;
    if(!rd(actor+0xb4,&type,1) || type!=5)return;                     /* 5: an enemy */
    remember(actor,0);
}

/* Each tick, for every network enemy of this guest's: the type-4 object's own update (main+0x43af2c, the
   object class's +0x40), which hands the changed values (HP, state, the owner key) to the game's property
   manager, as the host does for its own enemies (coop_native_enemies.c publish). Without it the other game
   receives the enemy's appearance and never its values, and makes no copy. The same conditions as there: the
   object of this actor, the class's update still 0x43af2c, a supported appearance state (+0x64 1, cache +0x1788
   at most 1) and the game's clock running (main+0x2782e08, +0x4c 2 or 3). */
static void publish_shared(Cpu *c) {
    uint64_t clock=field(MAIN(0x2782e08),0);uint32_t cached;uint16_t state;
    if(!clock || (word(clock,0x4c)&~1u)!=2 || field(MAIN(0x1c557f8),0x40)!=MAIN(0x43af2c) || !rt_dispatch_lookup(MAIN(0x43af2c)))return;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return;
    static unsigned reports;
    for(unsigned i=0;i<local_count;i++) {
        uint64_t actor=locals[i].actor,object;
        if(!locals[i].shared || !actor || resolve(locals[i].handle)!=actor)continue;
        object=field(actor,0x1c8);
        if(!pointer(object) || field(object,0)!=MAIN(0x1c557f8) || !rd(object+0x64,&state,2) || state!=1 ||
           !rd(object+0x1788,&cached,4) || cached>1)continue;
        call1(c,MAIN(0x43af2c),object);
        if(reports<8){reports++;uint32_t after=0;(void)rd(object+0x1788,&after,4);
            rt_log("native guest enemies: shared enemy %llx: its update 0x43af2c ran (cache %u, then %u; owner key %llu, HP present %u)",
                (unsigned long long)field(object,0x20),cached,after,(unsigned long long)field(object,0x58),(unsigned)(field(object,0x260)&0xff));}
    }
    atomic_flag_clear_explicit(&busy,memory_order_release);
}

/* Idle: full HP and no battle relationship, as coop_native_enemies.c natural_idle reads them. */
static int idle(uint64_t actor) {
    uint64_t battle=field(actor,0x200);int32_t hp[2];uint32_t count;
    return pointer(battle) && field(battle,0x10)==actor && rd(battle+0x250,hp,sizeof hp) && hp[0]>0 && hp[0]==hp[1] &&
        rd(actor+0x2c0,&count,4) && !count;
}

void xcx_native_guest_enemies_tick(Cpu *c,uint64_t controller,int joined) {
    atomic_store_explicit(&session_controller,joined?controller:0,memory_order_relaxed);
    if(!joined) {   /* the session is over: the rebuild after it places the world again (coop_native_session.c) */
        if(local_count && !atomic_flag_test_and_set_explicit(&busy,memory_order_acquire)) {
            local_count=0;memset(locals,0,sizeof locals);atomic_flag_clear_explicit(&busy,memory_order_release);
        }
        return;
    }
    uint64_t now=plat_now_ms();
    if(c && enabled())publish_shared(c);
    if(!c || !enabled() || now-tick_ms<TICK_MS)return;
    tick_ms=now;
    float host[3];
    if(!xcx_native_player_flow_teammate_place(host))return;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return;
    unsigned live=0;
    for(unsigned i=0;i<local_count;i++) {
        uint64_t actor=locals[i].actor;float at[3];
        if(!actor)continue;
        if(resolve(locals[i].handle)!=actor) {locals[i].actor=0;continue;}   /* died or left on its own */
        live++;
        if(!rd(actor+0x50,at,sizeof at) || ground(at,host)>=near_m() || !idle(actor))continue;
        call1(c,MAIN(0x1ef7e0),actor);
        locals[i].actor=0;retired++;live--;
        if(retired<=24)rt_log("native guest enemies: own enemy %x retired, the host is %.0f m from it (%u retired so far)",
            locals[i].handle,ground(at,host),retired);
    }
    atomic_flag_clear_explicit(&busy,memory_order_release);
    static uint64_t summary_ms;
    if(now-summary_ms>=30000) {summary_ms=now;
        rt_log("native guest enemies: %u own enemies now (%u of them shared), %u placed here, %u turned away, %u retired near the host",
            live,shared_live(),placed,turned,retired);}
}
