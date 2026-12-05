#include "coop_native_skell.h"
#include "coop_native_admission.h"
#include "coop_native_enemy_action_runtime.h"
#include "coop_native_enemy_receive.h"
#include "coop_native_battle_start.h"
#include "coop_native_action_bundle.h"
#include "coop_native_enemy_action_owner.h"
#include "coop_native_enemy_action_motion.h"
#include "coop_native_enemy_action_script.h"
#include "coop_native_combat_counter_owner.h"
#include "cfg.h"
#define XCX_NATIVE_ENEMY_SPEC_PURE
#include "coop_native_enemy_spec.h"
#undef XCX_NATIVE_ENEMY_SPEC_PURE
#include "host.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "coop_native_session_roster.h"

static const char *refusal="native enemy actions disabled";
static unsigned admitted[2],refused[2];
static uint16_t admitted_sequences[2][64];
static const char *reported[2][12];
const char *xcx_native_enemy_action_runtime_refusal(void){return refusal;}
static int config(const char *k,const char *v){const char *p=cfg_get(k);return p&&!strcmp(p,v);}
static int enabled(void){
    return config("XCX_NATIVE_ENEMY_ACTIONS","reserved")&&config("XCX_NATIVE_ACTIONS","basic")&&
        config("XCX_NATIVE_COMBAT","living")&&config("XCX_COOP_MODE","off")&&
        (config("XCX_NATIVE_SESSION","host")||config("XCX_NATIVE_SESSION","guest"));
}
static int held(const char *why){refusal=why?why:"enemy prerequisite unavailable";return 0;}
static int counter_bounds(const XcxNativeCombatContext *context,
    const XcxNativeCombatCounterFrame *frame,const XcxNativeCombatCounterOwnerSample *sample){
    int64_t values[3];
    for(unsigned i=0;i<3;i++) {
        if(sample->actors[i].counter>INT32_MAX)return held("native combat counter already invalid");
        values[i]=sample->actors[i].counter;
    }
    if(context->counter_prefix_count>XCX_NATIVE_COMBAT_COUNTER_PREFIX)return held("native combat counter prefix count");
    for(unsigned i=0;i<XCX_NATIVE_COMBAT_COUNTER_PREFIX;i++) {
        if(i>=context->counter_prefix_count) {
            if(context->counter_prefix_ids[i]||context->counter_prefix_delta[i])return held("native combat counter unused prefix");
            continue;
        }
        uint64_t id=context->counter_prefix_ids[i];int32_t delta=context->counter_prefix_delta[i];
        if(!id||delta< -64||delta>64||context->phase==XCX_NATIVE_COMBAT_SEND)
            return held("native combat counter prefix shape");
        for(unsigned j=0;j<i;j++)if(id==context->counter_prefix_ids[j])return held("native combat counter repeated prefix ID");
        unsigned subject=0;while(subject<3&&sample->actors[subject].id!=id)subject++;
        /* Milestone 1 step 2: another shared enemy's earlier frame in this
           carrier; its counters are checked under that enemy's slot. */
        if(subject==3&&xcx_native_enemy_slots()>1&&(id>>48)==1&&xcx_native_enemy_slot_of_id(id)>=0)continue;
        if(subject==3)return held("native combat counter prefix owner");
        values[subject]+=delta;
        if(values[subject]<0||values[subject]>INT32_MAX)return held("native combat counter prefix range");
    }
    /* The native source has already applied its updates; retained SEND is
       history validation. Only a fresh recipient projects them again. */
    if(context->phase==XCX_NATIVE_COMBAT_SEND)return 1;
    for(unsigned i=0;i<frame->count;i++) {
        const XcxNativeCombatCounterEvent *event=&frame->events[i];
        unsigned subject=0;while(subject<3&&sample->actors[subject].id!=event->actor_id)subject++;
        if(subject==3)return held("native combat counter event owner");
        values[subject]+=event->delta;
        if(values[subject]<0||values[subject]>INT32_MAX)return held("native combat counter intermediate range");
    }
    return 1;
}
typedef struct EnemySample {
    XcxNativeEnemyActionOwnerSample owner;
    XcxNativeEnemyActionMotionSample motion;
    XcxNativeEnemyActionScriptSample script;
} EnemySample;
static int sample(const XcxNativeCombatContext *context,const XcxNativeEnemyActionFrame *frame,
    const XcxNativeEnemyActionOwnerSample *prior,EnemySample *s){
    const char *why=NULL;memset(s,0,sizeof *s);
    if(prior){
        if(prior->has_reserve&&context->phase!=XCX_NATIVE_COMBAT_SEND&&
           !xcx_native_enemy_action_script_sample(&s->script,&why))return held(why);
        if(!xcx_native_enemy_action_motion_sample(context,prior,frame,&s->motion,&why))return held(why);
        if(!xcx_native_enemy_action_owner_sample(kern_cpu(),context,frame,&s->owner,&why))return held(why);
        return 1;
    }
    if(!xcx_native_enemy_action_owner_sample(kern_cpu(),context,frame,&s->owner,&why))return held(why);
    if(!xcx_native_enemy_action_motion_sample(context,&s->owner,frame,&s->motion,&why))return held(why);
    /* Only a fresh recipient reservation enters the script loader. A retained
       source may already have completed its original script; engagement and
       target-only records allocate no script. No preloading or native calls. */
    if(s->owner.has_reserve&&context->phase!=XCX_NATIVE_COMBAT_SEND&&
       !xcx_native_enemy_action_script_sample(&s->script,&why))return held(why);
    return 1;
}
static int authorize_checked(const XcxNativeCombatContext *context,const XcxNativeActionBundle *bundle){
    if(!enabled())return held("native enemy actions disabled");
    EnemySample before={0},after={0};
    XcxNativeCombatCounterOwnerSample counters_before={0},counters_after={0};const char *why=NULL;
    if(bundle->counters.count) {
        if(!xcx_native_combat_counter_owner_sample(kern_cpu(),context,&bundle->counters,&counters_before,&why))return held(why);
        if(!counter_bounds(context,&bundle->counters,&counters_before))return 0;
    }
    if(bundle->enemy_size&&!sample(context,&bundle->enemy,NULL,&before))return 0;
    /* These projections validate complete groups only. Neither helper sends,
       dispatches or consumes them separately. Disjoint player/enemy queues
       are enforced by the owner helper, with capacity for the whole bounded
       reliable packet. The caller delivers the untouched combined envelope. */
    if(bundle->player_size&&!xcx_native_action_admit(context,bundle->player_bytes,bundle->player_size))
        return held("enemy bundle player authority refused");
    if(bundle->enemy_size&&!sample(context,&bundle->enemy,&before.owner,&after))return 0;
    if(memcmp(&before,&after,sizeof before))return held("enemy combined snapshot changed");
    if(bundle->counters.count) {
        if(!xcx_native_combat_counter_owner_sample(kern_cpu(),context,&bundle->counters,&counters_after,&why))return held(why);
        if(memcmp(&counters_before,&counters_after,sizeof counters_before))return held("native combat counter combined snapshot changed");
    }
    refusal="native enemy action admitted";return 1;
}
static int authorize_guarded(void *unused,const XcxNativeCombatContext *context,const XcxNativeActionBundle *bundle,
    const unsigned char *bytes,size_t size){
    (void)unused;int result=authorize_checked(context,bundle);unsigned role=(unsigned)context->local_peer-1;
    if(role>1||!strcmp(refusal,"native enemy actions disabled"))return result;
    if(result){
        if(!context->retained_queue&&context->phase!=XCX_NATIVE_COMBAT_RECEIVE&&admitted[role]<64){
            /* Outbound validation repeats for native retransmissions. Spend
               the diagnostic cap on distinct sequences, never on retries. */
            for(unsigned i=0;i<admitted[role];i++)if(admitted_sequences[role][i]==context->sequence)return result;
            static const char digits[]="0123456789abcdef";char hex[2*XCX_NATIVE_ACTION_BUNDLE_MAX+1];
            for(size_t i=0;i<size;i++){hex[2*i]=digits[bytes[i]>>4];hex[2*i+1]=digits[bytes[i]&15];}hex[2*size]=0;
            admitted_sequences[role][admitted[role]++]=context->sequence;
            rt_log("native enemy action admitted: ms %llu role %s phase %u sequence %u enemy-records %u player-records %u counter-records %u bytes %u hex %s; original reliable dispatch only, no animation or damage receipt",
                (unsigned long long)plat_now_ms(),role?"guest":"host",context->phase,context->sequence,
                bundle->enemy.count,bundle->player.count,bundle->counters.count,(unsigned)size,hex);
        }
    }else if(refused[role]<12){
        for(unsigned i=0;i<refused[role];i++)if(!strcmp(reported[role][i],refusal))return result;
        reported[role][refused[role]++]=refusal;
        rt_log("native enemy action refused: ms %llu role %s phase %u sequence %u retained %u first-reason %s; source or recipient unchanged by admission",
            (unsigned long long)plat_now_ms(),role?"guest":"host",context->phase,context->sequence,context->retained_queue,refusal);
    }
    return result;
}
/* Passthrough (experimental): the guarded authority still runs and keeps its
   bookkeeping; a gameplay refusal is logged and the frame goes to the original
   multiplayer handlers. A disabled feature still refuses. The admission
   wrapper already checked framing, peer direction and ID namespaces. */
static int authorize(void *unused,const XcxNativeCombatContext *context,const XcxNativeActionBundle *bundle,
    const unsigned char *bytes,size_t size){
    int accepted=authorize_guarded(unused,context,bundle,bytes,size);
    static unsigned notes;
    if(accepted!=1 && strcmp(refusal,"native enemy actions disabled") && xcx_native_passthrough_note(&notes,"enemy action authority",refusal))accepted=1;
    return accepted;
}
/* V200 diagnostic (V199 manual: enemy action groups now reach the guest, yet
   the guest's boss copy still shows no attack animation): every 10 s, per
   game, the original action records of the reliable messages the roster
   checked, as subtype/event (subtype 2) or subtype/state (0x13) @ actor low 24
   bits x count, split by phase (1 send, 2 receive, 3 pre-dispatch). Each
   message is counted once (phase+sequence). Read-only, 90 reports. */
static struct { uint32_t key;unsigned count; } tally[48];static unsigned tally_n,tally_dropped,tally_reports;
static uint64_t tally_last;static uint32_t seen[64];static unsigned seen_next;
static atomic_flag tally_busy=ATOMIC_FLAG_INIT;
static void frame_tally_locked(unsigned local,unsigned phase,uint16_t sequence,const void *bytes,size_t size){
    if(tally_reports>=90 || local<1 || local>2 || phase<1 || phase>3 || !bytes || size<32)return;
    uint32_t mark=(uint32_t)phase<<16|sequence;
    for(unsigned i=0;i<64;i++)if(seen[i]==mark+1)return;
    seen[seen_next++&63]=mark+1;
    const unsigned char *p=bytes;size_t off=24;
    while(off+16<=size){
        uint32_t h;memcpy(&h,p+off,4);size_t len=((h>>8)&255u)*8u+8u;
        if((h&0xff0000u)!=0x20000u || len<16 || len>size-off)break;
        uint64_t actor;memcpy(&actor,p+off+8,8);unsigned sub=h&255u,what=0;
        if(sub==2 && len>=18){uint16_t e;memcpy(&e,p+off+16,2);what=e;
            /* V337, read-only (the guest shows the host's standing followers
               running): each motion state record 0x7a or 0x7b, and the
               boarding states 0x3c and 0x3d, with its time, phase and
               body, in message order. */
            static unsigned motions;
            if((what==0x7a || what==0x7b || what==0x3c || what==0x3d) && motions<600 && len>=32){motions++;
                uint16_t movement;uint32_t word3;uint64_t parameter;memcpy(&movement,p+off+18,2);memcpy(&word3,p+off+20,4);memcpy(&parameter,p+off+24,8);
                rt_log("native action records: motion ms %llu role %s phase %u sequence %u actor %llx state %x movement %u word %08x parameter %llx",
                    (unsigned long long)plat_now_ms(),local==1?"host":"guest",phase,(unsigned)sequence,(unsigned long long)actor,what,(unsigned)movement,word3,(unsigned long long)parameter);}
            /* V242 readout: an enemy's end events, each message once, not
               subject to the tally's 48 keys. */
            /* V450, read-only: the Skell events 0x10, 0x29, 0x46 and 0x47 in every frame, each stage. */
            static unsigned skell_events;
            if((what==0x10 || what==0x29 || what==0x46 || what==0x47) && skell_events<4000 && len>=20){skell_events++;
                uint16_t movement;memcpy(&movement,p+off+18,2);
                rt_log("native action records: ms %llu role %s phase %u sequence %u actor %llx event %x animation %u",
                    (unsigned long long)plat_now_ms(),local==1?"host":"guest",phase,(unsigned)sequence,(unsigned long long)actor,what,(unsigned)movement);}
            static unsigned ends;
            if((what==0x2e || what==0x2f || what==0x33) && ends<240){ends++;
                rt_log("native action records: role %s phase %u sequence %u carries event %x of actor id %llx (record %u bytes)",
                    local==1?"host":"guest",phase,(unsigned)sequence,what,(unsigned long long)actor,(unsigned)len);}
        }
        else if(sub==0x13 && len>=28){uint32_t st;memcpy(&st,p+off+24,4);what=st&0xff;}
        uint32_t key=(uint32_t)phase<<30|(uint32_t)(sub&0x3f)<<24|(what&0xff)<<16|(uint32_t)((actor>>8)&0xffff);
        unsigned i=0;while(i<tally_n && tally[i].key!=key)i++;
        if(i==tally_n){if(tally_n==48){tally_dropped++;off+=len;continue;}tally[tally_n].key=key;tally[tally_n].count=0;tally_n++;}
        tally[i].count++;off+=len;
    }
    uint64_t now=plat_now_ms();
    if(!tally_last)tally_last=now;
    if(now-tally_last<10000 || !tally_n)return;
    char text[1200];int n=0;text[0]=0;
    for(unsigned i=0;i<tally_n && n>=0 && (size_t)n<sizeof text-32;i++)
        n+=snprintf(text+n,sizeof text-(size_t)n," %u:%x/%x@%04x x%u",tally[i].key>>30,(tally[i].key>>24)&0x3f,(tally[i].key>>16)&0xff,tally[i].key&0xffff,tally[i].count);
    rt_log("native action records: role %s last 10 s (phase:subtype/event-or-state@actor bits 8-23 xcount):%s dropped %u",local==1?"host":"guest",text,tally_dropped);
    tally_reports++;tally_n=0;tally_dropped=0;tally_last=now;
}
static void frame_tally(unsigned local,unsigned phase,uint16_t sequence,const void *bytes,size_t size){
    /* V266: on the guest, the battle start records of host enemies in a message the original is about to
       dispatch are told to the enemy receiver (coop_native_enemy_receive.c battle_start_one). */
    if(local==2 && phase==3)(void)xcx_native_battle_start_scan(bytes,size,xcx_native_enemy_receive_battle_start);
    /* V458: on both games, every actor event record of a message the original is about to dispatch is told to
       the Skell module, which keeps those of a received Skell whose copy does not stand yet (coop_native_skell.c). */
    if(phase==3 && bytes && size>=32) {
        const unsigned char *p=bytes;size_t off=24;
        while(off+16<=size) {
            uint32_t h;memcpy(&h,p+off,4);size_t len=((h>>8)&255u)*8u+8u;
            if((h&0xff0000u)!=0x20000u || len<16 || len>size-off)break;
            if(h==0x20302 && len>=32) {
                uint64_t actor,parameter;uint16_t event,movement;
                memcpy(&actor,p+off+8,8);memcpy(&event,p+off+16,2);memcpy(&movement,p+off+18,2);memcpy(&parameter,p+off+24,8);
                xcx_native_skell_event_record(actor,event,movement,parameter);
            }
            off+=len;
        }
    }
    if(atomic_flag_test_and_set_explicit(&tally_busy,memory_order_acquire))return;
    frame_tally_locked(local,phase,sequence,bytes,size);
    atomic_flag_clear_explicit(&tally_busy,memory_order_release);
}
void rt_native_enemy_action_register(void){
    xcx_native_roster_frame_observer=frame_tally;
    if(enabled()&&xcx_native_action_bundle_set_counter_authority(authorize,NULL))
        rt_log("native enemy actions: owned host target/engagement/action42 index1/5 and combat counters enabled; original AI, motion and counter services only");
}
