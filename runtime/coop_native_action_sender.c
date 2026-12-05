#include "coop_native_action_sender.h"
#include "coop_native_admission.h"
#include "coop_native_companions.h"
#include <string.h>
#include "coop_native_enemy_receive.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <stdio.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))

static _Atomic int session_live;static _Atomic unsigned session_role;
static int rd(uint64_t p,void *out,size_t n) {
    return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,out,n);
}
int xcx_native_action_sender_original(void) {
    static int known=-1;
    if(known<0){const char *v=cfg_get("XCX_NATIVE_ACTION_SENDER");known=v && !strcmp(v,"original");
        if(known)rt_log("native action sender: original publisher 0x457900 in place of the adapter's drains (native_action_sender = original)");}
    return known && xcx_native_passthrough();
}
void xcx_native_action_sender_live(int live,unsigned role) {
    atomic_store_explicit(&session_live,live!=0,memory_order_relaxed);
    atomic_store_explicit(&session_role,role,memory_order_relaxed);
}

/* Read-only tally of what the original publisher is about to send: records
   by category and subtype, every 10 s, and the batches left in the rings. */
static unsigned tally[3][0x30],tally_batches,tally_bytes,tally_unread;static uint64_t tally_ms;static unsigned tally_reports;
static void each_record(uint32_t header,const unsigned char *body,size_t bytes,void *context) {
    unsigned category=xcx_native_pool_record_category(header),subtype=xcx_native_pool_record_subtype(header);
    if(category<3 && subtype<0x30)tally[category][subtype]++;
    /* The guest's own hit on a host enemy (damage record 0x20506: target id,
       source id): the copy's slot completes the original battle relationship
       (V182), as after the combat drain's hand-off. */
    uint64_t target=0,source=0;
    if(*(unsigned *)context==2 && xcx_native_pool_damage(header,body,bytes,&target,&source) &&
       xcx_native_pool_guest_hit(target,source))xcx_native_enemy_receive_engage(target);
}
static unsigned observe_ring(uint64_t ring,unsigned role) {
    uint64_t count=0,head=0;
    if(!rd(ring+0x800,&count,8) || !rd(ring+0x808,&head,8) || !count || count>256)return 0;
    /* 0x456e50 sends the batch at the head this tick; only that one is read. */
    uint64_t message=0,data=0;uint32_t size=0;static unsigned char bytes[4096];
    if(!rd(ring+8*(head&255),&message,8) || !rd(message+0x24,&size,4) || !rd(message+0x28,&data,8) ||
       size<16 || size>sizeof bytes || !rd(data,bytes,size)){tally_unread++;return (unsigned)count;}
    if(xcx_native_pool_batch_walk(bytes,size,each_record,&role)<0)tally_unread++;
    else {tally_batches++;tally_bytes+=size;}
    return (unsigned)count;
}
/* The pool's destinations: a tree at pool + 0x20 (node: left +0, right +8,
   destination +0x20, ring +0x28), as 0x456e50 searches it. At most 8 nodes
   are visited (a session has the destination -2 and one per other station). */
static unsigned observe(uint64_t pool,unsigned role) {
    uint64_t stack[8],node=0;unsigned depth=0,visited=0,queued=0;
    if(!rd(pool+0x20,&node,8))return 0;
    while((node || depth) && visited<8) {
        while(node && depth<8){stack[depth++]=node;uint64_t left=0;if(!rd(node,&left,8))left=0;node=left;}
        if(!depth)break;
        node=stack[--depth];visited++;
        uint64_t ring=0;if(rd(node+0x28,&ring,8) && ring)queued+=observe_ring(ring,role);
        uint64_t right=0;if(!rd(node+8,&right,8))right=0;
        node=right;
    }
    return queued;
}
static void report(unsigned role,unsigned queued) {
    uint64_t now=plat_now_ms();
    if(!tally_ms)tally_ms=now;
    enum { LOG_PERIOD=10000 };   /* how often the read-only tally is written; no behaviour depends on it */
    if(now-tally_ms<LOG_PERIOD || tally_reports>=180 || !tally_batches)return;
    char text[900];int n=0;text[0]=0;
    for(unsigned c=0;c<3;c++)for(unsigned s=0;s<0x30 && n>=0 && (size_t)n<sizeof text-24;s++)
        if(tally[c][s])n+=snprintf(text+n,sizeof text-(size_t)n," %u/%02x x%u",c,s,tally[c][s]);
    rt_log("native action sender: role %u last 10 s: %u batches (%u bytes) handed whole to the original publisher 0x457900, records by category/subtype:%s; unread %u; still queued %u; read-only",
        role,tally_batches,tally_bytes,text,tally_unread,queued);
    memset(tally,0,sizeof tally);tally_batches=tally_bytes=tally_unread=0;tally_ms=now;tally_reports++;
}
int xcx_native_action_sender_discard(Cpu *c) {
    if(!c || c!=kern_cpu() || !xcx_native_action_sender_original() ||
       !atomic_load_explicit(&session_live,memory_order_relaxed))return 0;
    uint64_t pool=c->x[0];unsigned role=atomic_load_explicit(&session_role,memory_order_relaxed);
    if(pool<0x10000 || !rt_dispatch_lookup(MAIN(0x457900)))return 0;
    unsigned queued=observe(pool,role);
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    (void)rt_call(c,MAIN(0x457900),1,pool);
    *c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    report(role,queued);
    return 1;   /* the discard does not run: the publisher took this tick's batches */
}
int xcx_native_action_sender_queue(Cpu *c) {
    uint32_t header=0;
    /* V339 EXPERIMENT (native_follower_motion = hold; default off). Runs
       native-auto-v338-20261125-112100 and -112220, the guest turning its
       camera in a circle: with the followers' records delivered the guest
       shows the host's standing followers in running poses, with none
       delivered they stand; a standing follower publishes actor records
       0x7a and 0x7b in bursts every 2.5 s (V337 readout) that a human never
       publishes, also while walking. V340 (run native-auto-v340, records
       held, checked in the log): the followers stand on the guest's screen.
       V342: those two records of a follower's character are kept out of the
       queue by default. The original has no AI follower in a session, so
       nothing in it expects these records from another game; a network
       character's walking comes from its position records, as a human's
       does. Boarding (0x3c, 0x3d), Arts and every other record are queued
       as before. native_follower_motion = original queues them again. */
    {
        static int hold=-1;unsigned char record[4],body[10];   /* 0x456bd8: x3 = the header word, x4 = the body */
        if(hold<0){const char *v=cfg_get("XCX_NATIVE_FOLLOWER_MOTION");hold=v && !strcmp(v,"original")?0:v && !strcmp(v,"hold")?1:v && !strcmp(v,"hold7b")?3:2;   /* V348: default is 2, only 0x7a held */   /* V342: held by default; original: queued as the original does; V347 experiment: hold7a, hold7b = only that one of a character's two */
            rt_log("native action sender: actor records 0x7a and 0x7b of this game's followers: %s (native_follower_motion)",hold==2?"0x7a not queued, 0x7b queued":hold==1?"both not queued (experiment)":hold==3?"0x7b not queued (experiment)":"queued as the original does");}
        if(hold && c && rd(c->x[3],record,sizeof record) && rd(c->x[4],body,sizeof body)) {
            uint32_t h;uint64_t id;uint16_t event;memcpy(&h,record,4);memcpy(&id,body,8);memcpy(&event,body+8,2);
            /* V345 (user's V344 session: "guest not seeing ai skell animations
               properly in combat"; its guest tally: the followers' Skells sent
               51 and 77 records 0x7a, the human-driven Skell none, and all
               three send 0x7b, the followers' about twice as often as 0x7a).
               A follower's Skell: 0x7a is not queued, and a 0x7b only when it
               directly follows a 0x7a of that Skell that was not queued (the
               pair of the idle burst); a 0x7b after any other record, as a
               human-driven Skell sends it, is queued. */
            /* V426 (runs native-auto-v417 to -v425-20261126, guest logs; the late stop
               of a changed member's copy). After a member change the owner's
               followers run a scripted behaviour (agent id 84): its request
               0x4dfc0(agent, id, ..) publishes record 0x13 of class 2 (0x4e0f8,
               body: the actor's object id, a second id, the behaviour id and
               three words), and the receiving game's 0x441c64 hands the same
               request to the copy's agent, whose runner then steers the copy
               with its own movement input (0x24a648 <- 0x1ee8ec <- 0x47098 <-
               0x413f0 <- 0x4bc38) beside the input the copy's update takes from
               the owner's object. The behaviour's script stops its agent again
               by number among the agents that run that id (0x3df170 ->
               0x4b070(manager, id, number)); two copies whose requests arrive
               in one packet start in the same update, the first stop takes its
               agent out of that count and the second stop finds nobody, so one
               copy keeps running in place until its behaviour gives up (the
               run state's stop question 0x2380e0 wants the newest two samples
               of the input history at 0.15 or less; they stay at 1.00). The
               original has no AI follower in a session, so nothing in it
               expects this record for one; a copy's walking comes from its
               owner's object. The request of this game's follower characters
               is not queued; native_follower_motion = original queues it. */
            if((h&0xff00ffu)==0x20013u) {
                /* V429, read-only part: every distinct behaviour id this game requests, per kind of
                   actor, with its three parameter words, the first time it is seen, so the ids a
                   fight uses can be told from the follow behaviour (84). native_follower_behaviour
                   = hold keeps a follower character's request out of the queue as V426 did (for
                   comparison runs); the default queues it as the original does. */
                static int behaviour_hold=-1;
                if(behaviour_hold<0){const char *v=cfg_get("XCX_NATIVE_FOLLOWER_BEHAVIOUR");behaviour_hold=v && !strcmp(v,"hold")?1:0;   /* V430: queued by default again; the receiving game leaves out the behaviour's movement call instead (coop_native_companions.c) */
                    rt_log("native action sender: behaviour requests of this game's follower characters: %s (native_follower_behaviour)",behaviour_hold?"not queued":"queued as the original does");}
                int follower_character=xcx_native_companions_is_follower_character(id),follower_skell=!follower_character && xcx_native_companions_is_follower_skell(id);
                uint32_t words[5]={0,0,0,0,0};(void)rd(c->x[4]+0x10,words,sizeof words);
                static uint32_t seen_id[3][24];static unsigned seen_n[3],counts[3];unsigned kind=follower_character?0:follower_skell?1:2,k=0;
                counts[kind]++;
                while(k<seen_n[kind] && seen_id[kind][k]!=words[0])k++;
                if(k==seen_n[kind] && seen_n[kind]<24){seen_id[kind][seen_n[kind]++]=words[0];
                    rt_log("native action sender: behaviour request: %s %llx asks behaviour id %u (words %u %u %u, %04x), request %u of that kind; %s",
                        follower_character?"follower character":follower_skell?"follower Skell":"other actor",(unsigned long long)id,words[0],words[1],words[2],words[3],words[4]&0xffffu,counts[kind],
                        follower_character && behaviour_hold?"not queued":"queued");}
                if(follower_character && behaviour_hold){c->x[0]=0;return 1;}
                /* V448, read-only: every behaviour request of this game's follower Skells with its
                   time (the first 1500). V453 run -191612 used a comparison setting here that kept
                   them off the wire; it is removed (V454 leaves out one call on the receiving game
                   instead, coop_native_companions.c xcx_native_companions_copy_target). */
                if(follower_skell) {
                    static unsigned skell_lines;
                    if(skell_lines<1500){skell_lines++;
                        rt_log("native action sender: ms %llu follower Skell %llx behaviour request id %u (words %u %u %u, %04x) header %08x; queued",
                            (unsigned long long)plat_now_ms(),(unsigned long long)id,words[0],words[1],words[2],words[3],words[4]&0xffffu,h);}
                }
            }
            int character=h==0x20302 && xcx_native_companions_is_follower_character(id);
            int skell=h==0x20302 && !character && xcx_native_companions_is_follower_skell(id);
            /* V450, read-only: every event record of this game's follower Skells as it reaches
               the queue (event, the sender's animation number), with its time. */
            if(skell){static unsigned lines;uint16_t movement=0;(void)rd(c->x[4]+10,&movement,2);
                if(lines<4000){lines++;rt_log("native action sender: ms %llu follower Skell %llx event record %x animation %u at the queue",(unsigned long long)plat_now_ms(),(unsigned long long)id,(unsigned)event,(unsigned)movement);}}
            static struct { uint64_t id;int pair; } last[8];unsigned at=0;
            if(skell){while(at<8 && last[at].id && last[at].id!=id)at++;if(at<8)last[at].id=id;}
            /* V348 (measurement native-auto-v347-20261125-124816 to -125214, nobody
               moving, animation numbers by the original's reader 0x1f81a0: with
               both records queued, with both held and with only 0x7b held the
               guest's copy of one follower stays in animation 212 in 23 of 24
               samples; with only 0x7a held both copies read the idle 173 and its
               variants as the host's followers do). So 0x7b is what brings a
               copy back and is always queued; only 0x7a is held, for a
               follower's character and for its Skell. */
            int hold_skell=skell && at<8 && event==0x7a && hold!=3;
            if(skell && at<8)last[at].pair=event==0x7a;
            if((character && ((event==0x7a && hold!=3) || (event==0x7b && hold!=2))) || hold_skell) {
                static unsigned held;if(held<6){held++;rt_log("native action sender: follower %s %llx record %x not queued",character?"character":"Skell",(unsigned long long)id,(unsigned)event);}
                c->x[0]=0;return 1;
            }
        }
    }
    if(!c || !xcx_native_action_sender_original() || !rd(c->x[3],&header,4) ||
       !xcx_native_action_sender_session_state(header))return 0;
    static unsigned seen[0x30],reports;unsigned subtype=xcx_native_pool_record_subtype(header);
    if(subtype<0x30 && !seen[subtype]++ && reports<48){reports++;
        rt_log("native action sender: session-state record category 1 subtype 0x%02x (destination %lld) is not queued: independent flags, quests and saves; first of its kind",
            subtype,(long long)c->x[1]);}
    c->x[0]=0;return 1;
}
