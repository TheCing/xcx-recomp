#define XCX_NATIVE_ENEMY_SPEC_PURE
#include "coop_native_enemies.h"
#include "coop_native_enemy_spec.h"
#undef XCX_NATIVE_ENEMY_SPEC_PURE
#include "coop_native_action_drain.h"
#include "coop_native_drain_rule.h"
#include "coop_native_admission.h"
#include "coop_native_action.h"
#include "coop_native_action_select.h"
#include "coop_native_companions.h"
#include "coop_native_combat_runtime.h"
#include "coop_native_session_roster.h"
#include "coop_native_skell.h"
#include "coop_local_backend.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
enum { POOL_BYTES=0xf8, PEER_STRIDE=0x20830, PEER_CAPACITY=5 };
static atomic_flag busy=ATOMIC_FLAG_INIT;
static unsigned trace_count,refusal_count;
static unsigned defeat_refused;
static unsigned equipped_trace_seen[3],equipped_trace_count;
static uint64_t followup_actor,followup_started;
static unsigned followup_seen[3],followup_count;
static struct { uint32_t size;unsigned char bytes[512]; } refused[8];
static struct { unsigned stage;uint64_t count;uint32_t size; } held_snapshots[8];
static unsigned held_count;
/* Observation only. The already coherent publisher arms two short windows;
   none of these fields participates in source ownership or admission. */
static struct {
    uint64_t controller,id,started;
    unsigned windows,active,attempts,other_logs,body_logs;
} engagement_watch;
void rt_native_action_drain_engagement_observed(uint64_t controller,uint64_t id){
    if(!controller||!id||atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return;
    uint64_t now=plat_now_ms();
    if(engagement_watch.active && now>=engagement_watch.started &&
       now-engagement_watch.started<=2000 && engagement_watch.attempts<64)goto done;
    if(engagement_watch.windows==2)goto done;
    engagement_watch.controller=controller;engagement_watch.id=id;engagement_watch.started=now;
    engagement_watch.windows++;engagement_watch.active=1;engagement_watch.attempts=0;
    engagement_watch.other_logs=engagement_watch.body_logs=0;
done:atomic_flag_clear_explicit(&busy,memory_order_release);
}
static int engagement_tick(uint64_t controller){
    if(!engagement_watch.active||engagement_watch.controller!=controller)return 0;
    uint64_t now=plat_now_ms();
    if(now<engagement_watch.started||now-engagement_watch.started>2000||engagement_watch.attempts==64){
        engagement_watch.active=0;return 0;
    }
    engagement_watch.attempts++;return 1;
}
typedef struct DrainSnapshot {
    unsigned char pool[POOL_BYTES],nodes[PEER_CAPACITY][0x30],object[0x30],frame[XCX_NATIVE_ACTION_BUNDLE_MAX],packed[XCX_NATIVE_ACTION_SOURCE_MAX];
    uint64_t path[PEER_CAPACITY],value,head,count,object_address,buffer;
    uint64_t slots[256],raw_rings[4],session_vector[3],session_peer[2],interface_pair[2];
    unsigned char companion_object[0x30],companion_bytes[0x4e0];
    uint64_t companion_address,companion_buffer;
    uint32_t used,packed_size,frame_size,companion_size;unsigned walked,stage;
    unsigned player_events,enemy_events,counter_events,skipped_player,skipped_enemy,omitted_cancellations,omitted_tail;
} DrainSnapshot;
static int ptr(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x100000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static int scalar(uint64_t p,uint64_t *v){return rd(p,v,8);}
static int pool_identity(uint64_t controller,uint64_t pool,unsigned char *bytes){
    uint64_t global,vt;uint8_t mission;
    return ptr(controller) && ptr(pool) && scalar(MAIN(0x1dfc980),&global) && global==pool &&
        scalar(controller,&vt) && vt==MAIN(0x1c56bc0) && rd(controller+0x10e9,&mission,1) && !mission &&
        rd(pool,bytes,POOL_BYTES) && u64(bytes)==MAIN(0x1c565f0) && u64(bytes+0x10)==controller &&
        bytes[0x98]<=1 && u64(bytes+0xc8)==MAIN(0x1c56650) &&
        u32(bytes+0xe8)==1 && u32(bytes+0xf0)==PEER_CAPACITY &&
        ptr(u64(bytes+0xe0)) && u64(bytes+0xd0)==u64(bytes+0xe0) &&
        u64(bytes+0xd8)==u64(bytes+0xe0)+(uint64_t)PEER_CAPACITY*PEER_STRIDE;
}
static int snapshot(uint64_t controller,uint64_t pool,uint64_t session,
    uint64_t peer,uint64_t peer_control,DrainSnapshot *s){
    memset(s,0,sizeof *s);uint64_t iface,vt;
    s->stage=1;
    if(!pool_identity(controller,pool,s->pool) || !scalar(controller+0x10f8,&iface) || !ptr(iface) ||
       !rd(iface,s->interface_pair,16) || s->interface_pair[0]!=MAIN(0x1c57430) || s->interface_pair[1]!=controller ||
       !scalar(MAIN(0x1c57430)+0x18,&vt) || vt!=MAIN(0x462f14) ||
       !rd(session+0xe8,s->session_vector,24) || !ptr(s->session_vector[0]) ||
       s->session_vector[1]!=s->session_vector[0]+16 || s->session_vector[2]<s->session_vector[1] ||
       s->session_vector[2]-s->session_vector[0]>256 ||
       !rd(s->session_vector[0],s->session_peer,16) || s->session_peer[0]!=peer || s->session_peer[1]!=peer_control ||
       !rd(u64(s->pool+0xd8),&s->used,4) || (s->used&~31u))return 0;
    s->stage=2;unsigned used=0;for(unsigned i=0;i<PEER_CAPACITY;i++)used+=(s->used>>i)&1;
    if(!used || used!=u32(s->pool+0xec) || used!=u64(s->pool+0x30))return 0;
    /* Validate precisely the original lower-bound search, including every
       parent/link it will follow. Allocation bits bind the selected peer value
       to the original fixed block pool, not just a readable tree pointer. */
    s->stage=3;uint64_t node=u64(s->pool+0x20),parent=pool+0x20,candidate=0,lower=0,upper=UINT64_MAX;
    unsigned selected=0;
    while(node){
        if(s->walked>=used || !ptr(node))return 0;
        for(unsigned i=0;i<s->walked;i++)if(s->path[i]==node)return 0;
        unsigned i=s->walked++;s->path[i]=node;
        if(!rd(node,s->nodes[i],sizeof s->nodes[i]) || u64(s->nodes[i]+0x10)!=parent)return 0;
        uint64_t key=u64(s->nodes[i]+0x20);
        if(key<lower || key>upper)return 0;
        parent=node;
        if(key>=UINT64_MAX-1){candidate=node;selected=i;upper=key?key-1:0;node=u64(s->nodes[i]);}
        else {lower=key+1;node=u64(s->nodes[i]+8);}
    }
    if(!candidate || u64(s->nodes[selected]+0x20)!=UINT64_MAX-1)return 0;
    s->stage=4;s->value=u64(s->nodes[selected]+0x28);uint64_t base=u64(s->pool+0xe0);
    if(s->value<base || s->value-base>=(uint64_t)PEER_CAPACITY*PEER_STRIDE ||
       (s->value-base)%PEER_STRIDE || !(s->used&(1u<<((s->value-base)/PEER_STRIDE))) ||
       !rd(s->value,s->slots,sizeof s->slots) || !scalar(s->value+0x800,&s->count) ||
       !scalar(s->value+0x808,&s->head) || !s->count || s->count>2 || s->head>=256 ||
       !rd(s->value+0x10810,s->raw_rings,16) || !rd(s->value+0x20820,s->raw_rings+2,16) ||
       s->raw_rings[0]>8192 || s->raw_rings[1]>=8192 || s->raw_rings[2]>8192 || s->raw_rings[3]>=8192)return 0;
    s->stage=5;for(unsigned i=0;i<256;i++){
        unsigned distance=(i+256-(unsigned)s->head)&255;
        if(distance<s->count ? !ptr(s->slots[i]) : s->slots[i]!=0)return 0;
        if(distance<s->count)for(unsigned j=0;j<i;j++)if(s->slots[j]==s->slots[i])return 0;
    }
    s->stage=6;s->object_address=s->slots[s->head];
    if(!rd(s->object_address,s->object,sizeof s->object) || u64(s->object)!=MAIN(0x1c56610) ||
       u32(s->object+8)!=1 || u64(s->object+0x10) || u64(s->object+0x18)!=UINT64_MAX-1 ||
       u32(s->object+0x20)!=1)return 0;
    s->stage=7;s->buffer=u64(s->object+0x28);s->packed_size=u32(s->object+0x24);
    if(!ptr(s->buffer))return 0;
    /* Larger or unfamiliar heads remain unsupported. At most512 bytes from
       the same proven owned head may be observed for bounded diagnostics. */
    if(s->packed_size<=sizeof s->packed && s->packed_size && !rd(s->buffer,s->packed,s->packed_size))return 0;
    /* Native455d90 packs mode1 and then mode0 into the same peer deque.
       Permit precisely that second owned mode0 object. It is never forwarded;
       original457240 discards both, as the ordinary mode-off path would. */
    if(s->count==2){
        s->stage=8;s->companion_address=s->slots[(s->head+1)&255];
        if(!rd(s->companion_address,s->companion_object,sizeof s->companion_object) ||
           u64(s->companion_object)!=MAIN(0x1c56610) || u32(s->companion_object+8)!=1 ||
           u64(s->companion_object+0x10) || u64(s->companion_object+0x18)!=UINT64_MAX-1 ||
           u32(s->companion_object+0x20))return 0;
        s->companion_size=u32(s->companion_object+0x24);s->companion_buffer=u64(s->companion_object+0x28);
        if(!ptr(s->companion_buffer) || s->companion_buffer==s->buffer ||
           s->companion_size<16 || s->companion_size>sizeof s->companion_bytes ||
           !rd(s->companion_buffer,s->companion_bytes,s->companion_size) ||
           u32(s->companion_bytes)!=s->companion_size || u32(s->companion_bytes+4) ||
           u64(s->companion_bytes+8))return 0;
    }
    s->stage=9;
    return 1;
}
static void trace_snapshot(const DrainSnapshot *s){
    if(!s->count || held_count==8)return;
    for(unsigned i=0;i<held_count;i++)if(held_snapshots[i].stage==s->stage &&
        held_snapshots[i].count==s->count && held_snapshots[i].size==s->packed_size)return;
    held_snapshots[held_count].stage=s->stage;held_snapshots[held_count].count=s->count;
    held_snapshots[held_count++].size=s->packed_size;
    rt_log("native action queue held: ms %llu stage %u count %llu head %llu packed %u object-peer %llx mode %u; already-read diagnostic only, source untouched",
        (unsigned long long)plat_now_ms(),s->stage,(unsigned long long)s->count,(unsigned long long)s->head,
        s->packed_size,(unsigned long long)u64(s->object+0x18),u32(s->object+0x20));
}
/* Parse only bytes already successfully read by the unchanged source snapshot.
   A stage6 mode0 object's +24 size is reported separately, never as body proof. */
static void trace_engagement(const DrainSnapshot *s,const char *where,int result){
    unsigned bytes=s->stage>=8&&s->packed_size<=sizeof s->packed?s->packed_size:0;
    unsigned offset=16,records=0,has14=0,framed=bytes>=16&&u32(s->packed)==bytes&&!u32(s->packed+4);
    while(framed&&offset<bytes){
        if(++records>XCX_NATIVE_ACTION_SOURCE_RECORDS||bytes-offset<8){framed=0;break;}
        uint32_t h=u32(s->packed+offset);unsigned n=((h>>8)&255u)*8u;
        if(n>bytes-offset-8){framed=0;break;}
        const unsigned char *b=s->packed+offset+8;
        if(h==0x20302&&u64(b)==engagement_watch.id&&b[8]==0x14&&!b[9]&&u64(b+16)==1)has14=1;
        offset+=8+n;
    }
    if(!framed||offset!=bytes)has14=0;
    if(has14){if(engagement_watch.body_logs==2)return;engagement_watch.body_logs++;}
    else {if(engagement_watch.other_logs==8)return;engagement_watch.other_logs++;}
    char hex[1025];static const char digits[]="0123456789abcdef";
    unsigned captured=has14?(bytes<512?bytes:512):0;
    for(unsigned i=0;i<captured;i++){hex[2*i]=digits[s->packed[i]>>4];hex[2*i+1]=digits[s->packed[i]&15];}hex[2*captured]=0;
    rt_log("native enemy engagement drain diagnostic: ms %llu window %u tick %u id %llx result %d stage %u reason %s count %llu head %llu object-peer %llx mode %u object-size %u packed-read %u contains14 %u selected %u player-events %u enemy-events %u excluded-player %u excluded-enemy %u raw-counts %llu,%llu hex %s; pre-publication window, already-read bytes only; no enqueue-success inference",
        (unsigned long long)plat_now_ms(),engagement_watch.windows,engagement_watch.attempts,
        (unsigned long long)engagement_watch.id,result,s->stage,where?where:"unspecified",
        (unsigned long long)s->count,(unsigned long long)s->head,(unsigned long long)u64(s->object+0x18),
        u32(s->object+0x20),u32(s->object+0x24),bytes,has14,s->frame_size,s->player_events,s->enemy_events,
        s->skipped_player,s->skipped_enemy,(unsigned long long)s->raw_rings[0],(unsigned long long)s->raw_rings[2],hex);
}
static int contains_player(const DrainSnapshot *s,uint64_t id){
    if(s->packed_size<16 || s->packed_size>sizeof s->packed)return 0;
    unsigned offset=16,count=0;
    while(offset<s->packed_size){
        if(++count>8 || s->packed_size-offset<8)return 0;
        uint32_t header=u32(s->packed+offset);unsigned bytes=((header>>8)&255u)*8u;
        if(bytes>s->packed_size-offset-8)return 0;
        if((header&0xff0000u)==0x20000u && ((header&255u)==2 || (header&255u)==3 || (header&255u)==0x13) &&
           bytes>=8 && u64(s->packed+offset+8)==id)return 1;
        offset+=8+bytes;
    }
    return 0;
}
static int contains_owned_defeat(const DrainSnapshot *s,uint64_t player){
    if(s->stage!=9 || !player || s->packed_size<16 || s->packed_size>sizeof s->packed ||
       u32(s->packed)!=s->packed_size || u32(s->packed+4) || u64(s->packed+8)!=4)return 0;
    unsigned offset=16,records=0,found=0;
    while(offset<s->packed_size){
        if(++records>XCX_NATIVE_ACTION_SOURCE_RECORDS || s->packed_size-offset<8)return 0;
        uint32_t h=u32(s->packed+offset);unsigned n=((h>>8)&255u)*8u;
        if(n>s->packed_size-offset-8)return 0;
        const unsigned char *body=s->packed+offset+8;
        if(h==0x20302 && u64(body)==player && body[8]==0x2f && !body[9])found=1;
        offset+=8+n;
    }
    return found;
}
/* V184 (V183 manual: the guest never received the -1 counter record of its
   player when an enemy died, though the host's own counters dropped): every
   native counter record (header 0x20205) in a host batch, with what happened
   to the batch. Diagnostic only; at most 160 lines. */
static void trace_counters(const unsigned char *p,unsigned size,const char *fate){
    static unsigned reports;
    if(reports>=160 || size<16)return;
    char text[512];int n=0;text[0]=0;unsigned found=0;
    for(unsigned off=16;off+8<=size && n>=0 && (size_t)n<sizeof text;){
        uint32_t h;memcpy(&h,p+off,4);unsigned len=8+((h>>8)&255u)*8u;
        if(len>size-off)break;
        if(h==0x20205 && len==24){
            uint64_t actor;uint32_t cls,delta;memcpy(&actor,p+off+8,8);memcpy(&cls,p+off+16,4);memcpy(&delta,p+off+20,4);
            n+=snprintf(text+n,sizeof text-(size_t)n," %llx/%x/%d",(unsigned long long)actor,cls,(int32_t)delta);found++;
        }
        off+=len;
    }
    if(!found)return;
    reports++;
    rt_log("native action counters: ms %llu %s packed %u counters%s",(unsigned long long)plat_now_ms(),fate,size,text);
}
/* V204 diagnostic (V203 manual: a host batch of enemy events only was refused
   by the enqueue check without a reason): which check, with the frame. */
static void enqueue_refused(unsigned role,unsigned index,unsigned count,const XcxNativeActionSelection *f){
    static unsigned reports;
    if(reports>=48)return;
    reports++;
    unsigned value=0,expected=0;const char *why=xcx_native_session_roster_reason(&value,&expected);
    static const char digits[]="0123456789abcdef";char hex[2*XCX_NATIVE_ACTION_BUNDLE_MAX+1];
    unsigned n=f->size<=XCX_NATIVE_ACTION_BUNDLE_MAX?(unsigned)f->size:0;
    for(unsigned i=0;i<n;i++){hex[2*i]=digits[f->bytes[i]>>4];hex[2*i+1]=digits[f->bytes[i]&15];}hex[2*n]=0;
    rt_log("native action enqueue refused: ms %llu role %u frame %u of %u size %u reason %s value %u expected %u hex %s",
        (unsigned long long)plat_now_ms(),role,index+1,count,(unsigned)f->size,why?why:"?",value,expected,hex);
}
static void trace_refused(const DrainSnapshot *s,const char *why,uint64_t player,uint64_t enemy){
    trace_counters(s->packed,s->packed_size<=sizeof s->packed?s->packed_size:0,why);
    {   /* V266, read-only (V265 session: the batch that held the affinity boss's first records was
           refused with "unsupported action framing" after the eight captures below were used up,
           so its bytes are not in the log): a framing refusal is always shown, eight times. */
        static unsigned framing;
        if(why && strstr(why,"framing") && framing<8 && s->packed_size<=sizeof s->packed){
            framing++;static const char d[]="0123456789abcdef";static char hx[2*512+1];
            unsigned m=s->packed_size<512?s->packed_size:512;
            for(unsigned i=0;i<m;i++){hx[2*i]=d[s->packed[i]>>4];hx[2*i+1]=d[s->packed[i]&15];}hx[2*m]=0;
            rt_log("native action drain: ms %llu framing refusal %u (%s): batch count %llu packed %u hex %s; read-only",
                (unsigned long long)plat_now_ms(),framing,why,(unsigned long long)s->count,s->packed_size,hx);
        }
    }
    /* A single exact defeat head survives the ordinary trace cap. This uses
       only the owned, repeated snapshot already obtained by the caller. */
    int defeat=contains_owned_defeat(s,player);
    if(defeat?defeat_refused:(refusal_count==8 || (!contains_player(s,player) && (!enemy || !contains_player(s,enemy)))))return;
    unsigned n=s->packed_size<=sizeof s->packed?s->packed_size:0;
    if(n>sizeof refused[0].bytes)n=sizeof refused[0].bytes;   /* logged bytes stay at 512 */
    unsigned capture=9;
    if(defeat)defeat_refused=1;
    else {
        for(unsigned i=0;i<refusal_count;i++)if(refused[i].size==s->packed_size && !memcmp(refused[i].bytes,s->packed,n))return;
        refused[refusal_count].size=s->packed_size;memcpy(refused[refusal_count++].bytes,s->packed,n);
        capture=refusal_count;
    }
    static const char digits[]="0123456789abcdef";char hex[1025];
    for(unsigned i=0;i<n;i++){hex[2*i]=digits[s->packed[i]>>4];hex[2*i+1]=digits[s->packed[i]&15];}hex[2*n]=0;
    rt_log("native action drain refused: ms %llu capture %u peer -2 packed %u captured %u reason %s hex %s; exact owned queue head, untouched by bridge",
        (unsigned long long)plat_now_ms(),capture,s->packed_size,n,why,hex);
}
static void trace_equipped_source(const DrainSnapshot *s,unsigned role,uint64_t player,const char *why){
    /* Capture the first new-Art group even when early exploration has used
       the ordinary refusal trace budget or the host selects other records.
       Only inspect the caller's two matching, currently owned snapshots.
       One partial and one marked group per slot bounds output to six lines. */
    if(s->stage!=9 || !player || equipped_trace_count==6 || s->packed_size<16 ||
       s->packed_size>sizeof s->packed || u32(s->packed)!=s->packed_size ||
       u32(s->packed+4) || u64(s->packed+8)!=4)return;
    unsigned offset=16,count=0,slots=0,pending=0,marked=0;
    while(offset<s->packed_size){
        if(++count>XCX_NATIVE_ACTION_SOURCE_RECORDS || s->packed_size-offset<8)return;
        uint32_t h=u32(s->packed+offset);unsigned n=((h>>8)&255u)*8u;
        if(n>s->packed_size-offset-8)return;
        const unsigned char *body=s->packed+offset+8;
        if(h==0x20302 && u64(body)==player){
            uint16_t event=0;memcpy(&event,body+8,2);uint64_t index=u64(body+16);
            if(event==0x2c){if(index==0)pending|=1;else if(index==1)pending|=2;else if(index==6)pending|=4;slots|=pending;}
            if(event==0x7b){marked|=pending;pending=0;}
        }
        offset+=8+n;
    }
    if(offset!=s->packed_size || !slots)return;
    /* Arm only from the already coherent new-Art source. This diagnostic
       state never changes source selection, transport or native execution. */
    if(followup_actor!=player){
        followup_actor=player;followup_started=plat_now_ms();
        memset(followup_seen,0,sizeof followup_seen);followup_count=0;
    }
    unsigned fresh=0;
    for(unsigned i=0;i<3;i++)if((slots&(1u<<i)) && !(equipped_trace_seen[i]&(marked&(1u<<i)?2u:1u)))fresh|=1u<<i;
    if(!fresh)return;
    for(unsigned i=0;i<3;i++)if(fresh&(1u<<i))equipped_trace_seen[i]|=marked&(1u<<i)?2u:1u;
    equipped_trace_count++;
    static const char digits[]="0123456789abcdef";char hex[1025];
    unsigned shown=s->packed_size<512?s->packed_size:512;   /* hex holds 512 bytes */
    for(unsigned i=0;i<shown;i++){hex[2*i]=digits[s->packed[i]>>4];hex[2*i+1]=digits[s->packed[i]&15];}
    hex[2*shown]=0;
    rt_log("native equipped Arts source: ms %llu capture %u role %u actor-id %llx slot-mask %u marked-mask %u heads %llu packed %u selected %u reason %s hex %s; owned repeated snapshot only, no new event permission",
        (unsigned long long)plat_now_ms(),equipped_trace_count,role,(unsigned long long)player,fresh,marked,
        (unsigned long long)s->count,s->packed_size,s->frame_size,why?why:"selected",hex);
}
static void trace_followup_source(const DrainSnapshot *s,unsigned role,uint64_t player,const char *why){
    /* The ordinary trace budget can be exhausted before weapon cleanup.
       Record each auxiliary event's first partial/marked source only, using
       the same two owned snapshots. Six lines maximum, no additional reads. */
    uint64_t now=plat_now_ms();
    if(s->stage!=9 || !player || player!=followup_actor || followup_count==6 ||
       now<followup_started || now-followup_started>10000 || s->packed_size<16 ||
       s->packed_size>sizeof s->packed || u32(s->packed)!=s->packed_size ||
       u32(s->packed+4) || u64(s->packed+8)!=4)return;
    unsigned offset=16,count=0,events=0,pending=0,marked=0;
    while(offset<s->packed_size){
        if(++count>XCX_NATIVE_ACTION_SOURCE_RECORDS || s->packed_size-offset<8)return;
        uint32_t h=u32(s->packed+offset);unsigned n=((h>>8)&255u)*8u;
        if(n>s->packed_size-offset-8)return;
        const unsigned char *body=s->packed+offset+8;
        if(h==0x20302 && u64(body)==player){
            uint16_t event=0;memcpy(&event,body+8,2);
            if(event==0x19)pending|=1;else if(event==0x5f)pending|=2;else if(event==0x70)pending|=4;
            events|=pending;
            if(event==0x7b){marked|=pending;pending=0;}
        }
        offset+=8+n;
    }
    if(offset!=s->packed_size || !events)return;
    unsigned fresh=0;
    for(unsigned i=0;i<3;i++)if((events&(1u<<i)) && !(followup_seen[i]&(marked&(1u<<i)?2u:1u)))fresh|=1u<<i;
    if(!fresh)return;
    for(unsigned i=0;i<3;i++)if(fresh&(1u<<i))followup_seen[i]|=marked&(1u<<i)?2u:1u;
    followup_count++;
    static const char digits[]="0123456789abcdef";char hex[1025];
    unsigned shown=s->packed_size<512?s->packed_size:512;   /* hex holds 512 bytes */
    for(unsigned i=0;i<shown;i++){hex[2*i]=digits[s->packed[i]>>4];hex[2*i+1]=digits[s->packed[i]&15];}
    hex[2*shown]=0;
    rt_log("native Arts followup source: ms %llu capture %u role %u actor-id %llx auxiliary-mask %u marked-mask %u heads %llu packed %u selected %u excluded-player %u reason %s hex %s; owned cached bytes only, bits0/1/2 are19/5f/70, no new event permission",
        (unsigned long long)now,followup_count,role,(unsigned long long)player,fresh,marked,
        (unsigned long long)s->count,s->packed_size,s->frame_size,s->skipped_player,why?why:"selected",hex);
}
/* Preserve complete known records, including the native terminal7b marker,
   in their original order. Other subjects and
   companion record types keep the ordinary mode-off discard behavior. An
   unfamiliar event for this player refuses the whole visual batch, so omitted
   player actions cannot silently change the meaning of a later basic attack. */
static const char *select_actions(DrainSnapshot *s,uint64_t player,uint64_t other,uint64_t enemy){
    int relaxed=xcx_native_action_relaxed();
    /* V324: the batch may be as large as our copy of it and hold as many
       records as the shared walker allows (coop_native_action_select.h);
       the bounds were 512 bytes and 8 records, and the original's batch
       for a party of four boarding has 12 records in 368 bytes. */
    if(!s->count || s->count>2 || s->packed_size<16 || s->packed_size>sizeof s->packed ||
       u32(s->packed)!=s->packed_size || u32(s->packed+4) || u64(s->packed+8)!=4)
        return "unsupported packed action batch";
    unsigned offset=16,records=0,selected=0,out=24;
    memcpy(s->frame+8,s->packed,16);
    while(offset<s->packed_size){
        if(++records>XCX_NATIVE_ACTION_SOURCE_RECORDS || s->packed_size-offset<8)return "unsupported action framing";
        uint32_t header=u32(s->packed+offset);unsigned bytes=((header>>8)&255u)*8u;
        if(bytes>s->packed_size-offset-8)return "unsupported action framing";
        const unsigned char *body=s->packed+offset+8;
        int keep=0;
        if((header&0xff0000u)==0x20000u && (header&255u)==3){
            if(bytes<8)return "short native target record";
            if(u64(body)==player || (relaxed && u64(body)==other)){
                /* Several shared enemies: any host-namespace target that is
                   neither player (the receiver resolves it). */
                uint64_t target=u64(body+8);
                int shared=xcx_native_enemy_slots()>1 && (target>>48)==1 && target!=player && target!=other;
                if(header!=0x20203 || (target && target!=enemy && !shared))return "player target outside owned enemy";
                keep=1;
            }
        }else if((header&0xff0000u)==0x20000u && (header&255u)==2){
            if(bytes<8)return "short native actor event";
            if(u64(body)==player || (relaxed && u64(body)==other)){
                uint16_t event=0;if(bytes>=10)memcpy(&event,body+8,2);
                uint16_t movement=0;if(bytes>=12)memcpy(&movement,body+10,2);
                uint64_t parameter=bytes>=24?u64(body+16):UINT64_MAX;
                if(header!=0x20302 || (!xcx_native_action_relaxed() && !((event==0x2c && (xcx_native_action_is_equipped_arts(parameter) || parameter==8 || parameter==9)) ||
                    (event==1 && !parameter && movement!=UINT16_MAX) ||
                    (event==0x2f && !parameter && movement!=UINT16_MAX) ||
                    ((event==0x17 || event==0x1b || event==0x38) && !parameter && movement!=UINT16_MAX) ||
                    ((event==0x19 || event==0x70) && !parameter) ||
                    (event==0x5f && parameter==2) ||
                    (event==0x7b && !parameter))))
                    return "unsupported local player event";
                keep=1;
            }
        }
        if(keep){
            if(++selected>XCX_NATIVE_ACTION_EVENTS || 8+bytes>sizeof s->frame-out)
                return "selected action batch too large";
            memcpy(s->frame+out,s->packed+offset,8+bytes);out+=8+bytes;
        }
        offset+=8+bytes;
    }
    if(offset!=s->packed_size || !selected)return "no supported local player action";
    uint32_t packed=out-8;memcpy(s->frame+8,&packed,4);s->frame_size=out;
    XcxNativeActionFrame frame;
    if(!xcx_native_action_frame_decode_any(s->frame,s->frame_size,&frame)){
        size_t trimmed=s->frame_size;unsigned omitted=xcx_native_action_frame_trim_defeat_tail(s->frame,&trimmed);
        if(!omitted)return "unsupported action frame";
        s->frame_size=trimmed;s->omitted_tail=omitted;
    }
    return NULL;
}
static const char *select_current(DrainSnapshot *s,uint64_t player,uint64_t other,uint64_t enemy,int enemies){
    if(!enemies)return select_actions(s,player,other,enemy);
    XcxNativeActionSelection selected;const char *why=NULL;
    if(!xcx_native_action_select_counters(s->packed,s->packed_size,player,other,enemy,&selected,&why))return why;
    memcpy(s->frame,selected.bytes,selected.size);s->frame_size=selected.size;
    s->player_events=selected.player_events;s->enemy_events=selected.enemy_events;
    s->counter_events=selected.counter_events;
    s->skipped_player=selected.skipped_player;s->skipped_enemy=selected.skipped_enemy;
    s->omitted_cancellations=selected.omitted_cancellations;return NULL;
}
static int drain_one(Cpu *c,uint64_t controller){
    const char *mode=cfg_get("XCX_NATIVE_ACTIONS"),*combat=cfg_get("XCX_NATIVE_COMBAT"),
        *role=cfg_get("XCX_NATIVE_SESSION"),*custom=cfg_get("XCX_COOP_MODE");
    if(!mode || strcmp(mode,"basic") || !combat || strcmp(combat,"living") ||
       !role || (strcmp(role,"host") && strcmp(role,"guest")) || !custom || strcmp(custom,"off") ||
       !c || c!=kern_cpu() || atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    int result=0,locked=0;Cpu saved=*c;uint64_t pool;unsigned char initial[POOL_BYTES];void *scratch=NULL;size_t scratch_size=0;
    XcxNativePlayerCombatBinding p,after_p;XcxNativeEnemyCombatBinding e,after_e;XcxLocalBackendStatus backend={0};
    DrainSnapshot before={0},after;XcxNativeActionFrame frame;XcxNativeEnqueueTicket ticket={0};const char *why=NULL;
    unsigned local=!strcmp(role,"host")?1:2;
    int diagnostic=engagement_tick(controller);const char *where="initial player binding";
    const char *enemy_mode=cfg_get("XCX_NATIVE_ENEMY_ACTIONS");
    int enemies=local==1&&enemy_mode&&!strcmp(enemy_mode,"reserved");
    if(!xcx_native_player_flow_combat_binding(c,&p) || p.role!=local || p.controller!=controller)goto done;
    xcx_native_action_bundle_set_players(p.local_id,p.remote_id);
    where="initial enemy binding";
    /* V216 (V215 manual: the guest's copy of the host's Skell kept its parked
       pose; the host's boarding action, event 0x3d, was produced and
       published but no action batch was ever drained - this drain needed a
       shared enemy, and the test area has none). A player's own action batch
       is the original sender's whether or not an enemy is shared: in
       passthrough, with no enemy binding, the batch is selected for the two
       players only (no enemy id, no enemy groups). */
    int have_enemy=(local==1?xcx_native_enemies_combat_binding(c,&e):xcx_native_enemy_receive_combat_binding(c,&e)) &&
       e.ready && e.controller==controller && e.session==p.session;
    if(!have_enemy) {
        if(!xcx_native_passthrough())goto done;
        memset(&e,0,sizeof e);enemies=0;
    }
    where="initial backend status";
    if(!xcx_local_backend_status(&backend) || backend.faulted || backend.retired)goto done;
    where="initial native pool identity";
    if(!scalar(MAIN(0x1dfc980),&pool) || !pool_identity(controller,pool,initial))goto done;
    /* Match the original457900 mutex bracket. No ownership or mode flag edits. */
    if(initial[0x98]){rt_call(c,MAIN(0x17322b0),1,pool+0x78);locked=1;*c=saved;rt_fpcr_sync(c);}
    where="source snapshot";
    if(!snapshot(controller,pool,p.session,backend.peer.object,backend.peer.control,&before)){
        trace_snapshot(&before);goto done;
    }
    where="native mutex identity changed";
    if(before.pool[0x98]!=initial[0x98])goto done;
    why=select_current(&before,p.local_id,p.remote_id,e.id,enemies);
    /* V218 (V217 manual and publish tally: a driven Skell publishes its own
       action records - boarding 3d, the 7b boundary, target and movement
       events - under the Skell object's id in the same batches as its
       pilot's, and this drain forwarded only the pilot's; the other game's
       copy of the Skell kept its parked pose). In passthrough the local
       Skell's records of the same batch follow as their own reliable frame
       (the admission frames one actor per message). A batch that names only
       the Skell is sent as that frame alone. Not with a host enemy batch
       (the counter-aware selection; Skell combat is not established). */
    static XcxNativeActionSelection skell_selection;
    uint64_t skell=(!enemies && xcx_native_passthrough())?xcx_native_skell_local_id():0;
    int skell_frame=skell && skell!=p.local_id && skell!=p.remote_id && before.packed_size<=sizeof before.packed &&
        xcx_native_action_select_actor(before.packed,before.packed_size,skell,&skell_selection,NULL);
    /* V324 (run native-auto-v323-20261125-081909: the host's two followers
       boarded, the original put their boarding records, event 0x3d under
       the follower objects' and their Skell objects' ids, into one batch
       of 12 records, and nothing of it reached the guest, whose copies
       stayed on foot beside parked Skells). The original publishes a
       follower object's action records in the local player's batches once
       the object exists (coop_native_companions.h). Each such source's
       records of the batch follow as their own reliable frame, exactly as
       the driven Skell's do since V218; six sources at most (three
       followers and their Skells). */
    enum { COMPANION_SOURCES=6 };
    static XcxNativeActionSelection companion_selection[COMPANION_SOURCES];
    uint64_t companion_ids[COMPANION_SOURCES];unsigned companion_frames=0;
    unsigned companion_count=(!enemies && xcx_native_passthrough() && local==1)?xcx_native_companions_source_ids(companion_ids,COMPANION_SOURCES):0;
    for(unsigned i=0;i<companion_count && before.packed_size<=sizeof before.packed;i++)
        if(companion_ids[i]!=p.local_id && companion_ids[i]!=p.remote_id && companion_ids[i]!=skell &&
           xcx_native_action_select_actor(before.packed,before.packed_size,companion_ids[i],&companion_selection[companion_frames],NULL)) {
            companion_ids[companion_frames]=companion_ids[i];companion_frames++;
        }
    int player_frame=!why;
    if(why && (skell_frame || companion_frames) && !strcmp(why,"no supported local player action"))why=NULL;
    if(why){skell_frame=0;companion_frames=0;}
    struct { const unsigned char *bytes;size_t size; } out[2+COMPANION_SOURCES];unsigned outs=0;
    if(player_frame){out[outs].bytes=before.frame;out[outs].size=before.frame_size;outs++;}
    if(skell_frame){out[outs].bytes=skell_selection.bytes;out[outs].size=skell_selection.size;outs++;}
    for(unsigned i=0;i<companion_frames;i++){out[outs].bytes=companion_selection[i].bytes;out[outs].size=companion_selection[i].size;outs++;}
    /* Every frame is admitted before any is sent. */
    for(unsigned i=0;!why && i<outs;i++){
        XcxNativeActionFrame other;
        int counters=!i && player_frame && (before.enemy_events || before.counter_events);
        if(!counters && !xcx_native_action_frame_decode_any(out[i].bytes,out[i].size,i?&other:&frame))why="unsupported action frame";
        else if(!xcx_native_session_roster_enqueue_prepare(controller,p.session,backend.peer.object,backend.peer.control,
                local,3-local,out[i].bytes,out[i].size,rd,&ticket))why="reliable enqueue or action authority refused";
        /* V255: the bound was the size of our copy of the original send queue; passthrough makes no copy. */
        else if(!i && !xcx_native_passthrough() && ticket.count+outs>XCX_NATIVE_ROSTER_TX_MESSAGES)why="reliable capacity for the player and Skell frames";
    }
    where=why?why:"post-selection source coherence";
    if(!xcx_native_player_flow_combat_binding(c,&after_p) || memcmp(&p,&after_p,sizeof p) ||
       (have_enemy && (!(local==1?xcx_native_enemies_combat_binding(c,&after_e):xcx_native_enemy_receive_combat_binding(c,&after_e)) ||
        memcmp(&e,&after_e,sizeof e))) ||
       !snapshot(controller,pool,p.session,backend.peer.object,backend.peer.control,&after))goto done;
    (void)select_current(&after,p.local_id,p.remote_id,e.id,enemies);
    if(memcmp(&before,&after,sizeof before))goto done;
    trace_equipped_source(&before,local,p.local_id,why);
    trace_followup_source(&before,local,p.local_id,why);
    if(why){trace_refused(&before,why,p.local_id,enemies?e.id:0);goto done;}
    uint64_t native=0;unsigned sent=0;
    for(unsigned i=0;i<outs;i++){
        /* The first frame keeps the admission above (nothing was sent since).
           A later frame is admitted again against the queue the earlier one
           changed; if that refuses, the frames already sent stand and the
           batch is still consumed once, so nothing is sent twice. */
        if(i && !xcx_native_session_roster_enqueue_prepare(controller,p.session,backend.peer.object,backend.peer.control,
                local,3-local,out[i].bytes,out[i].size,rd,&ticket)){
            static unsigned reports;
            if(reports<16){reports++;unsigned value=0,expected=0;const char *reason=xcx_native_session_roster_reason(&value,&expected);
                rt_log("native action drain: ms %llu role %u the Skell frame (%u bytes) was not sent after the player frame: %s value %u expected %u",
                    (unsigned long long)plat_now_ms(),local,(unsigned)out[i].size-8,reason?reason:"?",value,expected);}
            break;
        }
        where="scratch allocation";
        scratch_size=out[i].size-8;scratch=mem_kernel_alloc(scratch_size,16);
        if(!scratch){if(i)break;goto done;}
        memcpy(scratch,out[i].bytes+8,scratch_size);
        where="native send or post-send source coherence";
        native=rt_call(c,MAIN(0x45d694),5,controller,UINT64_MAX-1,UINT64_C(1),
            (uint64_t)(uintptr_t)scratch,(uint64_t)scratch_size);
        mem_kernel_free(scratch,scratch_size);scratch=NULL;
        /* The native reliable sender copies synchronously. Once attempted, an
           uncertain handoff closes the session rather than retrying this source. */
        if(native || !snapshot(controller,pool,p.session,backend.peer.object,backend.peer.control,&after)){result=-1;goto done;}
        (void)select_current(&after,p.local_id,p.remote_id,e.id,enemies);
        if(memcmp(&before,&after,sizeof before)){result=-1;goto done;}
        where="exact native TX append confirmation";
        if(!xcx_native_session_roster_enqueue_confirm(controller,p.session,backend.peer.object,backend.peer.control,
            local,3-local,out[i].bytes,out[i].size,rd,&ticket)){result=-1;goto done;}
        sent++;
    }
    where="original whole-source cleanup";
    rt_call(c,MAIN(0x457240),2,pool,UINT64_MAX-1);
    uint64_t counts[2],slot;
    if(!rd(before.value+0x800,counts,sizeof counts) || counts[0] || counts[1]!=((before.head+before.count)&255) ||
       !scalar(before.value+8*before.head,&slot) || slot)result=-1;
    else if(before.count==2 && (!scalar(before.value+8*((before.head+1)&255),&slot) || slot))result=-1;
    else result=1;
    if(player_frame && trace_count<128){trace_count++;rt_log("native action drain: ms %llu trace %u role %u peer -2 actor-id %llx target-id %llx packed %u selected %u events %u first-event %x native-result %llu consumed %d heads %llu enemy-records %u counter-records %u excluded-player %u excluded-enemy %u deferred-cancellations %u; original reliable handoff only, mode0 companion discarded, no rendered-action or damage receipt",
        (unsigned long long)plat_now_ms(),trace_count,local,(unsigned long long)p.local_id,(unsigned long long)e.id,
        before.packed_size,before.frame_size-8,(before.enemy_events||before.counter_events)?before.player_events+before.enemy_events+before.counter_events:frame.count,
        (before.enemy_events||before.counter_events)?0u:(unsigned)frame.events[0].event,(unsigned long long)native,result,(unsigned long long)before.count,
        before.enemy_events,before.counter_events,before.skipped_player,before.skipped_enemy,before.omitted_cancellations);}
    /* V218: the Skell frame of the same batch. */
    if(result==1 && skell_frame && sent==outs){
        static unsigned skell_traces;XcxNativeActionFrame f;
        if(skell_traces<96 && xcx_native_action_frame_decode_any(skell_selection.bytes,skell_selection.size,&f)){skell_traces++;
            rt_log("native action drain: ms %llu Skell frame role %u actor-id %llx records %u bytes %u first-event %x %s; the driven Skell's own records of the same batch, original reliable handoff",
                (unsigned long long)plat_now_ms(),local,(unsigned long long)skell,f.count,(unsigned)skell_selection.size-8,
                f.count?(unsigned)f.events[0].event:0u,player_frame?"after the player frame":"alone");}
    }
    /* Name what the selection dropped from the native batch (V71: one
       32-byte record per help-up batch was discarded unseen). */
    unsigned forwarded=16+(player_frame?(unsigned)before.frame_size-24:0)+(skell_frame && sent==outs?(unsigned)skell_selection.size-24:0);
    for(unsigned i=0;i<companion_frames && sent==outs;i++)forwarded+=(unsigned)companion_selection[i].size-24;
    if(result==1 && companion_frames) {
        static unsigned companion_traces;
        if(companion_traces<48){companion_traces++;
            rt_log("native action drain: ms %llu companion frames role %u: %u source(s) of this batch (first id %llx, %u record(s)); sent %u of %u frame(s); the follower objects' own records, original reliable handoff",
                (unsigned long long)plat_now_ms(),local,companion_frames,(unsigned long long)companion_ids[0],companion_selection[0].count,sent,outs);}
    }
    if(result==1 && before.packed_size>forwarded){
        static unsigned dropped_count;
        if(dropped_count<96){
            dropped_count++;static const char digits[]="0123456789abcdef";char hex[1025];
            unsigned n=before.packed_size<512?before.packed_size:512;
            for(unsigned i=0;i<n;i++){hex[2*i]=digits[before.packed[i]>>4];hex[2*i+1]=digits[before.packed[i]&15];}hex[2*n]=0;
            rt_log("native action drain dropped records: ms %llu role %u packed %u selected %u hex %s; diagnostic only",
                (unsigned long long)plat_now_ms(),local,before.packed_size,forwarded,hex);
        }
    }
done:
    if(diagnostic)trace_engagement(&before,where,result);
    if(scratch)mem_kernel_free(scratch,scratch_size);
    if(locked)rt_call(c,MAIN(0x17322c0),1,pool+0x78);
    *c=saved;rt_fpcr_sync(c);atomic_flag_clear_explicit(&busy,memory_order_release);return result;
}
/* Milestone 1 step 2, host reserved enemy actions with several shared
   enemies: one native batch may name each of them. Each enemy's group (with
   its counters) is its own reliable frame, the player group and the players'
   counters travel with the first; every frame is admitted before any is sent,
   then sent and confirmed in order, and the whole source is cleaned once. */
/* V241: a shared enemy for the drain is a living one, or in passthrough the
   same enemy at HP 0 until its slot retires (coop_native_enemies.c). Its last
   records, the death event among them, are original records like the others. */
static unsigned dying_frames;
static int shared_enemy_binding(Cpu *c,XcxNativeEnemyCombatBinding *e,int *dying){
    if(dying)*dying=0;
    if(xcx_native_enemies_combat_binding(c,e))return 1;
    if(xcx_native_passthrough() && xcx_native_enemies_dying_binding(c,e)){if(dying)*dying=1;return 1;}
    return 0;
}
/* V272: an id of the host's enemy namespace that has a slot and is not among
   the enemies bound for this drain. */
static const uint64_t *drain_bound_ids;static unsigned drain_bound_count;
static int drain_enemy_waits(uint64_t id){
    if((id>>48)!=1 || xcx_native_enemy_slot_of_id(id)<0)return 0;
    for(unsigned i=0;i<drain_bound_count;i++)if(drain_bound_ids[i]==id)return 0;
    return 1;
}
static int drain_shared(Cpu *c,uint64_t controller,unsigned *bound){
    const char *mode=cfg_get("XCX_NATIVE_ACTIONS"),*combat=cfg_get("XCX_NATIVE_COMBAT"),
        *role=cfg_get("XCX_NATIVE_SESSION"),*custom=cfg_get("XCX_COOP_MODE");
    if(!mode || strcmp(mode,"basic") || !combat || strcmp(combat,"living") ||
       !role || strcmp(role,"host") || !custom || strcmp(custom,"off") ||
       !c || c!=kern_cpu() || atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    int result=0,locked=0;Cpu saved=*c;uint64_t pool;unsigned char initial[POOL_BYTES];
    XcxNativePlayerCombatBinding p,after_p;XcxLocalBackendStatus backend={0};
    static DrainSnapshot before,after;const char *why=NULL;
    /* V224: and the local Skell's frame. V242: and the further groups of an
       enemy whose records of one batch exceed one group (its death batch). */
    enum { MORE_GROUPS=24 };
    static XcxNativeActionSelection frames[XCX_NATIVE_ENEMY_SLOTS+1+MORE_GROUPS+6];unsigned more_groups=0;
    XcxNativeEnemyCombatBinding e[XCX_NATIVE_ENEMY_SLOTS],after_e;uint64_t ids[XCX_NATIVE_ENEMY_SLOTS];
    unsigned slot_of[XCX_NATIVE_ENEMY_SLOTS],n=0,count=0;XcxNativeEnqueueTicket ticket={0};
    unsigned char is_dying[XCX_NATIVE_ENEMY_SLOTS];unsigned dying_selected=0;uint64_t dying_id=0;
    memset(&before,0,sizeof before);
    int diagnostic=engagement_tick(controller);const char *where="initial player binding";
    if(!xcx_native_player_flow_combat_binding(c,&p) || p.role!=1 || p.controller!=controller)goto done;
    xcx_native_action_bundle_set_players(p.local_id,p.remote_id);
    where="initial enemy bindings";
    for(unsigned s=0;s<xcx_native_enemy_slots();s++){
        if(!xcx_native_enemy_slot_active(s))continue;
        unsigned previous=xcx_native_enemy_slot_select(s);
        int dying=0;
        int ok=shared_enemy_binding(c,&e[n],&dying) && e[n].ready && e[n].controller==controller && e[n].session==p.session;
        xcx_native_enemy_slot_select(previous);
        if(ok){ids[n]=e[n].id;slot_of[n]=s;is_dying[n]=(unsigned char)dying;n++;}
    }
    *bound=n;
    if(!n)goto done;
    where="initial backend status";
    if(!xcx_local_backend_status(&backend) || backend.faulted || backend.retired)goto done;
    where="initial native pool identity";
    if(!scalar(MAIN(0x1dfc980),&pool) || !pool_identity(controller,pool,initial))goto done;
    if(initial[0x98]){rt_call(c,MAIN(0x17322b0),1,pool+0x78);locked=1;*c=saved;rt_fpcr_sync(c);}
    where="source snapshot";
    if(!snapshot(controller,pool,p.session,backend.peer.object,backend.peer.control,&before)){
        trace_snapshot(&before);goto done;
    }
    where="native mutex identity changed";
    if(before.pool[0x98]!=initial[0x98])goto done;
    /* V272: a batch that names a shared enemy this host has adopted into a
       slot but that is not bound yet (its actor is still starting: the boss
       of the V271 session was adopted, its batch came, and it was called
       ready three log lines later) is left queued, for the same bounded time
       as in rt_native_action_drain: selecting now would send the groups of
       the bound enemies, consume the batch and lose that enemy's records,
       its battle start among them. */
    if(xcx_native_passthrough() && before.packed_size<=sizeof before.packed) {
        static uint64_t waiting_since;uint64_t now=plat_now_ms();
        drain_bound_ids=ids;drain_bound_count=n;
        int waits=xcx_native_drain_batch_waits(before.packed,before.packed_size,drain_enemy_waits);
        drain_bound_ids=NULL;drain_bound_count=0;
        if(!waits)waiting_since=0;
        else {
            if(!waiting_since)waiting_since=now?now:1;
            if(now-waiting_since<XCX_DRAIN_SHARED_WAIT) {
                static unsigned notes;
                if(notes<16){notes++;rt_log("native action drain: ms %llu role 1 the batch (%u bytes) names an adopted shared enemy that is not bound yet; it stays queued",
                    (unsigned long long)now,before.packed_size);}
                where="batch names a shared enemy that is not bound yet";goto done;
            }
        }
    }
    if(!before.count || before.count>2)why="unsupported packed action batch";
    for(unsigned k=0;!why && k<n;k++){
        const char *w=NULL;
        if(!xcx_native_action_select_shared(before.packed,before.packed_size,p.local_id,p.remote_id,ids,n,k,!count,&frames[count],&w)){
            if(w && !strcmp(w,"no complete supported native action group"))continue;
            why=w?w:"unsupported native action selection";break;
        }
        XcxNativeActionFrame frame;
        if(!frames[count].enemy_events && !frames[count].counter_events &&
           !xcx_native_action_frame_decode_any(frames[count].bytes,frames[count].size,&frame)){why="unsupported action frame";break;}
        if(is_dying[k]){dying_selected++;dying_id=ids[k];}
        count++;
        /* V242: the rest of this enemy's records, 8 at a time, in order. */
        /* V247: the first group may hold fewer than 8 of them (it also carries the players' records). */
        for(unsigned skip=frames[count-1].enemy_taken;frames[count-1].enemy_more && more_groups<MORE_GROUPS;){
            const char *w2=NULL;
            if(!xcx_native_action_select_shared_more(before.packed,before.packed_size,p.local_id,p.remote_id,ids,n,k,skip,&frames[count],&w2))break;
            if(!frames[count].enemy_taken)break;
            skip+=frames[count].enemy_taken;
            more_groups++;if(is_dying[k])dying_selected++;
            count++;
        }
    }
    /* V224 (V222 manual: after a fast travel into an area with shared
       enemies the host boarded again and the guest saw the pilot disappear
       while the host's Skell stayed in its parked pose; the host log has 126
       shared drains after the warp and not one Skell frame, and its record
       tally counts the Skell's records as dropped). A driven Skell publishes
       its own action records under its object's id in the same batches
       (V218). The players' drain forwards them as their own reliable frame,
       and so does the guest in every situation; this host drain, which runs
       whenever a shared enemy is bound, kept only the players' and the
       enemies' groups. The local Skell's records of the batch now follow as
       one more frame, after the enemy frames. A Skell frame the admission
       refuses is left out as before; it never holds the other frames. */
    /* V324: the host's follower objects' records of the batch, one frame per
       source, before the Skell frame (see the players' drain above). Like
       the Skell frame they never hold the enemy frames. */
    unsigned companion_frames=0;
    if(!why && xcx_native_passthrough() && before.packed_size<=sizeof before.packed) {
        uint64_t source[6];unsigned sources=xcx_native_companions_source_ids(source,6);
        for(unsigned i=0;i<sources;i++) {
            XcxNativeActionFrame f;XcxNativeEnqueueTicket probe={0};
            if(source[i]==p.local_id || source[i]==p.remote_id ||
               !xcx_native_action_select_actor(before.packed,before.packed_size,source[i],&frames[count],NULL))continue;
            if(xcx_native_action_frame_decode_any(frames[count].bytes,frames[count].size,&f) &&
               xcx_native_session_roster_enqueue_prepare(controller,p.session,backend.peer.object,backend.peer.control,
                   1,2,frames[count].bytes,frames[count].size,rd,&probe)){companion_frames++;count++;}
        }
    }
    int skell_frame=0;uint64_t skell=xcx_native_passthrough()?xcx_native_skell_local_id():0;
    if(!why && skell && skell!=p.local_id && skell!=p.remote_id && before.packed_size<=sizeof before.packed &&
       xcx_native_action_select_actor(before.packed,before.packed_size,skell,&frames[count],NULL)){
        XcxNativeActionFrame f;XcxNativeEnqueueTicket probe={0};
        if(xcx_native_action_frame_decode_any(frames[count].bytes,frames[count].size,&f) &&
           xcx_native_session_roster_enqueue_prepare(controller,p.session,backend.peer.object,backend.peer.control,
               1,2,frames[count].bytes,frames[count].size,rd,&probe)){skell_frame=1;count++;}
        else {
            static unsigned reports;
            if(reports<16){reports++;unsigned value=0,expected=0;const char *reason=xcx_native_session_roster_reason(&value,&expected);
                rt_log("native action drain: ms %llu role 1 the Skell frame (%u bytes) is left out of the shared drain: %s value %u expected %u",
                    (unsigned long long)plat_now_ms(),(unsigned)frames[count].size-8,reason?reason:"?",value,expected);}
        }
    }
    if(!why && !count)why="no complete supported native action group";
    for(unsigned i=0;!why && i<count;i++){
        if(!xcx_native_session_roster_enqueue_prepare(controller,p.session,backend.peer.object,backend.peer.control,
            1,2,frames[i].bytes,frames[i].size,rd,&ticket)){why="reliable enqueue or action authority refused";enqueue_refused(1,i,count,&frames[i]);}
        else if(!i && !xcx_native_passthrough() && ticket.count+count>XCX_NATIVE_ROSTER_TX_MESSAGES)why="reliable capacity for every shared enemy frame";
    }
    where=why?why:"post-selection source coherence";
    if(!xcx_native_player_flow_combat_binding(c,&after_p) || memcmp(&p,&after_p,sizeof p))goto done;
    for(unsigned i=0;i<n;i++){
        unsigned previous=xcx_native_enemy_slot_select(slot_of[i]);
        int same=shared_enemy_binding(c,&after_e,NULL) && !memcmp(&e[i],&after_e,sizeof after_e);
        xcx_native_enemy_slot_select(previous);
        if(!same)goto done;
    }
    if(!snapshot(controller,pool,p.session,backend.peer.object,backend.peer.control,&after) ||
       memcmp(&before,&after,sizeof before))goto done;
    if(why){trace_refused(&before,why,p.local_id,ids[0]);goto done;}
    unsigned skell_sent=0;
    for(unsigned i=0;i<count;i++){
        where="shared enemy frame enqueue";
        if(!xcx_native_session_roster_enqueue_prepare(controller,p.session,backend.peer.object,backend.peer.control,
            1,2,frames[i].bytes,frames[i].size,rd,&ticket)){
            /* V224: the Skell frame is the last one. If the queue the enemy
               frames changed no longer admits it, they stand and the batch
               is consumed once, as in the players' drain (V218). */
            if(i && i>=count-companion_frames-(unsigned)skell_frame){
                static unsigned reports;
                if(reports<16){reports++;unsigned value=0,expected=0;const char *reason=xcx_native_session_roster_reason(&value,&expected);
                    rt_log("native action drain: ms %llu role 1 the Skell frame (%u bytes) was not sent after the shared enemy frames: %s value %u expected %u",
                        (unsigned long long)plat_now_ms(),(unsigned)frames[i].size-8,reason?reason:"?",value,expected);}
                break;
            }
            result=-1;goto done;}
        void *scratch=mem_kernel_alloc(frames[i].size-8,16);if(!scratch){result=i?-1:0;goto done;}
        memcpy(scratch,frames[i].bytes+8,frames[i].size-8);
        uint64_t native=rt_call(c,MAIN(0x45d694),5,controller,UINT64_MAX-1,UINT64_C(1),
            (uint64_t)(uintptr_t)scratch,(uint64_t)frames[i].size-8);
        mem_kernel_free(scratch,frames[i].size-8);
        /* Once attempted, an uncertain handoff closes the session. */
        if(native || !snapshot(controller,pool,p.session,backend.peer.object,backend.peer.control,&after) ||
           memcmp(&before,&after,sizeof before)){result=-1;goto done;}
        if(!xcx_native_session_roster_enqueue_confirm(controller,p.session,backend.peer.object,backend.peer.control,
            1,2,frames[i].bytes,frames[i].size,rd,&ticket)){result=-1;goto done;}
        if(skell_frame && i==count-1)skell_sent=1;
    }
    if(dying_selected && dying_frames<32){dying_frames++;
        /* V242: which of its events left, in order (read-only). */
        char events[200];int en=0;events[0]=0;unsigned records=0;
        for(unsigned i=0;i<count;i++){
            const unsigned char *f=frames[i].bytes;size_t off=24;
            while(off+18<=frames[i].size){
                uint32_t h;memcpy(&h,f+off,4);size_t len=((h>>8)&255u)*8u+8u;
                if((h&0xff0000u)!=0x20000u || len<16 || len>frames[i].size-off)break;
                uint64_t actor;memcpy(&actor,f+off+8,8);
                if(actor==dying_id){records++;
                    if((h&255u)==2 && en>=0 && (size_t)en<sizeof events-8){uint16_t e;memcpy(&e,f+off+16,2);en+=snprintf(events+en,sizeof events-(size_t)en," %x",(unsigned)e);}}
                off+=len;
            }
        }
        rt_log("native action drain: ms %llu role 1 the last records of dying shared enemy %llx were handed on (%u frame(s) of this batch, %u further group(s), %u records, events:%s); original reliable handoff",
            (unsigned long long)plat_now_ms(),(unsigned long long)dying_id,dying_selected,more_groups,records,events);}
    where="original whole-source cleanup";
    rt_call(c,MAIN(0x457240),2,pool,UINT64_MAX-1);
    uint64_t counts[2],slot;
    if(!rd(before.value+0x800,counts,sizeof counts) || counts[0] || counts[1]!=((before.head+before.count)&255) ||
       !scalar(before.value+8*before.head,&slot) || slot)result=-1;
    else if(before.count==2 && (!scalar(before.value+8*((before.head+1)&255),&slot) || slot))result=-1;
    else result=1;
    trace_counters(before.packed,before.packed_size<=sizeof before.packed?before.packed_size:0,
        result==1?"host batch sent (selected frames only)":"host batch handoff uncertain");
    if(trace_count<128){trace_count++;rt_log("native action drain: ms %llu trace %u role 1 shared enemies %u frames %u packed %u consumed %d; one reliable frame per shared enemy, original handoff only",
        (unsigned long long)plat_now_ms(),trace_count,n,count-(unsigned)skell_frame-companion_frames,before.packed_size,result);}
    if(result==1 && companion_frames){static unsigned companion_traces;
        if(companion_traces<48){companion_traces++;
            rt_log("native action drain: ms %llu role 1 companion frames in the shared drain: %u source(s) of this batch; the follower objects' own records, original reliable handoff",
                (unsigned long long)plat_now_ms(),companion_frames);}}
    if(result==1 && skell_sent){
        static unsigned skell_traces;XcxNativeActionFrame f;
        if(skell_traces<96 && xcx_native_action_frame_decode_any(frames[count-1].bytes,frames[count-1].size,&f)){skell_traces++;
            rt_log("native action drain: ms %llu Skell frame role 1 actor-id %llx records %u bytes %u first-event %x after %u shared enemy frame(s); the driven Skell's own records of the same batch, original reliable handoff",
                (unsigned long long)plat_now_ms(),(unsigned long long)skell,f.count,(unsigned)frames[count-1].size-8,
                f.count?(unsigned)f.events[0].event:0u,count-1);}
    }
done:
    if(diagnostic)trace_engagement(&before,where,result);
    if(locked)rt_call(c,MAIN(0x17322c0),1,pool+0x78);
    *c=saved;rt_fpcr_sync(c);atomic_flag_clear_explicit(&busy,memory_order_release);return result;
}
int rt_native_action_drain(Cpu *c,uint64_t controller){
    const char *role=cfg_get("XCX_NATIVE_SESSION"),*enemy_mode=cfg_get("XCX_NATIVE_ENEMY_ACTIONS");
    if(xcx_native_enemy_slots()>1 && role && !strcmp(role,"host") && enemy_mode && !strcmp(enemy_mode,"reserved")) {
        /* V216: with no shared enemy the host's players' batch drains alone.
           V218 (V217 manual: the host log held no drain at all, so its
           boarding and dismount never reached the guest): V216 asked whether
           any slot was active, and slot 0 always is
           (xcx_native_enemy_slot_active), so the host never left the shared
           drain, which ends silently without a bound enemy. The shared drain
           now reports how many shared enemies had a ready binding; with none,
           passthrough drains the players' batch alone. */
        unsigned bound=0;int result=drain_shared(c,controller,&bound);
        /* V272 (user's V271 session native-manual-v271-boss-20261123-203752913-61932:
           the guest saw no attack of the affinity boss again). The boss
           spawned at ms 231043215; the next batch, at 231043706, held the
           combat counters of the host's Skell, the host's player and the
           boss, the boss's events 7a and 14 (battle start), and the Skell's
           records. A shared enemy counts as bound here only while its
           liveness stamps are at most 250 ms old, and the spawn had stalled
           the game for about half a second, so no enemy was bound, the
           players' drain took the batch, sent the Skell's three records and
           discarded the rest ("dropped records ... packed 240 selected 104").
           The battle start is published once. With no shared enemy at all
           the players' batch still drains alone (V216, V218); while shared
           enemies exist but none is bound this instant, the batch is left
           where it is and the shared drain takes it on a later tick. */
        static uint64_t unbound_since;uint64_t now=plat_now_ms();unsigned present=xcx_native_enemies_shared_present();
        if(result || bound || !present)unbound_since=0;
        else if(!unbound_since)unbound_since=now?now:1;
        uint64_t waited=unbound_since && now>=unbound_since?now-unbound_since:0;
        if(xcx_native_drain_players_alone(result,bound,xcx_native_passthrough(),present,waited)) {
            if(present){static unsigned notes;
                if(notes<16){notes++;rt_log("native action drain: ms %llu role 1 no shared enemy bound for %llu ms (%u present); the players' drain takes the batch",
                    (unsigned long long)now,(unsigned long long)waited,present);}}
            result=drain_one(c,controller);
        } else if(!result && !bound) {
            static unsigned notes;
            if(notes<16){notes++;rt_log("native action drain: ms %llu role 1 no shared enemy is bound this instant (%u present); the batch stays queued for the shared drain",
                (unsigned long long)now,present);}
        }
        return result;
    }
    /* Guest (or one slot): one batch concerns one enemy; a refusal leaves the
       batch queued, so it is tried under each shared enemy slot in turn. */
    int result=0,active=0;
    for(unsigned slot=0;slot<xcx_native_enemy_slots() && !result;slot++){
        if(!xcx_native_enemy_slot_active(slot))continue;
        active=1;
        unsigned previous=xcx_native_enemy_slot_select(slot);
        result=drain_one(c,controller);
        xcx_native_enemy_slot_select(previous);
    }
    /* V216: no shared enemy at all - the players' own batch still drains. */
    if(!result && !active && xcx_native_passthrough())result=drain_one(c,controller);
    return result;
}
