#include "coop_native_session_packet.h"
#include "coop_native_combat.h"
#include "coop_native_action.h"
#include <stdatomic.h>
#include <string.h>

static uint16_t le16(const unsigned char *p) {
    return (uint16_t)(p[0]|(uint16_t)p[1]<<8);
}
static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}
static uint64_t le64(const unsigned char *p) {
    return le32(p)|(uint64_t)le32(p+4)<<32;
}
/* Keep the opt-in callback beside the pure framing so standalone roster
   consumers stay gameplay-closed without linking a live combat runtime. */
static atomic_flag combat_lock=ATOMIC_FLAG_INIT;
static XcxNativeCombatAuthority combat_authority;
static void *combat_context;
int xcx_native_combat_set_authority(XcxNativeCombatAuthority fn,void *context) {
    if(atomic_flag_test_and_set_explicit(&combat_lock,memory_order_acquire))return 0;
    combat_authority=fn;combat_context=fn?context:NULL;
    atomic_flag_clear_explicit(&combat_lock,memory_order_release);return 1;
}
int xcx_native_combat_frame_decode(const void *bytes,size_t size,XcxNativeCombatFrame *out) {
    if(out)memset(out,0,sizeof *out);
    if(!bytes || !out || size!=XCX_NATIVE_COMBAT_FRAME_SIZE)return 0;
    const unsigned char *p=bytes,*b=p+32;
    if(le64(p)!=0 || le32(p+8)!=64 || le32(p+24)!=0x20506)return 0;
    XcxNativeCombatFrame f={0};f.target_id=le64(b);f.source_id=le64(b+8);
    uint32_t amount=le32(b+28);f.control=le32(b+32);
    /* V237: the control word is the original hit's own flag word and is not
       judged here. The original writer builds its low bits from the hit
       (0x78c9c..0x78db4: bit 3 at 0x78d0c, bit 4 from the hit's +0xb4 bit 5 at
       0x78d50) and the original receiver copies the word unchanged into the
       same damage call (0x4415c8..0x4415d4 -> 0x77670). Frames with bit 3 or
       bit 4 were refused here; a Skell weapon sends 0x01020091/0x01020095
       (V235 guest: "unsupported combat frame"). */
    if(!f.target_id || !f.source_id || f.target_id==f.source_id || !amount ||
       amount>INT32_MAX)return 0;
    f.amount=(int32_t)amount;
    for(unsigned i=0;i<3;i++) {
        f.float_bits[i]=le32(b+16+4*i);
        if((f.float_bits[i]&0x7f800000u)==0x7f800000u)return 0;
    }
    *out=f;return 1;
}
int xcx_native_combat_admit(const XcxNativeCombatContext *context,const void *bytes,size_t size) {
    XcxNativeCombatFrame frame;
    if(!context || context->sender_peer!=2 || context->retained_queue>1 ||
       !context->child || !context->child_control ||
       (context->phase==XCX_NATIVE_COMBAT_SEND ? context->local_peer!=2 :
        (context->phase!=XCX_NATIVE_COMBAT_RECEIVE && context->phase!=XCX_NATIVE_COMBAT_PRE_DISPATCH) ||
            context->local_peer!=1 || context->retained_queue) ||
       !xcx_native_combat_frame_decode(bytes,size,&frame) ||
       (frame.target_id>>48)!=1 || (frame.source_id>>48)!=2)return 0;
    if(atomic_flag_test_and_set_explicit(&combat_lock,memory_order_acquire))return 0;
    int accepted=combat_authority && combat_authority(combat_context,context,&frame,bytes,size);
    atomic_flag_clear_explicit(&combat_lock,memory_order_release);return accepted==1;
}
static atomic_flag action_lock=ATOMIC_FLAG_INIT;
static XcxNativeActionAuthority action_authority;
static void *action_context;
int xcx_native_action_set_authority(XcxNativeActionAuthority fn,void *context) {
    if(atomic_flag_test_and_set_explicit(&action_lock,memory_order_acquire))return 0;
    action_authority=fn;action_context=fn?context:NULL;
    atomic_flag_clear_explicit(&action_lock,memory_order_release);return 1;
}
int xcx_native_action_frame_is_defeat(const XcxNativeActionFrame *frame) {
    if(!frame || (frame->count!=2 && frame->count!=5))return 0;
    uint64_t actor=frame->events[0].actor_id;
    if(!actor)return 0;
    for(unsigned i=0;i<frame->count;i++) {
        const XcxNativeActionEvent *event=&frame->events[i];
        if(event->actor_id!=actor)return 0;
        if(i<2) {
            /* The movement is the defeated player's current motion (V97 rifle
               173; V123/V63 spear 499/502). Both records carry the same one;
               the recipient validates it against its own native motion map. */
            if(event->subtype!=2 || event->event!=(i?0x7b:0x2f) || event->parameter ||
               event->movement==UINT16_MAX || event->movement!=frame->events[0].movement)return 0;
        } else if(event->subtype!=3 || (i<4?event->target_id!=0:
                   !event->target_id || event->target_id==actor))return 0;
    }
    return 1;
}
unsigned xcx_native_action_frame_trim_defeat_tail(unsigned char *bytes,size_t *size) {
    /* V127: the guest's defeat batch was the complete 2f/7b/target group plus a
       dangling 0x70 with no 7b (cut at the native batch boundary). A remote
       queue cannot release an unterminated event, and the extra record made the
       whole defeat undecodable. Keep the defeat group; report omitted records. */
    if(!bytes || !size || *size<24 || *size>XCX_NATIVE_ACTION_FRAME_MAX)return 0;
    size_t offset=24,cut=0;unsigned records=0,omitted=0;
    while(offset<*size) {
        if(*size-offset<24)return 0;
        uint32_t header=le32(bytes+offset);
        size_t record=header==0x20203?24:header==0x20302?32:0;
        if(!record || record>*size-offset)return 0;
        if(++records==5)cut=offset+record;
        else if(records>5) {
            if(header==0x20302 && le16(bytes+offset+16)==0x7b)return 0; /* a complete later group */
            omitted++;
        }
        offset+=record;
    }
    if(!cut || !omitted)return 0;
    unsigned char copy[XCX_NATIVE_ACTION_FRAME_MAX];memcpy(copy,bytes,cut);
    uint32_t inner=(uint32_t)(cut-8);copy[8]=(unsigned char)inner;copy[9]=(unsigned char)(inner>>8);
    copy[10]=(unsigned char)(inner>>16);copy[11]=(unsigned char)(inner>>24);
    XcxNativeActionFrame frame;
    if(!xcx_native_action_frame_decode(copy,cut,&frame) || !xcx_native_action_frame_is_defeat(&frame))return 0;
    memcpy(bytes,copy,cut);*size=cut;return omitted;
}
int xcx_native_action_frame_is_downed(const XcxNativeActionFrame *frame) {
    /* After its 2f defeat, the downed player emits 17 and/or 1b (V125/V127:
       17,1b,7b at 342) and later 38 (V127: 38 at 344), each group closed by 7b
       with one shared movement. The recipient resolves it like an end move. */
    if(!frame || frame->count<2 || frame->count>4)return 0;
    const XcxNativeActionEvent *first=&frame->events[0];
    if(!first->actor_id || first->movement==UINT16_MAX)return 0;
    unsigned previous=0;
    for(unsigned i=0;i<frame->count;i++) {
        const XcxNativeActionEvent *event=&frame->events[i];
        if(event->subtype!=2 || event->actor_id!=first->actor_id || event->parameter ||
           event->movement!=first->movement)return 0;
        if(i+1==frame->count){if(event->event!=0x7b)return 0;continue;}
        if((event->event!=0x17 && event->event!=0x1b && event->event!=0x38) || event->event<=previous)return 0;
        previous=event->event;
    }
    return 1;
}
unsigned xcx_native_action_frame_followup_mask(const XcxNativeActionFrame *frame){
    if(!frame || frame->count<2 || frame->count>4)return 0;
    uint64_t actor=frame->events[0].actor_id;unsigned mask=0;int shrapnel=0;
    if(!actor)return 0;
    for(unsigned i=0;i<frame->count;i++){
        const XcxNativeActionEvent *event=&frame->events[i];unsigned bit=0;
        if(event->subtype!=2 || event->actor_id!=actor ||
           (event->movement!=499 && event->movement!=858 && event->movement!=920 && event->movement!=921))return 0;
        shrapnel|=event->movement==921;
        if(i+1==frame->count){if(event->event!=0x7b || event->parameter)return 0;}
        else {
            if(event->event==0x19 && !event->parameter)bit=1;
            else if(event->event==0x5f && event->parameter==2)bit=2;
            else if(event->event==0x70 && !event->parameter)bit=4;
            if(!bit || (mask&bit))return 0;
            mask|=bit;
        }
    }
    /* Captured Shrapnel emits separate weapon19 and remote-party70 groups.
       Keep each isolated and retain the matching native movement marker. */
    if(shrapnel && ((mask!=1 && mask!=4) || frame->count!=2 || frame->events[0].movement!=921 || frame->events[1].movement!=921))return 0;
    return mask;
}
int xcx_native_action_frame_decode(const void *bytes,size_t size,XcxNativeActionFrame *out) {
    if(out)memset(out,0,sizeof *out);
    if(!bytes || !out || size<48 || size>XCX_NATIVE_ACTION_FRAME_MAX)return 0;
    const unsigned char *p=bytes;
    if(le64(p) || le32(p+8)!=size-8)return 0;
    XcxNativeActionFrame frame={0};size_t offset=24;uint64_t actor=0;int defeat=0,followup=0,downed=0;
    while(offset<size) {
        if(frame.count==XCX_NATIVE_ACTION_EVENTS || size-offset<24)return 0;
        uint32_t header=le32(p+offset);
        size_t record=header==0x20203?24:header==0x20302?32:0;
        if(!record || record>size-offset)return 0;
        const unsigned char *body=p+offset+8;
        XcxNativeActionEvent *event=&frame.events[frame.count++];
        event->actor_id=le64(body);if(!event->actor_id || (actor && event->actor_id!=actor))return 0;
        actor=event->actor_id;
        if(header==0x20203) {
            event->subtype=3;event->target_id=le64(body+8);
            if((!event->target_id && !defeat) || event->target_id==event->actor_id)return 0;
        } else {
            event->subtype=2;event->event=le16(body+8);event->movement=le16(body+10);
            event->parameter=le64(body+16);
            if(frame.count==1 && event->event==0x2f)defeat=1;
            if(defeat) {
                /* Validate the complete captured order after parsing, including
                   the target records after its already-closed2f/7b group. */
            } else if(event->event==0x7b) {
                /* Native remote updates require this closing queue boundary.
                   A marker cannot authorize an empty or partial group. */
                if(event->parameter || frame.count<2 || offset+record!=size)return 0;
                if(frame.events[0].event==1 && event->movement!=frame.events[0].movement)return 0;
            } else if(event->event==1) {
                /* The native command copies the movement unchanged. Exact
                   recipient resource/map bounds belong to runtime authority. */
                if(frame.count!=1 || size!=88 || event->parameter || event->movement==UINT16_MAX)return 0;
            } else if(event->event==0x2c && xcx_native_action_is_equipped_arts(event->parameter)) {
                /* Only one equipped Arts request and its terminal marker.
                   Resource and recipient callback authority remain separate. */
                if(frame.count!=1 || size!=88)return 0;
            } else if(event->event==0x17 || event->event==0x1b || event->event==0x38) {
                /* Post-defeat downed motions; the whole group is checked below. */
                downed=1;
            } else if(event->event==0x19 || event->event==0x5f || event->event==0x70)followup=1;
            else if(event->event!=0x2c || (event->parameter!=8 && event->parameter!=9))return 0;
        }
        offset+=record;
    }
    if(defeat) {if(!xcx_native_action_frame_is_defeat(&frame))return 0;}
    else if(frame.count<2 || frame.events[frame.count-1].event!=0x7b)return 0;
    if(followup && !xcx_native_action_frame_followup_mask(&frame))return 0;
    if(downed && (followup || !xcx_native_action_frame_is_downed(&frame)))return 0;
    *out=frame;return 1;
}
static int action_relaxed;
void xcx_native_action_set_relaxed(int enabled){action_relaxed=enabled!=0;}
int xcx_native_action_relaxed(void){return action_relaxed;}
int xcx_native_action_frame_decode_framed(const void *bytes,size_t size,XcxNativeActionFrame *out) {
    if(out)memset(out,0,sizeof *out);
    if(!bytes || !out || size<48 || size>XCX_NATIVE_ACTION_FRAME_MAX)return 0;
    const unsigned char *p=bytes;
    if(le64(p) || le32(p+8)!=size-8)return 0;
    XcxNativeActionFrame frame={0};size_t offset=24;uint64_t actors[2]={0,0};
    while(offset<size) {
        if(frame.count==XCX_NATIVE_ACTION_EVENTS || size-offset<24)return 0;
        uint32_t header=le32(p+offset);
        size_t record=header==0x20203?24:header==0x20302?32:0;
        if(!record || record>size-offset)return 0;
        const unsigned char *body=p+offset+8;
        XcxNativeActionEvent *event=&frame.events[frame.count++];
        /* At most two actors: the sender's player and records the sender's
           native code queued about the other player (V71: help-up). The
           runtime binds each to an owned player identity. */
        uint64_t actor=le64(body);
        if(!actor)return 0;
        if(actor!=actors[0] && actor!=actors[1]){if(actors[1])return 0;if(actors[0])actors[1]=actor;else actors[0]=actor;}
        event->actor_id=actor;
        if(header==0x20203){event->subtype=3;event->target_id=le64(body+8);if(event->target_id==actor)return 0;}
        else {event->subtype=2;event->event=le16(body+8);event->movement=le16(body+10);event->parameter=le64(body+16);}
        offset+=record;
    }
    *out=frame;return 1;
}
int xcx_native_action_frame_decode_any(const void *bytes,size_t size,XcxNativeActionFrame *out) {
    return xcx_native_action_frame_decode(bytes,size,out) ||
        (action_relaxed && xcx_native_action_frame_decode_framed(bytes,size,out));
}
int xcx_native_action_admit(const XcxNativeCombatContext *context,const void *bytes,size_t size) {
    XcxNativeActionFrame frame;
    if(!context || (context->sender_peer!=1 && context->sender_peer!=2) ||
       context->retained_queue>1 || !context->child || !context->child_control ||
       (context->phase==XCX_NATIVE_COMBAT_SEND ? context->local_peer!=context->sender_peer :
        (context->phase!=XCX_NATIVE_COMBAT_RECEIVE && context->phase!=XCX_NATIVE_COMBAT_PRE_DISPATCH) ||
            context->local_peer!=3-context->sender_peer || context->retained_queue) ||
       !xcx_native_action_frame_decode_any(bytes,size,&frame))return 0;
    for(unsigned i=0;i<frame.count;i++)
        if(((frame.events[i].actor_id>>48)!=context->sender_peer &&
            !(action_relaxed && (frame.events[i].actor_id>>48)==3u-context->sender_peer)) ||
           (frame.events[i].subtype==3 && frame.events[i].target_id &&
            (frame.events[i].target_id>>48)!=1))return 0;
    if(atomic_flag_test_and_set_explicit(&action_lock,memory_order_acquire))return 0;
    int accepted=action_authority ? action_authority(action_context,context,&frame,bytes,size) : 0;
    atomic_flag_clear_explicit(&action_lock,memory_order_release);return accepted==1;
}
int xcx_native_session_packet_decode(const void *bytes,size_t size,XcxNativeSessionRawPacket *out) {
    if(out)memset(out,0,sizeof *out);
    if(!bytes || !out || size<8 || size>1400)return 0;
    const unsigned char *p=bytes;
    unsigned event=le16(p),flags=le32(p+4);
    if(event<0x4b1 || event>0x4b4 || le16(p+2)!=size || flags>1)return 0;
    size_t outer=flags?40:8;
    static const unsigned widths[4]={4,8,8,12};
    size_t header=widths[event-0x4b1];
    if(size<outer+header)return 0;
    out->event=(uint16_t)event;out->header=p+outer;out->header_size=header;
    out->body=p+outer+header;out->body_size=size-outer-header;
    return 1;
}
static int profile(const unsigned char *p,uint64_t expected) {
    uint64_t peer=le64(p+0x48);
    return (peer==1 || peer==2) && (!expected || peer==expected) &&
        le16(p+0x398)<4 && memchr(p+0x20,0,0x24) && memchr(p+0x50,0,0x20);
}
int xcx_native_session_metadata(uint64_t peer,const void *bytes,size_t available,size_t total) {
    if((peer!=1 && peer!=2) || !bytes || available<8 || available>total || total>XCX_NATIVE_METADATA_MAX)
        return 0;
    const unsigned char *p=bytes;
    if(le32(p)!=0)return 0;
    unsigned type=le32(p+4);size_t payload=total-8;
    switch(type) {
    case 1:
        return peer==1 && payload==1 && (available<total || p[8]<4);
    case 2:
        return peer==1 && payload==4;
    case 3: {
        if(peer!=1 || !payload || payload%XCX_NATIVE_PROFILE_SIZE ||
           payload/XCX_NATIVE_PROFILE_SIZE>2)return 0;
        size_t count=payload/XCX_NATIVE_PROFILE_SIZE;
        if(available!=total)return 1;
        for(size_t i=0;i<count;++i) {
            const unsigned char *record=p+8+i*XCX_NATIVE_PROFILE_SIZE;
            if(!profile(record,0))return 0;
            if(i && le64(record+0x48)==le64(p+8+0x48))return 0;
        }
        return 1;
    }
    case 4:
        return payload==8 && (available<total || le64(p+8)==1 || le64(p+8)==2);
    case 5:
        return peer==2 && payload==XCX_NATIVE_PROFILE_SIZE &&
            (available<total || profile(p+8,peer));
    default:return 0;
    }
}
int xcx_native_session_ack(uint16_t base,uint16_t incoming) {
    uint16_t delta=(uint16_t)(incoming-base);
    /* Exactly half a cycle also enters the native advancing loop. */
    return delta>0x8000 || delta<=256;
}
int xcx_native_session_roster_decode(const void *bytes,size_t size,XcxNativeSessionRosterPacket *out) {
    XcxNativeSessionRosterPacket p;
    memset(&p,0,sizeof p);
    if(out)memset(out,0,sizeof *out);
    if(!bytes || !out || size<16 || size>1400)return 0;
    const unsigned char *b=bytes;
    uint32_t flags=le32(b+4);
    if(le16(b)!=0x515 || le16(b+2)!=size || flags>1)return 0;
    size_t off=flags?40:8;
    if(size<off+8)return 0;
    const unsigned char *h=b+off;off+=8;
    if(h[0] || h[3] || h[4] || h[5] || h[1]>XCX_NATIVE_ROSTER_RECORDS || h[2]>XCX_NATIVE_ROSTER_RECORDS)return 0;
    p.acknowledged=le16(h+6);p.ack_count=h[1];p.fragment_count=h[2];
    for(unsigned i=0;i<p.ack_count;i++) {
        if(size-off<4)return 0;
        p.ack_sequence[i]=le16(b+off);p.ack_mask[i]=le16(b+off+2);off+=4;
    }
    for(unsigned i=0;i<p.fragment_count;i++) {
        if(size-off<6)return 0;
        XcxNativeSessionRosterFragment *f=&p.fragments[i];
        f->sequence=le16(b+off);f->total=le16(b+off+2);f->mask=le16(b+off+4);off+=6;
        if(f->total<8 || f->total>XCX_NATIVE_METADATA_MAX || !f->mask)return 0;
        unsigned power=512;
        while(power<f->total)power*=2;
        f->fragment_size=(uint16_t)(power/16);
        f->fragment_count=(uint16_t)((f->total+f->fragment_size-1)/f->fragment_size);
        unsigned full=(1u<<f->fragment_count)-1;
        if(f->mask&~full)return 0;
        size_t remaining=f->total;
        for(unsigned j=0;j<f->fragment_count;j++) {
            size_t n=remaining<f->fragment_size?remaining:f->fragment_size;
            if(f->mask&(1u<<j))f->payload_size+=n;
            remaining-=n;
        }
        if(f->payload_size>size-off)return 0;
        f->payload=b+off;off+=f->payload_size;
    }
    if(off!=size)return 0;
    *out=p;return 1;
}
