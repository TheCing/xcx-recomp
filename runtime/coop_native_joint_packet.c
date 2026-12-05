#include "coop_native_joint_packet.h"
#include <string.h>

static uint16_t u16(const unsigned char *p) { return (uint16_t)(p[0]|(uint16_t)p[1]<<8); }
static uint32_t u32(const unsigned char *p) { return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24; }
static uint64_t u64(const unsigned char *p) { return u32(p)|(uint64_t)u32(p+4)<<32; }
static void put16(unsigned char *p,size_t n) { p[0]=(unsigned char)n;p[1]=(unsigned char)(n>>8); }

/* Milestone 1 step 2: the shared enemies are a small set of host-owned ids.
   With one id (or none) every rule below is the original single-enemy rule;
   multi additionally lets one carrier hold type4 records of several known
   ids (each record keeps its own native_id; out->enemy_id is the first). */
static int known(const uint64_t *ids,unsigned n,uint64_t id){
    for(unsigned i=0;i<n;i++)if(id && ids[i]==id)return 1;
    return 0;
}
static int decode_set(const void *bytes,size_t size,const uint64_t *ids,unsigned n,int multi,
    int framing_only,XcxNativeJointPacket *out) {
    if(!out)return 0;
    memset(out,0,sizeof *out);
    if(n>XCX_NATIVE_JOINT_ENEMIES || (n && !ids))return 0;
    for(unsigned i=0;i<n;i++)if(!ids[i] || (ids[i]>>48)!=1)return 0;
    uint64_t known_enemy_id=n?ids[0]:0;
    if(!bytes || size<16 || size>XCX_NATIVE_PLAYER_PACKET_MAX)return 0;
    const unsigned char *b=bytes;
    uint32_t flags=u32(b+4);
    if(u16(b)!=0x515 || u16(b+2)!=size || flags>1)return 0;
    size_t outer=flags?40:8;
    if(size<outer+8)return 0;
    const unsigned char *h=b+outer;
    if(h[0]>XCX_NATIVE_PLAYER_ACKS || h[3]>XCX_NATIVE_CARRIER_RECORDS ||
       h[1]>XCX_NATIVE_ROSTER_RECORDS || h[2]>XCX_NATIVE_ROSTER_RECORDS || h[4] || h[5])return 0;
    size_t off=outer+8,used=off;
    memcpy(out->player_bytes,b,used);
    out->player_bytes[outer]=out->player_bytes[outer+3]=0;
    /* Several ids: the carrier's id comes from its own items (below). */
    out->enemy_id=multi?0:known_enemy_id;
    /* V223: the selective acknowledgements come first in the carrier (the
       original order; see xcx_native_player_packet_decode). They stay in the
       player view, in front of its property acknowledgements. */
    if((size_t)h[1]*4>size-off)goto fail;
    memcpy(out->player_bytes+used,b+off,(size_t)h[1]*4);used+=(size_t)h[1]*4;off+=(size_t)h[1]*4;
    size_t ack_offsets[XCX_NATIVE_PLAYER_ACKS];
    for(unsigned i=0;i<h[0];i++) {
        /* V222: the original entry length (11 bytes, plus the bitmap of a
           fragmented publication); see xcx_native_player_packet_ack_length. */
        size_t ack_length=xcx_native_player_packet_ack_length(b+off,size-off);
        if(!ack_length || !u64(b+off))goto fail;
        uint64_t id=u64(b+off);uint16_t sequence=u16(b+off+8);
        ack_offsets[i]=off;
        for(unsigned j=0;j<i;j++) {
            size_t earlier=ack_offsets[j];
            if(u64(b+earlier)==id && u16(b+earlier+8)==sequence)goto fail;
        }
        if(known(ids,n,id)) {
            XcxNativePlayerPropertyAck *ack=&out->enemy.acks[out->enemy.ack_count++];
            ack->native_id=id;ack->sequence=sequence;
        } else if(xcx_native_opaque_id(id)) {
            out->opaque_ack_count++;   /* V209: the original receiver's ACK of an opaque object */
        } else {
            memcpy(out->player_bytes+used,b+off,ack_length);used+=ack_length;out->player_bytes[outer]++;
        }
        off+=ack_length;
    }
    size_t roster_begin=off;
    for(unsigned i=0;i<h[2];i++) {
        if(size-off<6)goto fail;
        unsigned total=u16(b+off+2),mask=u16(b+off+4);off+=6;
        if(total<8 || total>XCX_NATIVE_METADATA_MAX || !mask)goto fail;
        unsigned power=512;while(power<total)power*=2;
        unsigned chunk=power/16,count=(total+chunk-1)/chunk;
        if(mask&~((1u<<count)-1))goto fail;
        size_t payload=0,remaining=total;
        for(unsigned j=0;j<count;j++) {
            size_t n=remaining<chunk?remaining:chunk;
            if(mask&(1u<<j))payload+=n;
            remaining-=n;
        }
        if(payload>size-off)goto fail;
        off+=payload;
    }
    memcpy(out->player_bytes+used,b+roster_begin,off-roster_begin);used+=off-roster_begin;
    unsigned publications=0,controls=0,enemy_controls=0;
    uint64_t first_host_player=0;
    XcxNativePlayerPropertyControl prior[XCX_NATIVE_PLAYER_RECORDS];
    for(unsigned i=0;i<h[3];i++) {
        if(size-off<16)goto fail;
        size_t consumed=16;
        uint64_t id=u64(b+off);
        if(b[off+14]==1) {
            /* Milestone 2 (several shared enemies only): a removal names one
               host-owned type4 object; never copied into the player view. */
            /* +15 is 2 on the original removal (V156 capture: kind1, flag2). */
            if(!multi || u16(b+off+8)!=4 || b[off+15]!=2 || (id>>48)!=1 ||
               out->enemy_removal_count>=XCX_NATIVE_CARRIER_RECORDS)goto fail;
            for(unsigned j=0;j<out->enemy_removal_count;j++)if(out->enemy_removals[j]==id)goto fail;
            out->enemy_removal_sequences[out->enemy_removal_count]=u16(b+off+12);
            out->enemy_removals[out->enemy_removal_count++]=id;
            off+=16;continue;
        }
        if(b[off+14]==0 && xcx_native_opaque_id(id)) {
            /* V209: an opaque object's kind0 control: header shape only. */
            if(u16(b+off+8) || b[off+15] || u16(b+off+10)!=u16(b+off+12))goto fail;
            out->opaque_control_count++;off+=16;continue;
        }
        if(b[off+14]==0) {
            XcxNativePlayerPropertyControl c={0};
            c.native_id=id;c.purge_sequence=u16(b+off+10);c.sequence=u16(b+off+12);
            /* Native baf440 applies each record in order; bbbdf8 kind0 only
               purges matching-ID RX history. Support the observed host update
               followed by its distinct, already pinned enemy completion.
               Framing alone may recognize that shape, never bind the ID. */
            int mixed=publications && i==1 && h[3]==2 && publications==1 &&
                !controls && first_host_player && id!=first_host_player && (id>>48)==1 &&
                (known(ids,n,id) || (framing_only && !known_enemy_id));
            /* Several shared enemies: an enemy completion control may sit
               anywhere between publications (each applies in order). */
            /* V193 (V192 manual: the host's transport blocked 122 carriers,
               the guest never created shared enemies whose records they held):
               the original publisher queues controls between publications and
               applies records in order; structure-only framing knows no ids, so
               a well-formed control frames at any position there. */
            int enemy_anywhere=multi && (known(ids,n,id) || framing_only);
            if(!id || (publications && !mixed && !enemy_anywhere) || u16(b+off+8) || b[off+15] || c.purge_sequence!=c.sequence)goto fail;
            for(unsigned j=0;j<controls+enemy_controls;j++)
                if(prior[j].native_id==id && prior[j].sequence==c.sequence)goto fail;
            if(controls+enemy_controls>=XCX_NATIVE_PLAYER_RECORDS)goto fail;
            prior[controls+enemy_controls]=c;
            if(enemy_anywhere)enemy_controls++;else controls++;
            if(mixed || known(ids,n,id) || (framing_only && enemy_anywhere))out->enemy.controls[out->enemy.control_count++]=c;
            else {
                memcpy(out->player_bytes+used,b+off,consumed);used+=consumed;out->player_bytes[outer+3]++;
            }
        } else {
            if(size-off<24)goto fail;
            unsigned type=u16(b+off+8);
            /* V232 (V231 manual: the host saw the guest's Skell run in place.
               The guest's own carrier with its Skell's whole record and, after
               it, a control of its player failed framing here, and so did the
               next one with the control first and a fragment of the Skell
               record after it. The record was never delivered whole; its
               1328-byte second fragment needs an empty carrier, which the
               guest never has in a crowded area, and the original sends
               nothing newer for an object while that waits). The rule that
               controls and publications of the validated views do not mix
               in one carrier is ours, for the player and enemy views. An
               opaque object's record belongs to neither view and is left to
               the original receiver, which applies every record in order
               (0xbaf440): it neither counts as a publication for that rule
               nor is refused after a control. */
            int opaque_record=xcx_native_opaque_type(type);
            if(controls && !opaque_record)goto fail;
            if(!opaque_record)publications++;
            if(type==4) {
                XcxNativeEnemyPropertyRecord *r=&out->enemy_records[out->enemy_record_count];
                /* Milestone 2: several shared enemies may include a natural
                   enemy's killing blow (body HP 0); framing allows it and the
                   wire admission decides per slot (allow_terminal_zero). */
                consumed=multi?xcx_native_enemy_record_decode_terminal(b+off,size-off,r):
                    xcx_native_enemy_record_decode(b+off,size-off,r);
                if(!consumed || (id>>48)!=1)goto fail;
                if(multi) {
                    /* Each record: a known id, or a new id from a full record. */
                    if(!known(ids,n,id) && r->kind!=3 && !framing_only)goto fail;
                } else if((out->enemy_id && id!=out->enemy_id) ||
                   (!out->enemy_id && r->kind!=3 && !framing_only))goto fail;
                out->enemy_record_bytes[out->enemy_record_count]=b+off;
                out->enemy_record_sizes[out->enemy_record_count]=consumed;
                if(!out->enemy_id)out->enemy_id=id;
                out->enemy_record_count++;
            } else if(type==3) {
                if(known(ids,n,id))goto fail;
                if(i==0 && (b[off+14]==2 || b[off+14]==3) && (id>>48)==1)first_host_player=id;
                consumed=24+(size_t)u16(b+off+18);
                if(consumed>size-off)goto fail;
                memcpy(out->player_bytes+used,b+off,consumed);used+=consumed;out->player_bytes[outer+3]++;
            } else if(xcx_native_opaque_type(type)) {
                /* V209: an opaque native object's publication (24-byte
                   header, payload of +18 bytes). Framing and identity
                   namespace only (peer 1 or 2 in the id's top 16 bits); the
                   original receiver owns its contents. Fragment fields as
                   the original publisher writes them: count, index, length,
                   offset, total (V107). */
                unsigned length=u16(b+off+18),offset=u16(b+off+20),total=u16(b+off+22),count=b[off+16],index=b[off+17];
                consumed=24+(size_t)length;
                if(!id || ((id>>48)!=1 && (id>>48)!=2) || (b[off+14]!=2 && b[off+14]!=3) ||
                   !count || index>=count || !length || length>total || offset>total-length ||
                   consumed>size-off || out->opaque_record_count>=XCX_NATIVE_CARRIER_RECORDS)goto fail;
                out->opaque_record_ids[out->opaque_record_count++]=id;
            } else goto fail;
        }
        off+=consumed;
    }
    if(off!=size)goto fail;
    /* A first full cannot retroactively authorize ACKs for the discovered ID,
       or permit a type3 record to impersonate that same native object. */
    put16(out->player_bytes+2,used);out->player_size=used;
    if(!xcx_native_player_packet_decode(out->player_bytes,used,&out->player))goto fail;
    /* No player ACK/record/control/fragment may name any enemy id: the known
       set or any id discovered from this carrier's type4 records. */
    for(unsigned e=0;e<out->enemy_record_count+n;e++) {
        uint64_t enemy=e<out->enemy_record_count?out->enemy_records[e].native_id:ids[e-out->enemy_record_count];
        if(!enemy)continue;
        if(!framing_only)for(unsigned i=0;i<out->player.ack_count;i++)if(out->player.acks[i].native_id==enemy)goto fail;
        for(unsigned i=0;i<out->player.record_count;i++)if(out->player.records[i].native_id==enemy)goto fail;
        for(unsigned i=0;i<out->player.control_count;i++)if(out->player.controls[i].native_id==enemy)goto fail;
        for(unsigned i=0;i<out->player.fragment_count;i++)if(out->player.fragments[i].native_id==enemy)goto fail;
    }
    /* Multi: the first record's id (set above), else the first enemy ACK or
       control, else the first known id - never an id the carrier does not
       carry while it carries another (V131: the known set changed between
       PRE and the dispatch outcome and the ids no longer matched). */
    if(multi && !out->enemy_id)
        out->enemy_id=out->enemy.ack_count?out->enemy.acks[0].native_id:
            out->enemy.control_count?out->enemy.controls[0].native_id:known_enemy_id;
    return 1;
fail:memset(out,0,sizeof *out);return 0;
}
int xcx_native_joint_packet_strip_unbound(const void *bytes,size_t size,const uint64_t *ids,unsigned n,
    unsigned char *out,size_t capacity,size_t *out_size,unsigned *stripped,uint64_t *first) {
    if(out_size)*out_size=0;
    if(stripped)*stripped=0;
    if(first)*first=0;
    if(!bytes || !out || !out_size || !stripped || !first || (n && !ids) || size<16 ||
       size>XCX_NATIVE_PLAYER_PACKET_MAX || capacity<size)return 0;
    const unsigned char *b=bytes;
    uint32_t flags=u32(b+4);
    if(u16(b)!=0x515 || u16(b+2)!=size || flags>1)return 0;
    size_t outer=flags?40:8;
    if(size<outer+8)return 0;
    const unsigned char *h=b+outer;
    if(h[0]>XCX_NATIVE_PLAYER_ACKS || h[3]>XCX_NATIVE_CARRIER_RECORDS ||
       h[1]>XCX_NATIVE_ROSTER_RECORDS || h[2]>XCX_NATIVE_ROSTER_RECORDS || h[4] || h[5])return 0;
    /* Selective acknowledgements, property acknowledgements, reliable
       messages: the original order (V223). */
    size_t off=outer+8,ack_bytes=0;
    if((size_t)h[1]*4>size-off)return 0;
    off+=(size_t)h[1]*4;
    if(!xcx_native_player_packet_acks_span(b+off,size-off,h[0],&ack_bytes))return 0;
    off+=ack_bytes;
    for(unsigned i=0;i<h[2];i++) {
        if(size-off<6)return 0;
        unsigned total=u16(b+off+2),mask=u16(b+off+4);off+=6;
        if(total<8 || total>XCX_NATIVE_METADATA_MAX || !mask)return 0;
        unsigned power=512;while(power<total)power*=2;
        unsigned chunk=power/16,count=(total+chunk-1)/chunk;
        if(mask&~((1u<<count)-1))return 0;
        size_t payload=0,remaining=total;
        for(unsigned j=0;j<count;j++){size_t m=remaining<chunk?remaining:chunk;if(mask&(1u<<j))payload+=m;remaining-=m;}
        if(payload>size-off)return 0;
        off+=payload;
    }
    memcpy(out,b,off);
    size_t used=off;unsigned removed=0,kept=0;
    for(unsigned i=0;i<h[3];i++) {
        if(size-off<16)return 0;
        unsigned kind=b[off+14],type=u16(b+off+8);uint64_t id=u64(b+off);size_t length=16;
        if(kind!=0 && kind!=1) {
            if(size-off<24)return 0;
            length=24+(size_t)u16(b+off+18);
        }
        if(length>size-off)return 0;
        if(kind==2 && type==4 && (id>>48)==1 && !known(ids,n,id)) {
            if(!removed)*first=id;
            removed++;
        } else {
            memcpy(out+used,b+off,length);used+=length;kept++;
        }
        off+=length;
    }
    if(off!=size || !removed)return 0;
    out[outer+3]=(unsigned char)kept;put16(out+2,used);
    *out_size=used;*stripped=removed;return 1;
}
int xcx_native_joint_packet_decode(const void *bytes,size_t size,uint64_t known_enemy_id,
    XcxNativeJointPacket *out) {
    if(known_enemy_id && (known_enemy_id>>48)!=1){if(out)memset(out,0,sizeof *out);return 0;}
    return decode_set(bytes,size,&known_enemy_id,known_enemy_id?1u:0u,0,0,out);
}
int xcx_native_joint_packet_decode_set(const void *bytes,size_t size,const uint64_t *ids,unsigned count,
    XcxNativeJointPacket *out) {
    return decode_set(bytes,size,ids,count,1,0,out);
}
int xcx_native_joint_packet_framing(const void *bytes,size_t size) {
    /* Structure only, so carriers of several shared enemies frame too (V135:
       the transport held 1170 multi-enemy carriers under the one-id rule). */
    XcxNativeJointPacket out;
    return decode_set(bytes,size,NULL,0,1,1,&out);
}
