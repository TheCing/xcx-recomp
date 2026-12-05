#include <stdio.h>
#define XCX_NATIVE_ENEMY_SPEC_PURE
#include "coop_native_enemy_spec.h"
#undef XCX_NATIVE_ENEMY_SPEC_PURE
#include "coop_native_session_roster.h"
#include "coop_native_session_packet.h"
#include "coop_native_combat.h"
#include "coop_native_action.h"
#include "coop_native_action_bundle.h"
#include "coop_native_enemy_damage.h"
#include "layout.h"
#include <stdlib.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define LIMIT UINT64_C(0x8000000000)
enum { MAX_MESSAGES=XCX_NATIVE_ROSTER_TX_MESSAGES, MAX_MAP=64 };
_Static_assert(XCX_NATIVE_ROSTER_RECORDS==XCX_NATIVE_ROSTER_TX_MESSAGES,
    "a carrier names each queued reliable message at most once (V222)");
typedef struct Message {
    uint64_t address,begin,end,capacity,allocator;
    uint16_t sequence,mask,total,chunk,chunks,full;
    unsigned char header[0x38],data[XCX_NATIVE_METADATA_MAX];
} Message;
typedef struct Queue {
    uint64_t begin,end,head,count,allocator,map[MAX_MAP];
    unsigned char raw[0x40];
    uint16_t next;
    Message messages[MAX_MESSAGES];
} Queue;
typedef struct Snapshot {
    uint64_t session_pair[2],manager_pair[2],adapter_pair[2],child_pair[2],back_pair[2];
    uint64_t manager,child,vector[3],member[2],roster_count,roster_ids[2];
    int64_t session_strong,manager_strong,child_strong,peer_strong;
    Queue tx,rx;
} Snapshot;
typedef struct CounterPrefix {
    unsigned count;
    uint64_t ids[XCX_NATIVE_COMBAT_COUNTER_PREFIX];
    int32_t delta[XCX_NATIVE_COMBAT_COUNTER_PREFIX];
} CounterPrefix;
typedef struct DamagePrefix {
    uint64_t target,amount;
    unsigned count;
} DamagePrefix;
static uint16_t u16(const unsigned char *p) { return (uint16_t)(p[0]|(unsigned)p[1]<<8); }
static uint64_t u64(const unsigned char *p) { uint64_t v;memcpy(&v,p,8);return v; }
static int ptr(uint64_t p) { return p>=0x10000 && p<LIMIT && !(p&7); }
static int rd(XcxNativeSessionRead read,uint64_t p,void *v,size_t n) {
    return p>=0x10000 && p<LIMIT && n<=LIMIT-p && read(p,v,n);
}
static int scalar(XcxNativeSessionRead read,uint64_t p,uint64_t *v) { return rd(read,p,v,8); }
/* Passthrough (experimental, set by the runtime from native_admission): the
   gameplay rules below (message authority, defeat/counter/damage/reservation
   bookkeeping, partial or undecoded message bodies) defer to the original
   receiver. Framing, identity, ACK bounds, native queue invariants and exact
   TX matching are unchanged. Counts overridden decisions for diagnostics. */
static int passthrough(void){if(!xcx_native_roster_passthrough)return 0;xcx_native_roster_passthrough_count++;return 1;}
static int metadata(const Snapshot *s,uint64_t local,uint64_t sender,unsigned phase,
    unsigned retained,uint16_t sequence,const void *bytes,size_t available,size_t total,
    const CounterPrefix *prefix,const DamagePrefix *damage) {
    if(xcx_native_session_metadata(sender,bytes,available,total))return 1;
    /* Supported damage and action frames fit one native reliable packet. Do not
       permit incomplete gameplay bodies into native reassembly storage. */
    if(available!=total)return passthrough();
    if(xcx_native_roster_frame_observer)xcx_native_roster_frame_observer((unsigned)local,phase,sequence,bytes,total);
    XcxNativeCombatContext context={.child=s->child,.child_control=s->child_pair[1],
        .local_peer=local,.sender_peer=sender,.sequence=sequence,.phase=phase,.retained_queue=retained};
    if(prefix) {
        context.counter_prefix_count=prefix->count;
        memcpy(context.counter_prefix_ids,prefix->ids,sizeof prefix->ids);
        memcpy(context.counter_prefix_delta,prefix->delta,sizeof prefix->delta);
    }
    if(damage) {
        context.damage_prefix_target=damage->target;
        context.damage_prefix_amount=damage->amount;
        context.damage_prefix_count=damage->count;
    }
    /* Milestone 1 step 2: each frame concerns one shared enemy. Its owner
       checks compare that enemy's ids, so the frame is admitted under the
       first slot whose bindings accept it (one slot: unchanged). */
    unsigned slots=xcx_native_enemy_slots();
    for(unsigned slot=0;slot<slots;slot++) {
        if(!xcx_native_enemy_slot_active(slot))continue;
        unsigned previous=xcx_native_enemy_slot_select(slot);
        int admitted=xcx_native_combat_admit(&context,bytes,total) || xcx_native_action_admit(&context,bytes,total) ||
            xcx_native_action_bundle_admit(&context,bytes,total) || xcx_native_enemy_damage_admit(&context,bytes,total);
        xcx_native_enemy_slot_select(previous);
        if(admitted)return 1;
    }
    return passthrough();
}
/* Pure scratch arithmetic after admission, in native fresh-sequence order.
   The next authority sees earlier counter changes from this carrier. No
   delivery history or native counter is changed by this projection. */
static int counter_prefix_add(CounterPrefix *prefix,const void *bytes,size_t size) {
    XcxNativeActionBundle bundle;
    if(!xcx_native_action_bundle_decode(bytes,size,&bundle))return 1;
    CounterPrefix next=*prefix;
    for(unsigned i=0;i<bundle.counters.count;i++) {
        const XcxNativeCombatCounterEvent *event=&bundle.counters.events[i];
        unsigned j=0;while(j<next.count&&next.ids[j]!=event->actor_id)j++;
        if(j==next.count) {
            if(next.count==XCX_NATIVE_COMBAT_COUNTER_PREFIX)return 0;
            next.ids[next.count++]=event->actor_id;
        }
        int64_t delta=(int64_t)next.delta[j]+event->delta;
        if(delta< -64||delta>64)return 0;
        next.delta[j]=(int32_t)delta;
    }
    *prefix=next;return 1;
}
/* Earlier complete fresh reverse-damage frames in this carrier have not yet
   created native jobs. Count them once here; old sequences and incomplete
   gameplay never reach this point. Retries start with fresh stack scratch. */
static int damage_prefix_add(DamagePrefix *prefix,const void *bytes,size_t size) {
    XcxNativeCombatFrame frame;
    if(!xcx_native_combat_frame_decode(bytes,size,&frame) ||
       (frame.source_id>>48)!=1 || (frame.target_id>>48)!=2)return 1;
    if(prefix->count>=MAX_MESSAGES || (prefix->count && prefix->target!=frame.target_id) ||
       prefix->amount>(uint64_t)INT32_MAX*MAX_MESSAGES-(uint32_t)frame.amount)return 0;
    prefix->target=frame.target_id;
    prefix->amount+=(uint32_t)frame.amount;
    prefix->count++;
    return 1;
}
/* The native AI has one pending reservation. These are counts of already
   validated immutable envelopes, not an additional delivery/replay ledger. */
static unsigned reservations(const void *bytes,size_t size){
    XcxNativeActionBundle bundle;unsigned count=0;
    if(xcx_native_action_bundle_decode(bytes,size,&bundle))
        for(unsigned i=0;i<bundle.enemy.count;i++)count+=bundle.enemy.events[i].subtype==0x13;
    return count;
}
/* Milestone 1 step 2: each shared enemy's AI has its own one reservation.
   With one slot every reservation counts against the single limit. */
typedef struct Reserved {unsigned n;uint64_t actor[16];unsigned count[16];} Reserved;
static int reserve(Reserved *r,const void *bytes,size_t size){
    XcxNativeActionBundle bundle;
    if(!xcx_native_action_bundle_decode(bytes,size,&bundle))return 1;
    for(unsigned i=0;i<bundle.enemy.count;i++)if(bundle.enemy.events[i].subtype==0x13){
        uint64_t actor=xcx_native_enemy_slots()<=1?0:bundle.enemy.events[i].actor_id;
        unsigned j=0;while(j<r->n&&r->actor[j]!=actor)j++;
        if(j==r->n){if(r->n==16)return 0;r->actor[r->n]=actor;r->count[r->n++]=0;}
        if(++r->count[j]>1)return 0;
    }
    return 1;
}
static int geometry(unsigned total,unsigned *chunk,unsigned *chunks,unsigned *full) {
    if(total<8 || total>XCX_NATIVE_METADATA_MAX)return 0;
    unsigned power=512;while(power<total)power*=2;
    *chunk=power/16;*chunks=(total+*chunk-1)/ *chunk;*full=(1u<<*chunks)-1;
    return 1;
}
/* Native deque map entries contain16 TX records (stride1b8), or73 RX
   records (stride38). Native scans also dereference the end-position block. */
static int queue(XcxNativeSessionRead read,uint64_t base,int tx,Queue *q) {
    if(!rd(read,base+0x18,q->raw,sizeof q->raw) || !rd(read,base+0x10,&q->next,2))return 0;
    q->begin=u64(q->raw+8);q->end=u64(q->raw+16);
    q->head=u64(q->raw+40);q->count=u64(q->raw+48);q->allocator=u64(q->raw+56);
    unsigned block=tx?16:73,stride=tx?0x1b8:0x38;
    if(q->count>MAX_MESSAGES || q->head>=2*block || !ptr(q->allocator))return 0;
    if(!q->begin && !q->end)return !q->head && !q->count;
    if(!ptr(q->begin) || q->end<q->begin || q->end-q->begin>sizeof q->map ||
       (q->end-q->begin)%8 || !rd(read,q->begin,q->map,(size_t)(q->end-q->begin)))return 0;
    unsigned last=(unsigned)((q->head+q->count)/block);
    if(last>=(q->end-q->begin)/8)return 0;
    for(unsigned i=(unsigned)(q->head/block);i<=last;i++)if(!ptr(q->map[i]))return 0;
    for(unsigned i=0;i<q->count;i++) {
        Message *m=&q->messages[i];uint64_t index=q->head+i;
        m->address=q->map[index/block]+(index%block)*stride;
        if(!rd(read,m->address,m->header,sizeof m->header))return 0;
        m->sequence=u16(m->header);m->mask=u16(m->header+2);
        m->begin=u64(m->header+8);m->end=u64(m->header+16);
        m->capacity=u64(m->header+24);m->allocator=u64(m->header+32);
        m->total=u16(m->header+0x28);m->chunk=u16(m->header+0x2a);
        m->chunks=m->header[0x2c];m->full=u16(m->header+0x2e);
        unsigned chunk,chunks,full;
        if(!geometry(m->total,&chunk,&chunks,&full) || m->chunk!=chunk || m->chunks!=chunks ||
           m->full!=full || !ptr(m->begin) || m->end<m->begin || m->end-m->begin!=m->total ||
           m->capacity<m->end || m->capacity-m->begin>XCX_NATIVE_METADATA_MAX ||
           !ptr(m->allocator) || (!tx && (m->mask&~full)) ||
           !rd(read,m->begin,m->data,m->total))return 0;
        if(tx && m->sequence!=(uint16_t)(q->next-q->count+i))return 0;
    }
    return 1;
}
static int queued_shape(uint64_t sender,const Message *m,size_t available);
static int snapshot(uint64_t controller,uint64_t session,uint64_t peer,uint64_t control,
    uint64_t local,uint64_t remote,XcxNativeSessionRead read,Snapshot *s) {
    memset(s,0,sizeof *s);uint64_t vt=0,id=0,owner=0,callback=0;unsigned char state=0;
    if(!ptr(controller)||!ptr(session)||!ptr(peer)||!ptr(control) ||
       !scalar(read,controller,&vt)||vt!=MAIN(0x1c56bc0) ||
       !rd(read,controller+0x18,s->session_pair,16)||s->session_pair[0]!=session ||
       !ptr(s->session_pair[1])||!rd(read,s->session_pair[1]+8,&s->session_strong,8)||s->session_strong<0 ||
       !scalar(read,peer,&id)||id!=remote||!rd(read,peer+8,&state,1)||state!=2 ||
       !rd(read,control+8,&s->peer_strong,8)||s->peer_strong<0 ||
       !rd(read,peer+0x40,s->child_pair,16)||!ptr(s->child_pair[0])||!ptr(s->child_pair[1]) ||
       !rd(read,session+0x78,s->manager_pair,16)||!ptr(s->manager_pair[0])||!ptr(s->manager_pair[1]) ||
       !rd(read,session+0x58,s->adapter_pair,16)||!ptr(s->adapter_pair[0])||!ptr(s->adapter_pair[1]))return 0;
    s->manager=s->manager_pair[0];s->child=s->child_pair[0];
    if(s->manager!=s->manager_pair[1]+0x20 || s->child!=s->child_pair[1]+0x20 ||
       !scalar(read,s->manager,&vt)||vt!=MAIN(0x1ca1e68) ||
       !scalar(read,s->manager_pair[1],&vt)||vt!=MAIN(0x1c527a0) ||
       !rd(read,s->manager_pair[1]+8,&s->manager_strong,8)||s->manager_strong<0 ||
       !scalar(read,s->child,&vt)||vt!=MAIN(0x1ca1e38) ||
       !scalar(read,s->child_pair[1],&vt)||vt!=MAIN(0x1ca2000) ||
       !rd(read,s->child_pair[1]+8,&s->child_strong,8)||s->child_strong<0 ||
       !scalar(read,s->child+0x18,&owner)||owner!=s->manager ||
       !rd(read,s->child+8,s->back_pair,16)||s->back_pair[0]!=peer||s->back_pair[1]!=control ||
       !scalar(read,s->manager+0x38,&id)||id!=local ||
       !scalar(read,s->manager+0xd8,&callback)||callback!=session+0x30)return 0;
    uint64_t adapter[2];
    if(!rd(read,s->manager+0x18,adapter,16)||memcmp(adapter,s->adapter_pair,16) ||
       !rd(read,s->manager+0x40,s->vector,24)||!ptr(s->vector[0]) ||
       s->vector[1]!=s->vector[0]+16||s->vector[2]<s->vector[1]||s->vector[2]-s->vector[0]>256 ||
       !rd(read,s->vector[0],s->member,16)||memcmp(s->member,s->child_pair,16) ||
       !scalar(read,controller+0x92b0,&s->roster_count)||s->roster_count>2)return 0;
    /* Original45de50 skips already-known IDs before45d6b0 (type3 at
       45e04c..45e074; type5 at45e220). Fixed IDs1/2 therefore bound growth
       even when this packet completes several consecutive metadata messages. */
    for(unsigned i=0;i<s->roster_count;i++)
        if(!scalar(read,controller+0x8430+(uint64_t)i*0x3a0+0x48,&s->roster_ids[i]) ||
           (s->roster_ids[i]!=1&&s->roster_ids[i]!=2)||(i&&s->roster_ids[i]==s->roster_ids[0]))return 0;
    /* V172: the original RX queue (0xbc41a0) buffers messages ahead of
       next in sequence order and 0xbc5120 dispatches only its head when
       head==next and complete, so several pending messages are ordinary
       (loss/retransmission). Only this snapshot's own capacity bounds it. */
    if(!queue(read,s->child+0x188,1,&s->tx)||!queue(read,s->child+0x1e0,0,&s->rx))return 0;
    for(unsigned i=0;i<s->tx.count;i++)if(!queued_shape(local,&s->tx.messages[i],s->tx.messages[i].total))return 0;
    /* V172: the original RX queue holds messages at or after next in strictly
       increasing sequence order (0xbc41a0 sorted insert); 0xbc5120 dispatches
       a complete head at next, so a complete head never waits. A buffered
       message passed its own authority when it arrived; here it must only be
       session metadata (its first fragments) or a complete gameplay frame that
       decodes. Re-judging its gameplay authority against later state would
       stall delivery (V168). */
    for(unsigned k=0;k<s->rx.count;k++) {
        Message *m=&s->rx.messages[k];
        uint16_t delta=(uint16_t)(m->sequence-s->rx.next);
        if((delta&0x8000) || !m->mask || !(m->mask&1) || (!delta && m->mask==m->full))return 0;
        if(k && (uint16_t)(m->sequence-s->rx.messages[k-1].sequence-1)>=0x8000u)return 0;
        unsigned prefix=0;
        for(unsigned i=0;i<m->chunks && (m->mask&(1u<<i));i++) {
            unsigned n=m->total-prefix;if(n>m->chunk)n=m->chunk;prefix+=n;
        }
        if(!queued_shape(remote,m,m->mask==m->full?m->total:prefix))return 0;
    }
    return 1;
}
/* V172: a message already in a native queue was admitted when it entered
   (enqueue gate, or the receive gate). Later snapshots require only that it
   still decodes: session metadata, or a complete gameplay frame. Re-judging
   its gameplay authority against later world state (a target that has since
   died, a changed status) refused it and stalled delivery (V168/V169). */
static int queued_shape(uint64_t sender,const Message *m,size_t available) {
    if(xcx_native_session_metadata(sender,m->data,available,m->total))return 1;
    if(xcx_native_roster_passthrough)return 1;
    XcxNativeCombatFrame combat;XcxNativeActionFrame action;XcxNativeActionBundle bundle;
    return available==m->total && (xcx_native_combat_frame_decode(m->data,m->total,&combat) ||
        xcx_native_action_frame_decode_any(m->data,m->total,&action) ||
        xcx_native_action_bundle_decode(m->data,m->total,&bundle));
}
static const Message *find(const Queue *q,uint16_t seq) {
    for(unsigned i=0;i<q->count;i++)if(q->messages[i].sequence==seq)return &q->messages[i];
    return 0;
}
/* Cumulative ACK may free only already assigned records; old ACKs do not
   extend that permission. Native dequeue work is bounded by the <=8 snapshot. */
static int ack(const Queue *q,uint16_t value) {
    uint16_t delta=(uint16_t)(value-(uint16_t)(q->next-1));
    return !delta || delta>0x8000;
}
static int player_action(const void *bytes,size_t size,uint64_t *defeat_actor) {
    XcxNativeActionFrame action;
    if(!xcx_native_action_frame_decode_any(bytes,size,&action)) {
        XcxNativeActionBundle bundle;
        if(!xcx_native_action_bundle_decode(bytes,size,&bundle) || !bundle.player_size)return 0;
        action=bundle.player;
    }
    *defeat_actor=xcx_native_action_frame_is_defeat(&action)?action.events[0].actor_id:0;
    return 1;
}
static const char *roster_reason="none";static unsigned roster_value,roster_expected;
static int roster_refuse(const char *why,unsigned value,unsigned expected){
    roster_reason=why;roster_value=value;roster_expected=expected;return 0;
}
const char *xcx_native_session_roster_reason(unsigned *value,unsigned *expected){
    if(value)*value=roster_value;if(expected)*expected=roster_expected;return roster_reason;
}
/* V170 diagnostic: the last inbound carrier's fragments (sequence/mask/total),
   its ACKs, and the native RX/TX positions it was checked against. */
static char roster_detail[256];
const char *xcx_native_session_roster_detail(void){return roster_detail;}
static int inbound(const Snapshot *s,uint64_t local,uint64_t remote,unsigned phase,
    const XcxNativeSessionRosterPacket *p,uint64_t *defeat_actor) {
    {
        size_t used=(size_t)snprintf(roster_detail,sizeof roster_detail,"rx next %u count %u tx next %u count %u ack %u",
            (unsigned)s->rx.next,(unsigned)s->rx.count,(unsigned)s->tx.next,(unsigned)s->tx.count,(unsigned)p->acknowledged);
        for(unsigned i=0;i<p->ack_count && used<sizeof roster_detail-24;i++)
            used+=(size_t)snprintf(roster_detail+used,sizeof roster_detail-used," sack %u/%x",(unsigned)p->ack_sequence[i],(unsigned)p->ack_mask[i]);
        for(unsigned i=0;i<p->fragment_count && used<sizeof roster_detail-24;i++)
            used+=(size_t)snprintf(roster_detail+used,sizeof roster_detail-used," frag %u/%x/%u",
                (unsigned)p->fragments[i].sequence,(unsigned)p->fragments[i].mask,(unsigned)p->fragments[i].total);
    }
    if(!ack(&s->tx,p->acknowledged))return roster_refuse("cumulative ACK beyond local TX",p->acknowledged,(uint16_t)(s->tx.next-1));
    for(unsigned i=0;i<p->ack_count;i++) {
        if(!ack(&s->tx,p->ack_sequence[i]))return roster_refuse("selective ACK beyond local TX",p->ack_sequence[i],(uint16_t)(s->tx.next-1));
        const Message *m=find(&s->tx,p->ack_sequence[i]);
        if(m && (p->ack_mask[i]&~m->full))return roster_refuse("selective ACK mask",p->ack_mask[i],m->full);
    }
    unsigned player_actions=0;uint64_t defeat=0;Reserved pending={0};
    CounterPrefix prefix={0};DamagePrefix damage={0};
    for(unsigned i=0;i<p->fragment_count;i++) {
        const XcxNativeSessionRosterFragment *f=&p->fragments[i];
        for(unsigned j=0;j<i;j++)if(p->fragments[j].sequence==f->sequence)return roster_refuse("duplicate fragment",f->sequence,0);
        uint16_t delta=(uint16_t)(f->sequence-s->rx.next);
        if(delta&0x8000)continue; /* Native old-sequence branch cannot dispatch. */
        /* V172: a sequence ahead of next is buffered by the original receiver
           (0xbc41a0 sorted insert) and dispatched in order later (0xbc5120);
           refusing it ('fragment sequence gap') turned ordinary retransmission
           after loss into a permanent stall (V61, V107, V169 manual). Each
           message still passes its own authority check below. */
        const Message *m=find(&s->rx,f->sequence);
        unsigned mask=m?m->mask:0,full=(1u<<f->fragment_count)-1;
        unsigned char joined[XCX_NATIVE_METADATA_MAX]={0};
        if(m) {
            if(m->total!=f->total || m->chunk!=f->fragment_size || m->full!=full)return 0;
            memcpy(joined,m->data,m->total);
        }
        size_t pos=0;
        for(unsigned k=0;k<f->fragment_count;k++) {
            unsigned offset=k*f->fragment_size,n=f->total-offset;
            if(n>f->fragment_size)n=f->fragment_size;
            if(f->mask&(1u<<k)) {
                if((mask&(1u<<k)) && memcmp(joined+offset,f->payload+pos,n))return 0;
                memcpy(joined+offset,f->payload+pos,n);pos+=n;
            }
        }
        mask|=f->mask;if(!(mask&1))return 0;
        unsigned available=0;
        for(unsigned k=0;k<f->fragment_count && (mask&(1u<<k));k++) {
            unsigned n=f->total-available;if(n>f->fragment_size)n=f->fragment_size;available+=n;
        }
        if(!metadata(s,local,remote,phase,0,f->sequence,joined,available,f->total,&prefix,&damage))
            return roster_refuse("message authority (combat/action/bundle/enemy damage)",f->sequence,f->total);
        if(mask==full){
            uint64_t actor=0;
            if(player_action(joined,f->total,&actor)) {
                /* Admission precedes native delivery of this entire carrier.
                   Another queued player action would invalidate idle defeat. */
                if((defeat || (actor && player_actions)) && !passthrough())return roster_refuse("defeat shares the carrier",f->sequence,player_actions);
                player_actions++;
                if(actor)defeat=actor;
            }
            if((!counter_prefix_add(&prefix,joined,f->total) || !damage_prefix_add(&damage,joined,f->total)) && !passthrough())
                return roster_refuse("counter/damage prefix",f->sequence,0);
            if(!reserve(&pending,joined,f->total) && !passthrough())return roster_refuse("more than one AI reservation",f->sequence,pending.n);
        }
        /* V172: a partial message may precede others in one carrier; the
           original receiver stores its fragments and dispatches only complete
           messages in order (0xbc5120), so it is not refused here. */
    }
    if(defeat_actor)*defeat_actor=defeat;
    return 1;
}
static int outbound(const Snapshot *s,uint64_t local,const XcxNativeSessionRosterPacket *p) {
    if(p->acknowledged!=(uint16_t)(s->rx.next-1))return 0;
    for(unsigned i=0;i<p->ack_count;i++) {
        const Message *m=find(&s->rx,p->ack_sequence[i]);
        if(!m || p->ack_mask[i]!=m->mask)return 0;
    }
    Reserved pending={0};
    for(unsigned i=0;i<p->fragment_count;i++) {
        const XcxNativeSessionRosterFragment *f=&p->fragments[i];
        const Message *m=find(&s->tx,f->sequence);
        if(!m || f->total!=m->total || f->fragment_size!=m->chunk || f->fragment_count!=m->chunks)return 0;
        unsigned seen=0;
        for(unsigned j=0;j<i;j++)seen|=p->fragments[j].sequence==f->sequence;
        /* V222: as at enqueue and at receive (V203), passthrough leaves the
           number of AI reservations in flight to the original receiver. This
           send check still counted them, so two queued reservations of one
           enemy that the original packed into one carrier (V203 lets the
           second one queue) refused that carrier at every retransmission. */
        if(!seen && !reserve(&pending,m->data,m->total) && !passthrough())return 0;
        size_t pos=0;
        for(unsigned k=0;k<f->fragment_count;k++) {
            unsigned offset=k*f->fragment_size,n=f->total-offset;
            if(n>f->fragment_size)n=f->fragment_size;
            if(f->mask&(1u<<k)) {
                if(memcmp(m->data+offset,f->payload+pos,n))return 0;
                pos+=n;
            }
        }
        /* These bytes already belong to the native TX entry (matched above);
           enqueue_prepare was its authority check. V172: shape only. */
        if(!queued_shape(local,m,m->total))return 0;
    }
    return 1;
}
/* V208 (native-authority audit): the snapshot's message capacity was 8, so a
   ninth unacknowledged message refused enqueue (V204 manual: 'native send
   queue holds 8 unacknowledged messages'), although the original TX deque
   (0x188 under the child, 16-message blocks) has no such bound. The capacity
   is now XCX_NATIVE_ROSTER_TX_MESSAGES (32) and the two snapshots live on the
   heap instead of the stack. */
static Snapshot *snapshot_pair(void){return malloc(2*sizeof(Snapshot));}
static int admit_body(unsigned phase,uint64_t controller,uint64_t session,uint64_t peer,uint64_t control,
    uint64_t local,uint64_t remote,const void *bytes,size_t size,XcxNativeSessionRead read,uint64_t *defeat_actor,Snapshot *b4,Snapshot *af) {
    if(defeat_actor)*defeat_actor=0;
    if(!read || !((local==1&&remote==2)||(local==2&&remote==1)))return roster_refuse("roles",(unsigned)local,(unsigned)remote);
    XcxNativeSessionRosterPacket p;uint64_t fresh_defeat=0;
    if(!xcx_native_session_roster_decode(bytes,size,&p))return roster_refuse("roster framing",(unsigned)size,0);
    if(!snapshot(controller,session,peer,control,local,remote,read,&(*b4)))return roster_refuse("native queue snapshot",0,0);
    if(phase==XCX_NATIVE_COMBAT_SEND) {
        if(!outbound(&(*b4),local,&p))return roster_refuse("outbound queue view",0,0);
    } else if(!inbound(&(*b4),local,remote,phase,&p,&fresh_defeat))return 0;
    if(!snapshot(controller,session,peer,control,local,remote,read,&(*af)))return roster_refuse("second native queue snapshot",0,0);
    if(memcmp(&(*b4),&(*af),sizeof (*b4)))return roster_refuse("native queue changed during admission",0,0);
    if(defeat_actor)*defeat_actor=fresh_defeat;
    return 1;
}
/* V255 (docs/native-adapter-audit-20261123.md section 3.2, stage 2). In
   passthrough the gate below is not run. It copied the original reliable
   queues twice for every carrier (a heap block and up to 32 messages read
   each time; more than 32 unacknowledged messages, or one message our
   decoders do not know, refused every carrier), checked the peer's
   acknowledgements against that copy and gave every message to the four
   authorities, whose refusals passthrough then overrode (V253 sessions:
   about 2500 overridden log lines per game). The original channel orders,
   acknowledges and reassembles its own messages (0xbc41a0, 0xbc5120) and
   the original receiver dispatches each one (0x44139c).
   Kept, read-only: the message readout other investigations use (each
   message that is complete in this carrier is shown to the frame observer). */
static void observe_complete(unsigned phase,uint64_t local,const void *bytes,size_t size) {
    XcxNativeSessionRosterPacket p;
    if(!xcx_native_roster_frame_observer || !xcx_native_session_roster_decode(bytes,size,&p))return;
    for(unsigned i=0;i<p.fragment_count;i++) {
        const XcxNativeSessionRosterFragment *f=&p.fragments[i];
        if(f->fragment_count && f->mask==(1u<<f->fragment_count)-1 && f->total<=XCX_NATIVE_METADATA_MAX &&
           !xcx_native_session_metadata(phase==XCX_NATIVE_COMBAT_SEND?local:3-local,f->payload,f->total,f->total))
            xcx_native_roster_frame_observer((unsigned)local,phase,f->sequence,f->payload,f->total);
    }
}
static int admit(unsigned phase,uint64_t controller,uint64_t session,uint64_t peer,uint64_t control,
    uint64_t local,uint64_t remote,const void *bytes,size_t size,XcxNativeSessionRead read,uint64_t *defeat_actor) {
    if(xcx_native_roster_passthrough) {
        if(defeat_actor)*defeat_actor=0;
        if(!((local==1&&remote==2)||(local==2&&remote==1)))return roster_refuse("roles",(unsigned)local,(unsigned)remote);
        observe_complete(phase,local,bytes,size);
        return 1;
    }
    Snapshot *pair=snapshot_pair();
    if(!pair){if(defeat_actor)*defeat_actor=0;return roster_refuse("snapshot allocation",0,0);}
    int r=admit_body(phase,controller,session,peer,control,local,remote,bytes,size,read,defeat_actor,pair,pair+1);
    free(pair);return r;
}

int xcx_native_session_roster_admit(uint64_t c,uint64_t s,uint64_t p,uint64_t pc,
    uint64_t l,uint64_t r,const void *b,size_t n,XcxNativeSessionRead read) {
    return admit(XCX_NATIVE_COMBAT_RECEIVE,c,s,p,pc,l,r,b,n,read,NULL);
}
int xcx_native_session_roster_send_admit(uint64_t c,uint64_t s,uint64_t p,uint64_t pc,
    uint64_t l,uint64_t r,const void *b,size_t n,XcxNativeSessionRead read) {
    return admit(XCX_NATIVE_COMBAT_SEND,c,s,p,pc,l,r,b,n,read,NULL);
}
int xcx_native_session_roster_dispatch_admit(uint64_t c,uint64_t s,uint64_t p,uint64_t pc,
    uint64_t l,uint64_t r,const void *b,size_t n,XcxNativeSessionRead read) {
    return admit(XCX_NATIVE_COMBAT_PRE_DISPATCH,c,s,p,pc,l,r,b,n,read,NULL);
}
int xcx_native_session_roster_defeat_admit(unsigned phase,uint64_t c,uint64_t s,uint64_t p,uint64_t pc,
    uint64_t l,uint64_t r,const void *b,size_t n,XcxNativeSessionRead read,uint64_t *defeat_actor) {
    if(defeat_actor)*defeat_actor=0;
    if(phase!=XCX_NATIVE_COMBAT_RECEIVE && phase!=XCX_NATIVE_COMBAT_PRE_DISPATCH)return 0;
    return admit(phase,c,s,p,pc,l,r,b,n,read,defeat_actor);
}
static int enqueue_prepare_body(uint64_t c,uint64_t s,uint64_t p,uint64_t pc,
    uint64_t l,uint64_t r,const void *b,size_t n,XcxNativeSessionRead read,XcxNativeEnqueueTicket *ticket,Snapshot *b4,Snapshot *af) {
    if(ticket)memset(ticket,0,sizeof *ticket);
    XcxNativeCombatFrame frame;XcxNativeActionFrame action;XcxNativeActionBundle bundle;
    int damage=(l==1 || l==2) && r==3-l && xcx_native_combat_frame_decode(b,n,&frame);
    int visual=(l==1 || l==2) && r==3-l && xcx_native_action_frame_decode_any(b,n,&action);
    int mixed=l==1 && r==2 && xcx_native_action_bundle_decode(b,n,&bundle) && (bundle.enemy_size||bundle.counters.count);
    /* V204 diagnostic: each refusal names its check (xcx_native_session_roster_reason). */
    if(!read)return roster_refuse("enqueue: no reader",0,0);
    if(!damage && !visual && !mixed)return roster_refuse("enqueue: frame decodes as no damage, action or bundle",(unsigned)n,0);
    if(!snapshot(c,s,p,pc,l,r,read,&(*b4)))return roster_refuse("enqueue: native queue snapshot (more than 8 queued or shape)",0,0);
    if((*b4).tx.count>=MAX_MESSAGES)return roster_refuse("enqueue: native send queue holds 8 unacknowledged messages",(unsigned)(*b4).tx.count,MAX_MESSAGES);
    if(!metadata(&(*b4),l,l,XCX_NATIVE_COMBAT_SEND,0,(*b4).tx.next,b,n,n,NULL,NULL))return roster_refuse("enqueue: message authority",(unsigned)n,0);
    if(!snapshot(c,s,p,pc,l,r,read,&(*af)) || memcmp(&(*b4),&(*af),sizeof (*b4)))return roster_refuse("enqueue: native queue changed",0,0);
    /* V203 (V202 manual: the boss's next com_atk reservation was refused while
       its previous one was still unacknowledged): passthrough leaves the
       number of queued reservations to the original receiver, as the
       admission already does (coop_native_action_bundle.c). */
    if(reservations(b,n) && !xcx_native_roster_passthrough){
        Reserved pending={0};
        if(!reserve(&pending,b,n))return roster_refuse("enqueue: reservation",0,0);
        for(unsigned i=0;i<(*b4).tx.count;i++)if(!reserve(&pending,(*b4).tx.messages[i].data,(*b4).tx.messages[i].total))return roster_refuse("enqueue: queued reservation",i,0);
    }
    if(ticket) {
        ticket->child=(*b4).child;ticket->child_control=(*b4).child_pair[1];
        ticket->sequence=(*b4).tx.next;ticket->count=(unsigned)(*b4).tx.count;
    }
    return 1;
}
/* V255: the hand-off to the original append needs one thing from here, the
   place of the next message in the original send queue, so that it can see
   afterwards that the original took exactly one message. In passthrough
   that is all that is read: the queue's own counters (child +0x188: next
   sequence at +0x10, count at +0x48). No copy of the queue, no bound on how
   many messages the original holds (its deque has none), no list of message
   kinds, no authority. */
static int queue_position(uint64_t peer,XcxNativeSessionRead read,uint64_t *child,uint64_t *child_control,uint16_t *next,uint64_t *count) {
    uint64_t pair[2];
    if(!read || !ptr(peer) || !rd(read,peer+0x40,pair,16) || !ptr(pair[0]) || !ptr(pair[1]) || pair[0]!=pair[1]+0x20 ||
       !rd(read,pair[0]+0x188+0x10,next,2) || !rd(read,pair[0]+0x188+0x18+48,count,8))return 0;
    *child=pair[0];*child_control=pair[1];return 1;
}
int xcx_native_session_roster_enqueue_prepare(uint64_t c,uint64_t s,uint64_t p,uint64_t pc,
    uint64_t l,uint64_t r,const void *b,size_t n,XcxNativeSessionRead read,XcxNativeEnqueueTicket *ticket) {
    if(xcx_native_roster_passthrough) {
        uint64_t child,child_control,count;uint16_t next;
        if(ticket)memset(ticket,0,sizeof *ticket);
        if(!b || n<8 || !((l==1&&r==2)||(l==2&&r==1)))return roster_refuse("enqueue: frame or roles",(unsigned)n,(unsigned)l);
        if(!queue_position(p,read,&child,&child_control,&next,&count))return roster_refuse("enqueue: original send queue not readable",0,0);
        if(ticket) {
            ticket->child=child;ticket->child_control=child_control;ticket->sequence=next;
            ticket->count=count>UINT32_MAX?UINT32_MAX:(unsigned)count;
        }
        return 1;
    }
    Snapshot *pair=snapshot_pair();
    if(!pair){if(ticket)memset(ticket,0,sizeof *ticket);return roster_refuse("enqueue: snapshot allocation",0,0);}
    int result=enqueue_prepare_body(c,s,p,pc,l,r,b,n,read,ticket,pair,pair+1);
    free(pair);return result;
}

int xcx_native_session_roster_enqueue_admit(uint64_t c,uint64_t s,uint64_t p,uint64_t pc,
    uint64_t l,uint64_t r,const void *b,size_t n,XcxNativeSessionRead read) {
    return xcx_native_session_roster_enqueue_prepare(c,s,p,pc,l,r,b,n,read,NULL);
}
static int enqueue_confirm_body(uint64_t c,uint64_t s,uint64_t p,uint64_t pc,
    uint64_t l,uint64_t r,const void *b,size_t n,XcxNativeSessionRead read,const XcxNativeEnqueueTicket *ticket,Snapshot *b4,Snapshot *af) {
    XcxNativeCombatFrame frame;XcxNativeActionFrame action;XcxNativeActionBundle bundle;
    int damage=(l==1 || l==2) && r==3-l && xcx_native_combat_frame_decode(b,n,&frame);
    int visual=(l==1 || l==2) && r==3-l && xcx_native_action_frame_decode_any(b,n,&action);
    int mixed=l==1 && r==2 && xcx_native_action_bundle_decode(b,n,&bundle) && (bundle.enemy_size||bundle.counters.count);
    if(!ticket || !read || (!damage && !visual && !mixed) || ticket->count>=MAX_MESSAGES ||
       !snapshot(c,s,p,pc,l,r,read,&(*b4)) || (*b4).child!=ticket->child ||
       (*b4).child_pair[1]!=ticket->child_control || (*b4).tx.count!=(uint64_t)ticket->count+1 ||
       (*b4).tx.next!=(uint16_t)(ticket->sequence+1))return 0;
    const Message *newest=&(*b4).tx.messages[ticket->count];
    if(newest->sequence!=ticket->sequence || newest->total!=n || memcmp(newest->data,b,n) ||
       !snapshot(c,s,p,pc,l,r,read,&(*af)))return 0;
    return !memcmp(&(*b4),&(*af),sizeof (*b4));
}
int xcx_native_session_roster_enqueue_confirm(uint64_t c,uint64_t s,uint64_t p,uint64_t pc,
    uint64_t l,uint64_t r,const void *b,size_t n,XcxNativeSessionRead read,const XcxNativeEnqueueTicket *ticket) {
    if(xcx_native_roster_passthrough) {
        /* V255: the original append took exactly one message. */
        uint64_t child,child_control,count;uint16_t next;
        return ticket && b && n>=8 && queue_position(p,read,&child,&child_control,&next,&count) &&
            child==ticket->child && child_control==ticket->child_control &&
            count==(uint64_t)ticket->count+1 && next==(uint16_t)(ticket->sequence+1);
    }
    Snapshot *pair=snapshot_pair();if(!pair)return 0;
    int result=enqueue_confirm_body(c,s,p,pc,l,r,b,n,read,ticket,pair,pair+1);
    free(pair);return result;
}

