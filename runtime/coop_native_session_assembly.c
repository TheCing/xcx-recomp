#include "coop_native_session_assembly.h"
#include "coop_native_session_packet.h"
#include "layout.h"
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define LIMIT UINT64_C(0x8000000000)
enum { MAX_BUFFER=(XCX_NATIVE_METADATA_MAX+255)&~255, SLOT_COUNT=256 };
typedef struct Snapshot {
    uint64_t session_control, companion, companion_control, child, child_control;
    uint64_t child_owner, peer_id, peer_pair[2], companion_pair[2];
    uint64_t list_head, list_tail, list_count, node[4];
    uint64_t controller_session[2], roster_count, roster_ids[2];
    uint64_t reliable_received,reliable_total,reliable_capacity,reliable_buffer;
    uint64_t other_received,other_total,other_capacity,other_buffer;
    int64_t peer_strong,child_strong,companion_strong,session_strong;
    uint32_t reliable_id,other_id;
    uint16_t next_send,acknowledged,next_receive,highest_receive,other_index;
    uint8_t peer_state;
} Snapshot;
static uint16_t le16(const unsigned char *p) { return (uint16_t)(p[0]|(uint16_t)p[1]<<8); }
static uint32_t le32(const unsigned char *p) { return (uint32_t)le16(p)|(uint32_t)le16(p+2)<<16; }
static int pointer(uint64_t p) { return p>=0x10000 && p<LIMIT && !(p&7); }
static int rd(XcxNativeSessionRead read,uint64_t a,void *out,size_t n) {
    return a>=0x10000 && a<LIMIT && n<=LIMIT-a && read(a,out,n);
}
static int u64(XcxNativeSessionRead read,uint64_t a,uint64_t *v) { return rd(read,a,v,8); }
static int snapshot(uint64_t controller,uint64_t session,uint64_t peer,uint64_t control,
                    uint64_t remote,XcxNativeSessionRead read,Snapshot *s) {
    uint64_t vt=0,child_vt=0,control_vt=0,companion_vt=0,callback=0;
    memset(s,0,sizeof *s);
    if (!pointer(controller) || !pointer(session) || !pointer(peer) || !pointer(control) ||
        !u64(read,controller,&vt) || vt!=MAIN(0x1c56bc0) ||
        !rd(read,controller+0x18,s->controller_session,16) || s->controller_session[0]!=session ||
        !pointer(s->controller_session[1]) || !rd(read,s->controller_session[1]+8,&s->session_strong,8) || s->session_strong<0 ||
        !u64(read,peer,&s->peer_id) || s->peer_id!=remote ||
        !rd(read,peer+8,&s->peer_state,1) || s->peer_state!=2 ||
        !rd(read,control+8,&s->peer_strong,8) || s->peer_strong<0 ||
        !rd(read,peer+0x30,s->peer_pair,16) || !pointer(s->peer_pair[0]) || !pointer(s->peer_pair[1]) ||
        !rd(read,session+0x68,s->companion_pair,16) || !pointer(s->companion_pair[0]) || !pointer(s->companion_pair[1])) return 0;
    s->session_control=s->controller_session[1];s->child=s->peer_pair[0];s->child_control=s->peer_pair[1];
    s->companion=s->companion_pair[0];s->companion_control=s->companion_pair[1];
    if (s->child!=s->child_control+0x20 || !u64(read,s->child,&child_vt) || child_vt!=MAIN(0x1ca3c48) ||
        !u64(read,s->child_control,&control_vt) || control_vt!=MAIN(0x1ca3f18) ||
        !rd(read,s->child_control+8,&s->child_strong,8) || s->child_strong<0 ||
        !rd(read,s->companion_control+8,&s->companion_strong,8) || s->companion_strong<0 ||
        !u64(read,s->companion,&companion_vt) || companion_vt!=MAIN(0x1ca3c78) ||
        !u64(read,s->child+0x18,&s->child_owner) || s->child_owner!=s->companion ||
        !u64(read,s->companion+0x50,&callback) || callback!=session+0x28 ||
        !u64(read,s->companion+0x58,&s->list_head) || !u64(read,s->companion+0x60,&s->list_tail) ||
        !u64(read,s->companion+0x68,&s->list_count) || s->list_count!=1 ||
        !pointer(s->list_head) || s->list_head!=s->list_tail || !rd(read,s->list_head,s->node,sizeof s->node) ||
        s->node[0]!=s->companion+0x58 || s->node[1]!=s->companion+0x58 ||
        s->node[2]!=s->child || s->node[3]!=s->child_control) return 0;
    uint64_t owner_pair[2];
    if (!rd(read,s->child+8,owner_pair,16) || owner_pair[0]!=peer || owner_pair[1]!=control ||
        !u64(read,controller+0x92b0,&s->roster_count) || s->roster_count>2) return 0;
    for (uint64_t i=0;i<s->roster_count;i++) {
        if (!u64(read,controller+0x8430+i*0x3a0+0x48,&s->roster_ids[i]) ||
            (s->roster_ids[i]!=1 && s->roster_ids[i]!=2) || (i && s->roster_ids[i]==s->roster_ids[0])) return 0;
    }
#define READ(offset,member) if(!rd(read,s->child+(offset),&s->member,sizeof s->member))return 0
    READ(0x20,next_send);READ(0x22,acknowledged);READ(0x828,next_receive);READ(0x82a,highest_receive);
    READ(0x1088,reliable_id);READ(0x1090,reliable_received);READ(0x1098,reliable_total);
    READ(0x10a0,reliable_capacity);READ(0x10a8,reliable_buffer);
    READ(0x10b8,other_id);READ(0x10c0,other_received);READ(0x10c8,other_total);
    READ(0x10d0,other_index);READ(0x10d8,other_capacity);READ(0x10e0,other_buffer);
#undef READ
    return 1;
}
static int ack(const Snapshot *s,uint16_t incoming) {
    uint16_t advance=(uint16_t)(incoming-s->acknowledged);
    uint16_t outstanding=(uint16_t)(s->next_send-s->acknowledged);
    return outstanding<=256 && xcx_native_session_ack(s->acknowledged,incoming) &&
        (advance>0x8000 || advance<=outstanding);
}
/* Future reliable packets are refused. An admitted current sequence must not
   drain previously buffered, unchecked messages in the same native callback. */
static int receive_slots_empty(const Snapshot *s,XcxNativeSessionRead read) {
    uint64_t slots[SLOT_COUNT],again[SLOT_COUNT];
    if (!rd(read,s->child+0x830,slots,sizeof slots)) return 0;
    for (unsigned i=0;i<SLOT_COUNT;i++) {
        uint8_t flag=0;
        if (!pointer(slots[i]) || (i && slots[i]!=slots[0]+(uint64_t)i*0x598) ||
            !rd(read,slots[i]+2,&flag,1) || flag) return 0;
    }
    return rd(read,s->child+0x830,again,sizeof again) && !memcmp(slots,again,sizeof slots);
}
static int assembled(uint64_t peer,uint32_t id,uint32_t total,const unsigned char *body,size_t n,
    uint32_t old_id,uint64_t received,uint64_t old_total,uint64_t capacity,uint64_t buffer,
    XcxNativeSessionRead read,int fresh) {
    if (!id || total<8 || total>XCX_NATIVE_METADATA_MAX || !n || n>total ||
        capacity>MAX_BUFFER || (capacity ? !pointer(buffer) : buffer!=0)) return 0;
    unsigned char joined[XCX_NATIVE_METADATA_MAX],again[XCX_NATIVE_METADATA_MAX];
    if (fresh) {
        received=0;
    } else {
        if (id!=old_id || total!=old_total || received>=total || capacity<total || capacity>MAX_BUFFER ||
            !pointer(buffer) || received>sizeof joined || !rd(read,buffer,joined,(size_t)received) ||
            !rd(read,buffer,again,(size_t)received) || memcmp(joined,again,(size_t)received)) return 0;
    }
    if (n>total-received) return 0;
    memcpy(joined+received,body,n);
    return xcx_native_session_metadata(peer,joined,(size_t)received+n,total);
}
int xcx_native_session_assembly_admit(uint64_t controller,uint64_t session,
    uint64_t peer,uint64_t control,uint64_t local,uint64_t remote,const void *bytes,size_t size,XcxNativeSessionRead read) {
    if (!read || !((local==1 && remote==2)||(local==2 && remote==1))) return 0;
    XcxNativeSessionRawPacket p;
    Snapshot before,after;
    if (!xcx_native_session_packet_decode(bytes,size,&p) ||
        !snapshot(controller,session,peer,control,remote,read,&before)) return 0;
    int accepted=0;
    if (p.event==0x4b1) {
        if (!ack(&before,le16(p.header))) return 0;
        size_t offset=0;unsigned messages=0;
        while (offset<p.body_size) {
            if (++messages>8 || p.body_size-offset<8) return 0;
            uint32_t length=le32(p.body+offset+4);offset+=8;
            if (!length || length>p.body_size-offset ||
                !xcx_native_session_metadata(remote,p.body+offset,length,length)) return 0;
            offset+=length;
        }
        accepted=1;
    } else if (p.event==0x4b3) {
        accepted=!p.body_size && ack(&before,le16(p.header));
    } else if (p.event==0x4b2) {
        uint16_t sequence=le16(p.header),delta=(uint16_t)(sequence-before.next_receive);
        if (!ack(&before,le16(p.header+2)) || p.header[6]>1 || p.header[7]) return 0;
        if (delta&0x8000) accepted=1; /* Native old-sequence path only processes ACK. */
        else {
            if (delta || !receive_slots_empty(&before,read)) return 0;
            if (!p.header[6]) accepted=xcx_native_session_metadata(remote,p.body,p.body_size,p.body_size);
            else {
                if (p.body_size<16) return 0;
                uint32_t id=le32(p.body),total=le32(p.body+4);
                int fresh=id!=before.reliable_id;
                if (fresh && before.reliable_received<before.reliable_total) return 0;
                accepted=assembled(remote,id,total,p.body+8,p.body_size-8,before.reliable_id,
                    before.reliable_received,before.reliable_total,before.reliable_capacity,before.reliable_buffer,read,fresh);
            }
        }
    } else if (p.event==0x4b4) {
        uint32_t id=le32(p.header),total=le32(p.header+4);
        uint16_t count=le16(p.header+8),index=le16(p.header+10);
        int fresh=id!=before.other_id;
        if (!count || count>256 || !index || index>count ||
            (fresh ? index!=1 : (unsigned)index!=(unsigned)before.other_index+1)) return 0;
        if (fresh && before.other_id && before.other_received<before.other_total) return 0;
        uint64_t received=fresh?0:before.other_received;
        if (received>total || p.body_size>total-received ||
            ((received+p.body_size==total)!=(index==count))) return 0;
        accepted=assembled(remote,id,total,p.body,p.body_size,before.other_id,
            before.other_received,before.other_total,before.other_capacity,before.other_buffer,read,fresh);
    }
    return accepted && snapshot(controller,session,peer,control,remote,read,&after) &&
        !memcmp(&before,&after,sizeof before);
}
