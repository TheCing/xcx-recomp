#include "coop_native_player_packet.h"
#include <stdatomic.h>
#include <string.h>

static const uint16_t lengths[XCX_NATIVE_PLAYER_KEYS]={16,4,12,8,24,1,844,80,8,1};
static uint16_t u16(const unsigned char *p) { return (uint16_t)(p[0]|(uint16_t)p[1]<<8); }
static uint32_t u32(const unsigned char *p) { return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24; }
static uint64_t u64(const unsigned char *p) { return u32(p)|(uint64_t)u32(p+4)<<32; }
static void put16(unsigned char *p,size_t n) { p[0]=(unsigned char)n;p[1]=(unsigned char)(n>>8); }
static int finite32(const unsigned char *p) { return (u32(p)&UINT32_C(0x7f800000))!=UINT32_C(0x7f800000); }
static int effect18(const unsigned char *v,uint64_t source) {
    if(!v || v[0]!=10 || !u64(v+8) || (u64(v+8)>>48)!=1 ||
       (source && u64(v+8)!=source) || u32(v+16)!=18 || u32(v+20) || v[24]!=2 ||
       (u32(v+28)&UINT32_C(0x7fffffff))>UINT32_C(0x43340000) ||
       u32(v+36)!=UINT32_C(0x41a00000) ||
       u32(v+40)!=21 || u32(v+44)!=UINT32_C(0x41a00000))return 0;
    for(unsigned i=48;i<72;i++)if(v[i])return 0;
    /* Original435c00 ignores bytes1..7,25..27,73..79. Native435990 copies
       temporary stack contents there; they are not pointers or zero padding.
       Wire+32 reconstructs native status+20, a local application scalar that
       the supported566e8/569c0 receiver paths never read or copy.
       Byte72 is the original wrapping revision counter, not a boolean. */
    return 1;
}
static int effect_free(const unsigned char *v,unsigned definition,unsigned effect) {
    if(!v || v[0]!=38 || u64(v+8) || u32(v+16)!=definition || u32(v+20) || v[24]!=1 ||
       (u32(v+28)&UINT32_C(0x7fffffff))>UINT32_C(0x43340000) ||
       u32(v+36)!=UINT32_C(0x40a00000) || u32(v+40)!=effect || u32(v+44))return 0;
    for(unsigned i=48;i<72;i++)if(v[i])return 0;
    return 1;
}
static int effect81(const unsigned char *v){return effect_free(v,81,78);}
static int effect82(const unsigned char *v){return effect_free(v,82,79);}
static int effect_self(const unsigned char *v,uint64_t source,unsigned definition,
    unsigned slot,unsigned effect,uint32_t scalar) {
    if(!v || !source || v[0]!=slot || u64(v+8)!=source ||
       u32(v+16)!=definition || u32(v+20) || v[24]!=1 ||
       (u32(v+28)&UINT32_C(0x7fffffff))>UINT32_C(0x43340000) ||
       u32(v+36)!=UINT32_C(0x41a00000) || u32(v+40)!=effect || u32(v+44)!=scalar)return 0;
    for(unsigned i=48;i<72;i++)if(v[i])return 0;
    /* Same original435c00 ignored bytes and wrapping revision as status18. */
    return 1;
}
static int effect33(const unsigned char *v,uint64_t source) {
    return effect_self(v,source,33,23,51,UINT32_C(0x41a00000));
}
static int effect36(const unsigned char *v,uint64_t source) {
    return effect_self(v,source,36,26,54,UINT32_C(0x41f00000));
}

static int relaxed_marker,relaxed_fragments;
void xcx_native_player_packet_relaxed_marker(int enabled){relaxed_marker=!!enabled;}
void xcx_native_player_packet_relaxed_fragments(int enabled){relaxed_fragments=!!enabled;}
/* V222 (V221 manual: after a fast travel while riding the host sent nothing
   any more; every outbound carrier failed "property framing"). The carrier the
   host logged held an acknowledgement of the guest's Skell record, which the
   guest had sent in two fragments: 8 id bytes, 2 sequence bytes, the count
   byte 02 and one bitmap byte, 12 bytes. The original writer (0xbbd060)
   stores the fragment count at +10 and then (count+7)/8 bitmap bytes; the
   original reader (0xbbb000) reads the same. Every decoder here took 11
   bytes per entry and read the count byte as a bitmap, so each record after
   such an acknowledgement was read one or more bytes early and the whole
   carrier was refused, at send and at receive. The original repeats the
   acknowledgement while the publication is retransmitted, and the refused
   carriers were the ones that would have stopped the retransmission. */
size_t xcx_native_player_packet_ack_length(const unsigned char *entry,size_t available){
    if(!entry || available<11)return 0;
    unsigned fragments=entry[10];
    /* Strict admits only unfragmented publications, as before. */
    if(fragments && !relaxed_fragments)return 0;
    size_t length=11+(fragments+7u)/8u;
    return length<=available?length:0;
}
int xcx_native_player_packet_acks_span(const unsigned char *first,size_t available,unsigned count,size_t *span){
    size_t off=0;
    if(span)*span=0;
    if(!first || !span)return 0;
    for(unsigned i=0;i<count;i++){
        size_t n=xcx_native_player_packet_ack_length(first+off,available-off);
        if(!n)return 0;
        off+=n;
    }
    *span=off;return 1;
}
/* Relaxed status row index for keys 778..1802 (rows 3..7), 1-based; 0 otherwise. */
static unsigned extra_row(unsigned key){
    if(!relaxed_fragments || key<778 || (key&0xff)!=10)return 0;
    unsigned row=(key-10)/256;
    return row>=3 && row<XCX_NATIVE_PLAYER_ROWS_MAX?row-2:0;
}
/* Relaxed (V108): any status row the original serializer emits, checked by
   structure only. V107 manual: Arts buffs carry definitions other than the
   five captured shapes (18/33/36/81/82) and every publication with one was
   refused, so the original publisher stalled. Original435c00 walks slots
   1..62; the definition indexes the loaded status table (288 rows, at most
   512 accepted by the flow's live count check); timers, angle and parameters
   are finite floats; the source is none, this player, or a host-owned id
   (the flow checks that it is held here). Bytes 1..7, 25..27, 32..35 and
   73..79 are ignored by the original consumer. */
static int relaxed_row(const unsigned char *v,uint64_t player) {
    if(!relaxed_fragments || !v || !v[0] || v[0]>62)return 0;
    uint64_t source=u64(v+8);
    if(source && source!=player && (source>>48)!=1)return 0;
    uint32_t definition=u32(v+16);
    if(!definition || definition>=512 || u32(v+20) || !v[24] || v[24]>4 ||
       !finite32(v+28) || (u32(v+28)&UINT32_C(0x7fffffff))>UINT32_C(0x43340000) ||
       !finite32(v+36) || (u32(v+36)&UINT32_C(0x80000000)) || u32(v+40)>=1024 || !finite32(v+44))return 0;
    for(unsigned i=48;i<72;i+=4)if(!finite32(v+i))return 0;
    return 1;
}
static int known_row(const unsigned char *v,uint64_t player,int any18) {
    return effect81(v)||effect82(v)||effect33(v,player)||effect36(v,player)||(any18&&effect18(v,0))||relaxed_row(v,player);
}
/* The property stream of one complete publication: u32 key, u16 length,
   value. r->native_id and r->kind are set by the caller. */
static int parse_stream(const unsigned char *b,size_t end,XcxNativePlayerPropertyRecord *r){
    size_t off=0;
    while(off<end) {
        if(end-off<6)return 0;
        unsigned key=u32(b+off),length=u16(b+off+4);off+=6;
        unsigned extra=extra_row(key);
        if(extra) {
            unsigned bit=1u<<(extra-1);
            if((r->extra_mask&bit) || (length!=0 && length!=80) || length>end-off)return 0;
            /* Same row shapes as the first three rows; status18 also here. */
            if(length && !known_row(b+off,r->native_id,1))return 0;
            r->extra_mask|=(uint8_t)bit;r->effect_rows_extra[extra-1]=length?b+off:NULL;
            off+=length;continue;
        }
        unsigned index=key==266?11:key==522?12:key;
        if(index>12 || key==11 || key==12 || (r->key_mask&(1u<<index)) ||
           (index>=10?(length!=0 && length!=80):length!=lengths[index]) || length>end-off)return 0;
        if(index>=10) {
            if(length && !known_row(b+off,r->native_id,index==10))return 0;
            r->key_mask|=(uint16_t)(1u<<index);
            if(index==10)r->effect_row=length?b+off:NULL;
            else if(index==11)r->effect_row_second=length?b+off:NULL;
            else r->effect_row_third=length?b+off:NULL;
            off+=length;continue;
        }
        r->key_mask|=(uint16_t)(1u<<key);r->values[key]=b+off;
        /* Key9 is the native nested-state marker, not its element count.
           Status indices are independently bounded above; marker identity stays
           pinned after initial admission. A zero-length status index is the
           original deletion marker; omission never claims deletion. */
        if((key==9 && b[off]>1 && !relaxed_marker) || (key==5 && b[off]!=0))return 0;
        /* Original43ea30 and45f0ec use strlen/strcpy for the appearance
           name. The fixed wire block alone does not bound that string. */
        if(key==6 && !memchr(b+off,0,0x40))return 0;
        if(key==2 || key==3)for(unsigned j=0;j<length;j+=4)if(!finite32(b+off+j))return 0;
        off+=length;
    }
    /* Relaxed: the nested-state marker is any nonzero value after a world
       reload (1 -> 2), also alongside status rows. */
    int rows=r->effect_row||r->effect_row_second||r->effect_row_third||r->extra_mask;
    if((!r->key_mask && !r->extra_mask) || (r->kind==3 && (r->key_mask&0x3ff)!=0x3ff) ||
       (rows && (r->key_mask&(1u<<9)) && (relaxed_marker?!r->values[9][0]:r->values[9][0]!=1)))return 0;
    return 1;
}
int xcx_native_player_packet_parse_stream(const void *payload,size_t size,uint64_t native_id,uint8_t kind,
    XcxNativePlayerPropertyRecord *out){
    if(out)memset(out,0,sizeof *out);
    if(!relaxed_fragments || !payload || !out || !native_id || (kind!=2 && kind!=3) || !size ||
       size>XCX_NATIVE_PLAYER_TOTAL_MAX)return 0;
    out->native_id=native_id;out->kind=kind;
    if(!parse_stream(payload,size,out)){memset(out,0,sizeof *out);return 0;}
    return 1;
}
/* Diagnostic only: the key and check of the last value admission refusal. */
static const char *admit_check="none";static unsigned admit_key,admit_offset,admit_base,admit_value;
static int admit_refuse(const char *check,unsigned key,const unsigned char *base,const unsigned char *v,unsigned length){
    admit_check=check;admit_key=key;admit_offset=0;admit_base=admit_value=0;
    if(base && v)for(unsigned i=0;i<length;i++)if(base[i]!=v[i]){admit_offset=i;admit_base=base[i];admit_value=v[i];break;}
    return 0;
}
const char *xcx_native_player_packet_admit_reason(unsigned *key,unsigned *offset,unsigned *base,unsigned *value){
    if(key)*key=admit_key;if(offset)*offset=admit_offset;if(base)*base=admit_base;if(value)*value=admit_value;
    return admit_check;
}
int xcx_native_player_packet_strip_removal(const void *bytes,size_t size,const uint64_t *removed_ids,unsigned removed_count,
    unsigned char *out,size_t capacity,size_t *out_size,unsigned *stripped) {
    if(out_size)*out_size=0;
    if(stripped)*stripped=0;
    if(!bytes || !out || !out_size || !removed_ids || !removed_count || size<16 || size>XCX_NATIVE_PLAYER_PACKET_MAX || capacity<size)return 0;
    const unsigned char *b=bytes;
    uint32_t flags=u32(b+4);
    if(u16(b)!=0x515 || u16(b+2)!=size || flags>1)return 0;
    size_t outer=flags?40:8;
    if(size<outer+8)return 0;
    const unsigned char *h=b+outer;
    if(h[0]>XCX_NATIVE_PLAYER_ACKS || h[3]>XCX_NATIVE_CARRIER_RECORDS ||
       h[1]>XCX_NATIVE_ROSTER_RECORDS || h[2]>XCX_NATIVE_ROSTER_RECORDS || h[4] || h[5])return 0;
    /* V223: the original order is selective acknowledgements, property
       acknowledgements, reliable messages, records (see the decoder below). */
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
        for(unsigned j=0;j<count;j++){size_t n=remaining<chunk?remaining:chunk;if(mask&(1u<<j))payload+=n;remaining-=n;}
        if(payload>size-off)return 0;
        off+=payload;
    }
    memcpy(out,b,off);
    size_t used=off;unsigned removed=0,kept=0;
    for(unsigned i=0;i<h[3];i++) {
        if(size-off<16)return 0;
        unsigned kind=b[off+14],type=u16(b+off+8);size_t n=16;
        if(kind==1) {
            int known=0;uint64_t id=u64(b+off);
            for(unsigned k=0;k<removed_count;k++)if(id && removed_ids[k]==id)known=1;
            if(type!=4 || !known)return 0;
            removed++;off+=16;continue;
        }
        if(kind!=0){if(size-off<24)return 0;n=24+(size_t)u16(b+off+18);if(n>size-off)return 0;}
        memcpy(out+used,b+off,n);used+=n;off+=n;kept++;
    }
    if(off!=size || !removed || (!kept && !h[0]))return 0;
    out[outer+3]=(unsigned char)kept;put16(out+2,used);
    *out_size=used;
    if(stripped)*stripped=removed;
    return 1;
}
int xcx_native_player_packet_decode(const void *bytes,size_t size,XcxNativePlayerPacket *out) {
    XcxNativePlayerPacket p;memset(&p,0,sizeof p);
    if(out)memset(out,0,sizeof *out);
    if(!bytes || !out || size<16 || size>XCX_NATIVE_PLAYER_PACKET_MAX)return 0;
    const unsigned char *b=bytes;
    uint32_t flags=u32(b+4);
    if(u16(b)!=0x515 || u16(b+2)!=size || flags>1)return 0;
    size_t outer=flags?40:8;
    if(size<outer+8)return 0;
    const unsigned char *h=b+outer;size_t off=outer+8;
    if(h[0]>XCX_NATIVE_PLAYER_ACKS || h[3]>XCX_NATIVE_PLAYER_RECORDS ||
       h[1]>XCX_NATIVE_ROSTER_RECORDS || h[2]>XCX_NATIVE_ROSTER_RECORDS || h[4] || h[5])return 0;
    /* V223 (V222 manual: 30 of 30 logged framing failures on the guest were
       carriers holding both kinds of acknowledgement). The original builder
       writes the selective acknowledgements of the reliable channel first
       (0xbc40c0), then the property acknowledgements (0xbbd060), then the
       reliable messages (0xbc3960), then the records; the original reader
       (0xbaf440) takes them in that order (0xbc3e20, 0xbbb000 per entry,
       0xbc41a0, 0xbbbdf8 per record). Every decoder here had the two
       acknowledgement sections the other way round. While every property
       acknowledgement was framed as 11 bytes the two orders had the same
       total length, so the sections after them were still found; the
       acknowledgements themselves were read from the wrong bytes (their ids
       then matched nothing, the roster view carried property bytes as
       selective acknowledgements). With the original entry length (V222) the
       misplaced read also changed the length, and such carriers failed. */
    size_t sack_begin=off;
    if((size_t)h[1]*4>size-off)return 0;
    off+=(size_t)h[1]*4;
    size_t sack_end=off;
    p.ack_count=h[0];
    for(unsigned i=0;i<p.ack_count;i++) {
        /* Strict: only complete single-fragment publications are admitted
           below, so an acknowledgement of a fragmented one has no local
           source. Relaxed (V107): fragments are admitted, and so are their
           acknowledgements (V222: count byte and bitmap, original length). */
        size_t ack_length=xcx_native_player_packet_ack_length(b+off,size-off);
        if(!ack_length)return 0;
        p.acks[i].native_id=u64(b+off);p.acks[i].sequence=u16(b+off+8);
        if(!p.acks[i].native_id)return 0;
        for(unsigned j=0;j<i;j++)if(p.acks[j].native_id==p.acks[i].native_id &&
            p.acks[j].sequence==p.acks[i].sequence)return 0;
        off+=ack_length;
    }
    size_t roster_begin=off;
    /* Locate the end of the roster span without touching native memory.
       Its actual shape is also checked by the existing shared decoder. */
    for(unsigned i=0;i<h[2];i++) {
        if(size-off<6)return 0;
        unsigned total=u16(b+off+2),mask=u16(b+off+4);off+=6;
        if(total<8 || total>XCX_NATIVE_METADATA_MAX || !mask)return 0;
        unsigned power=512;while(power<total)power*=2;
        unsigned chunk=power/16,count=(total+chunk-1)/chunk;
        if(mask&~((1u<<count)-1))return 0;
        size_t payload=0,remaining=total;
        for(unsigned j=0;j<count;j++) {
            size_t n=remaining<chunk?remaining:chunk;
            if(mask&(1u<<j))payload+=n;
            remaining-=n;
        }
        if(payload>size-off)return 0;
        off+=payload;
    }
    size_t roster_end=off;
    for(unsigned i=0;i<h[3];i++) {
        if(size-off<16)return 0;
        if(b[off+14]==0) {
            XcxNativePlayerPropertyControl *control=&p.controls[p.control_count++];
            control->native_id=u64(b+off);control->purge_sequence=u16(b+off+10);
            control->sequence=u16(b+off+12);
            if(!control->native_id || u16(b+off+8) || b[off+15] ||
               control->purge_sequence!=control->sequence || p.record_count || p.fragment_count)return 0;
            for(unsigned j=0;j+1<p.control_count;j++)
                if(p.controls[j].native_id==control->native_id &&
                   p.controls[j].sequence==control->sequence)return 0;
            off+=16;continue;
        }
        if(p.control_count || size-off<24)return 0;
        if(relaxed_fragments && b[off+16]!=1) {
            /* Relaxed (V107): one fragment of an original multi-fragment
               publication. Framing, identity and sequence only here; the
               flow reassembles inbound fragments and parses the complete
               stream before the last fragment reaches native code. */
            XcxNativePlayerPropertyFragment *f=&p.fragments[p.fragment_count];
            f->native_id=u64(b+off);f->purge_sequence=u16(b+off+10);f->sequence=u16(b+off+12);
            f->kind=b[off+14];f->count=b[off+16];f->index=b[off+17];
            f->length=u16(b+off+18);f->offset=u16(b+off+20);f->total=u16(b+off+22);
            if(!f->native_id || u16(b+off+8)!=3 || !xcx_native_player_publication_cutoff(f->sequence,f->purge_sequence) ||
               (f->kind!=2 && f->kind!=3) || b[off+15] || f->count<2 || f->count>XCX_NATIVE_PLAYER_FRAGMENTS_MAX ||
               f->index>=f->count || !f->length || f->length>XCX_NATIVE_PLAYER_CHUNK_MAX ||
               f->total>XCX_NATIVE_PLAYER_TOTAL_MAX || f->length>=f->total || f->offset>f->total-f->length)return 0;
            for(unsigned j=0;j<p.fragment_count;j++)
                if(p.fragments[j].native_id==f->native_id && p.fragments[j].sequence==f->sequence &&
                   p.fragments[j].index==f->index)return 0;
            off+=24;if(f->length>size-off)return 0;
            f->payload=b+off;off+=f->length;p.fragment_count++;
            continue;
        }
        unsigned record_index=p.record_count++;
        XcxNativePlayerPropertyRecord *r=&p.records[record_index];
        p.record_bytes[record_index]=b+off;
        r->native_id=u64(b+off);r->sequence=u16(b+off+12);r->kind=b[off+14];
        r->purge_sequence=u16(b+off+10);
        if(!r->native_id || u16(b+off+8)!=3 || !xcx_native_player_publication_cutoff(r->sequence,r->purge_sequence) ||
           (r->kind!=2 && r->kind!=3) || b[off+15] || b[off+16]!=1 || b[off+17] || u16(b+off+20))return 0;
        size_t n=u16(b+off+18);
        if(!n || n>(relaxed_fragments?XCX_NATIVE_PLAYER_CHUNK_MAX:XCX_NATIVE_PLAYER_PAYLOAD_MAX) || u16(b+off+22)!=n)return 0;
        p.record_sizes[record_index]=24+n;
        off+=24;if(n>size-off)return 0;
        if(!parse_stream(b+off,n,r))return 0;
        off+=n;
    }
    if(off!=size)return 0;
    /* The roster view: the selective acknowledgements and the reliable
       messages, which the property acknowledgements separate in the carrier. */
    size_t sack_bytes=sack_end-sack_begin;
    p.roster_size=outer+8+sack_bytes+(roster_end-roster_begin);
    memcpy(p.roster_bytes,b,outer+8);
    p.roster_bytes[outer]=p.roster_bytes[outer+3]=0;
    memcpy(p.roster_bytes+outer+8,b+sack_begin,sack_bytes);
    memcpy(p.roster_bytes+outer+8+sack_bytes,b+roster_begin,roster_end-roster_begin);
    put16(p.roster_bytes+2,p.roster_size);
    XcxNativeSessionRosterPacket roster;
    if(!xcx_native_session_roster_decode(p.roster_bytes,p.roster_size,&roster))return 0;
    *out=p;
    /* This second decode fixes borrowed pointers to the caller-owned copy. */
    if(!xcx_native_session_roster_decode(out->roster_bytes,out->roster_size,&out->roster)) {
        memset(out,0,sizeof *out);return 0;
    }
    return 1;
}

int xcx_native_player_packet_ack_view(const void *bytes,size_t size,unsigned char *out,size_t capacity,
    size_t *out_size,unsigned *acks) {
    if(out_size)*out_size=0;
    if(acks)*acks=0;
    if(!bytes || !out || !out_size || !acks || size<16 || size>XCX_NATIVE_PLAYER_PACKET_MAX)return 0;
    const unsigned char *b=bytes;
    uint32_t flags=u32(b+4);
    if(u16(b)!=0x515 || u16(b+2)!=size || flags>1)return 0;
    size_t outer=flags?40:8;
    if(size<outer+8)return 0;
    const unsigned char *h=b+outer;
    if(h[0]>XCX_NATIVE_PLAYER_ACKS || h[3]>XCX_NATIVE_CARRIER_RECORDS ||
       h[1]>XCX_NATIVE_ROSTER_RECORDS || h[2]>XCX_NATIVE_ROSTER_RECORDS || h[4] || h[5])return 0;
    if(!h[0] || !h[3])return 0;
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
        for(unsigned j=0;j<count;j++){size_t n=remaining<chunk?remaining:chunk;if(mask&(1u<<j))payload+=n;remaining-=n;}
        if(payload>size-off)return 0;
        off+=payload;
    }
    if(off>capacity)return 0;
    memcpy(out,b,off);
    out[outer+3]=0;put16(out+2,off);
    *out_size=off;*acks=h[0];return 1;
}
int xcx_native_player_packet_property_view(const void *bytes,size_t size,unsigned char *out,size_t capacity,
    size_t *out_size) {
    if(out_size)*out_size=0;
    if(!bytes || !out || !out_size || size<16 || size>XCX_NATIVE_PLAYER_PACKET_MAX)return 0;
    const unsigned char *b=bytes;
    uint32_t flags=u32(b+4);
    if(u16(b)!=0x515 || u16(b+2)!=size || flags>1)return 0;
    size_t outer=flags?40:8;
    if(size<outer+8)return 0;
    const unsigned char *h=b+outer;
    if(h[0]>XCX_NATIVE_PLAYER_ACKS || h[3]>XCX_NATIVE_CARRIER_RECORDS ||
       h[1]>XCX_NATIVE_ROSTER_RECORDS || h[2]>XCX_NATIVE_ROSTER_RECORDS || h[4] || h[5])return 0;
    if(!h[0] && !h[3])return 0;
    /* V223: selective acknowledgements, property acknowledgements, reliable
       messages (the original order; see xcx_native_player_packet_decode). */
    size_t sack_begin=outer+8,off=sack_begin,ack_bytes=0;
    if((size_t)h[1]*4>size-off)return 0;
    off+=(size_t)h[1]*4;
    size_t sack_end=off;
    if(!xcx_native_player_packet_acks_span(b+off,size-off,h[0],&ack_bytes))return 0;
    off+=ack_bytes;
    size_t roster_begin=off;
    for(unsigned i=0;i<h[2];i++) {
        if(size-off<6)return 0;
        unsigned total=u16(b+off+2),mask=u16(b+off+4);off+=6;
        if(total<8 || total>XCX_NATIVE_METADATA_MAX || !mask)return 0;
        unsigned power=512;while(power<total)power*=2;
        unsigned chunk=power/16,count=(total+chunk-1)/chunk;
        if(mask&~((1u<<count)-1))return 0;
        size_t payload=0,remaining=total;
        for(unsigned j=0;j<count;j++) {
            size_t n=remaining<chunk?remaining:chunk;
            if(mask&(1u<<j))payload+=n;
            remaining-=n;
        }
        if(payload>size-off)return 0;
        off+=payload;
    }
    size_t roster_end=off,view=size-(sack_end-sack_begin)-(roster_end-roster_begin);
    if(view>capacity)return 0;
    memcpy(out,b,sack_begin);
    out[outer+1]=out[outer+2]=0;
    memcpy(out+sack_begin,b+sack_end,roster_begin-sack_end);                    /* property acknowledgements */
    memcpy(out+sack_begin+(roster_begin-sack_end),b+roster_end,size-roster_end);  /* records */
    put16(out+2,view);
    /* The caller re-admits this exact view through the full property gate. */
    *out_size=view;return 1;
}
int xcx_native_player_packet_roster_view(const void *bytes,size_t size,unsigned char *out,size_t capacity,
    size_t *out_size,unsigned *fragments) {
    if(out_size)*out_size=0;
    if(fragments)*fragments=0;
    if(!bytes || !out || !out_size || size<16 || size>XCX_NATIVE_PLAYER_PACKET_MAX)return 0;
    const unsigned char *b=bytes;
    uint32_t flags=u32(b+4);
    if(u16(b)!=0x515 || u16(b+2)!=size || flags>1)return 0;
    size_t outer=flags?40:8;
    if(size<outer+8)return 0;
    const unsigned char *h=b+outer;
    if(h[0]>XCX_NATIVE_PLAYER_ACKS || h[3]>XCX_NATIVE_CARRIER_RECORDS ||
       h[1]>XCX_NATIVE_ROSTER_RECORDS || h[2]>XCX_NATIVE_ROSTER_RECORDS || h[4] || h[5])return 0;
    /* Reliable gameplay subrecords precede property records. Only the
       property acknowledgements before them are skipped; the property bytes
       after the roster span are never parsed here, so an unsupported status
       row cannot hide the reliable messages that share its native carrier. */
    /* V223: selective acknowledgements, property acknowledgements, reliable
       messages (the original order; see xcx_native_player_packet_decode). */
    size_t sack_begin=outer+8,off=sack_begin,ack_bytes=0;
    if((size_t)h[1]*4>size-off)return 0;
    off+=(size_t)h[1]*4;
    size_t sack_end=off;
    if(!xcx_native_player_packet_acks_span(b+off,size-off,h[0],&ack_bytes))return 0;
    off+=ack_bytes;
    size_t roster_begin=off;
    for(unsigned i=0;i<h[2];i++) {
        if(size-off<6)return 0;
        unsigned total=u16(b+off+2),mask=u16(b+off+4);off+=6;
        if(total<8 || total>XCX_NATIVE_METADATA_MAX || !mask)return 0;
        unsigned power=512;while(power<total)power*=2;
        unsigned chunk=power/16,count=(total+chunk-1)/chunk;
        if(mask&~((1u<<count)-1))return 0;
        size_t payload=0,remaining=total;
        for(unsigned j=0;j<count;j++) {
            size_t n=remaining<chunk?remaining:chunk;
            if(mask&(1u<<j))payload+=n;
            remaining-=n;
        }
        if(payload>size-off)return 0;
        off+=payload;
    }
    size_t sack_bytes=sack_end-sack_begin,view=outer+8+sack_bytes+(off-roster_begin);
    if(!h[1] && !h[2])return 0;
    if(view>capacity)return 0;
    memcpy(out,b,outer+8);
    out[outer]=out[outer+3]=0;
    memcpy(out+outer+8,b+sack_begin,sack_bytes);
    memcpy(out+outer+8+sack_bytes,b+roster_begin,off-roster_begin);
    put16(out+2,view);
    XcxNativeSessionRosterPacket roster;
    if(!xcx_native_session_roster_decode(out,view,&roster))return 0;
    *out_size=view;if(fragments)*fragments=h[2];
    return 1;
}

/* V253 (automated V252 run native-auto-v252-20261122-235914: the host's
   player carried three status effects when the guest joined, so the first
   whole record the guest received already held their rows, key mask 0x1fff;
   the admission below takes a first record only without rows, passthrough
   passed that refusal with no baseline, and the original reader then ran
   against an expected id of 0 and the process stopped). The original writes
   the rows into the whole record; this takes the baseline from such a first
   whole record exactly as the admission does from one without rows. */
int xcx_native_player_packet_first_full(const XcxNativePlayerPacket *p,
    const XcxNativePlayerPacketTicket *ticket,XcxNativePlayerBaseline *out) {
    if(!p || !ticket || !out || out->valid || p->record_count!=1 || p->control_count || p->fragment_count ||
       (ticket->peer_id!=1 && ticket->peer_id!=2))return 0;
    const XcxNativePlayerPropertyRecord *r=&p->records[0];
    if(r->kind!=3 || (r->key_mask&0x3ff)!=0x3ff || !r->native_id || (r->native_id>>48)!=ticket->peer_id ||
       (ticket->native_id && r->native_id!=ticket->native_id) ||
       !xcx_native_player_publication_cutoff(r->sequence,r->purge_sequence))return 0;
    XcxNativePlayerBaseline next={0};size_t offset=0;
    for(unsigned k=0;k<XCX_NATIVE_PLAYER_KEYS;k++) {
        if(!r->values[k])return 0;
        memcpy(next.values+offset,r->values[k],lengths[k]);offset+=lengths[k];
    }
    next.valid=1;next.native_id=r->native_id;next.peer_id=ticket->peer_id;next.last_sequence=r->sequence;
    next.effect_seen=(r->key_mask&(1u<<10)) && r->effect_row;
    next.effect_second_seen=next.effect_seen && (r->key_mask&(1u<<11)) && r->effect_row_second;
    next.effect_third_seen=next.effect_second_seen && (r->key_mask&(1u<<12)) && r->effect_row_third;
    *out=next;return 1;
}
int xcx_native_player_packet_track(const XcxNativePlayerPacket *p,unsigned peer_id,XcxNativePlayerBaseline *io) {
    if(!p || !io || (peer_id!=1 && peer_id!=2))return 0;
    for(unsigned i=0;i<p->record_count && i<XCX_NATIVE_PLAYER_RECORDS;i++) {
        const XcxNativePlayerPropertyRecord *r=&p->records[i];
        if(!r->native_id || (r->native_id>>48)!=peer_id || (io->valid && r->native_id!=io->native_id))continue;
        if(!io->valid) {
            if(r->kind!=3)continue;   /* the object's values start with a whole record */
            memset(io,0,sizeof *io);size_t offset=0;
            for(unsigned k=0;k<XCX_NATIVE_PLAYER_KEYS;k++) {
                if((r->key_mask&(1u<<k)) && r->values[k])memcpy(io->values+offset,r->values[k],lengths[k]);
                offset+=lengths[k];
            }
            io->valid=1;io->native_id=r->native_id;io->peer_id=peer_id;io->last_sequence=r->sequence;
        } else {
            uint16_t difference=(uint16_t)(r->sequence-io->last_sequence);
            if(!difference || difference>=0x8000)continue;   /* an older or repeated publication */
            io->last_sequence=r->sequence;
            if((r->key_mask&(1u<<9)) && r->values[9] && r->values[9][0])io->values[997]=r->values[9][0];
        }
        if((r->key_mask&(1u<<10)) && r->effect_row)io->effect_seen=1;
        if((r->key_mask&(1u<<11)) && r->effect_row_second)io->effect_second_seen=1;
        if((r->key_mask&(1u<<12)) && r->effect_row_third)io->effect_third_seen=1;
    }
    /* A whole record sent in fragments: the object exists once the original
       has put it together; its values are not read here. */
    for(unsigned i=0;!io->valid && i<p->fragment_count && i<XCX_NATIVE_PLAYER_RECORDS;i++) {
        const XcxNativePlayerPropertyFragment *f=&p->fragments[i];
        if(f->kind!=3 || !f->native_id || (f->native_id>>48)!=peer_id)continue;
        memset(io,0,sizeof *io);io->valid=1;io->native_id=f->native_id;io->peer_id=peer_id;io->last_sequence=f->sequence;
    }
    return io->valid;
}
int xcx_native_player_packet_admit(const XcxNativePlayerPacket *p,
    const XcxNativePlayerPacketTicket *ticket,XcxNativePlayerBaseline *out) {
    if(!p || !ticket || !out || (ticket->peer_id!=1 && ticket->peer_id!=2) ||
       p->ack_count>XCX_NATIVE_PLAYER_ACKS || p->record_count>XCX_NATIVE_PLAYER_RECORDS ||
       p->control_count>XCX_NATIVE_PLAYER_RECORDS || p->record_count+p->control_count>XCX_NATIVE_PLAYER_RECORDS ||
       p->fragment_count>XCX_NATIVE_PLAYER_RECORDS || p->record_count+p->fragment_count>XCX_NATIVE_PLAYER_RECORDS ||
       ((p->record_count || p->fragment_count) && p->control_count) || (p->fragment_count && !relaxed_fragments) ||
       ticket->pending_ack_count>XCX_NATIVE_PLAYER_ACKS ||
       (ticket->pending_ack_count && !ticket->pending_acks) || ticket->battle_scalar_max<0 ||
       ticket->body_hp_max<0 || ticket->allow_status82>1 || ticket->allow_status81>1 ||
       ticket->allow_status33>1 || ticket->allow_status36>1 || ticket->body_hp_policy>3 ||
       ticket->body_hp_policy==XCX_NATIVE_PLAYER_HP_NO_REVIVE ||
       (ticket->body_hp_policy && (ticket->body_hp_max<=0 || !ticket->baseline || !ticket->baseline->valid)) ||
       (ticket->effect_source_id && (ticket->effect_source_id>>48)!=1))return 0;
    XcxNativePlayerBaseline next={0};
    if(ticket->baseline)next=*ticket->baseline;
    if(next.effect_seen>1 || next.effect82_seen>1 || next.effect81_seen>1 || next.effect_second_seen>1 || next.effect18_seen>1 ||
       next.effect33_seen>1 || next.effect36_seen>1 || next.effect_third_seen>1 ||
       ((next.effect82_seen||next.effect81_seen||next.effect_second_seen||next.effect18_seen||
         next.effect33_seen||next.effect36_seen)&&!next.effect_seen) ||
       (!relaxed_fragments && next.effect_second_seen&&!next.effect82_seen&&!next.effect81_seen&&!next.effect33_seen&&!next.effect36_seen) ||
       (next.effect_third_seen&&!next.effect_second_seen) ||
       (!next.valid && next.effect_seen) ||
       (next.valid && (next.valid!=1 || next.peer_id!=ticket->peer_id || !next.native_id ||
       (next.native_id>>48)!=ticket->peer_id || next.wire_slot ||
       (ticket->native_id && next.native_id!=ticket->native_id))))return 0;
    for(unsigned i=0;i<p->ack_count;i++) {
        int found=0;
        for(size_t j=0;j<ticket->pending_ack_count;j++)
            if(p->acks[i].native_id==ticket->pending_acks[j].native_id &&
               p->acks[i].sequence==ticket->pending_acks[j].sequence)found=1;
        if(!found)return 0;
    }
    for(unsigned i=0;i<p->control_count;i++) {
        const XcxNativePlayerPropertyControl *control=&p->controls[i];
        if(!next.valid || control->native_id!=next.native_id ||
           control->sequence!=next.last_sequence || control->purge_sequence!=control->sequence)return 0;
        for(unsigned j=0;j<i;j++)if(p->controls[j].native_id==control->native_id &&
            p->controls[j].sequence==control->sequence)return 0;
    }
    for(unsigned i=0;i<p->record_count;i++) {
        const XcxNativePlayerPropertyRecord *r=&p->records[i];
        if(!r->native_id || (r->native_id>>48)!=ticket->peer_id ||
           !xcx_native_player_publication_cutoff(r->sequence,r->purge_sequence) ||
           (ticket->native_id && r->native_id!=ticket->native_id) ||
           (r->kind!=2 && r->kind!=3) || (!r->key_mask && !r->extra_mask) || (r->key_mask&~0x1fffu) ||
           (r->kind==3 && (r->key_mask&0x3ff)!=0x3ff) ||
           (!next.valid && (r->kind!=3 || r->key_mask!=0x3ff)) ||
           (!(r->key_mask&(1u<<10)) && r->effect_row) ||
           (!(r->key_mask&(1u<<11)) && r->effect_row_second) ||
           (!(r->key_mask&(1u<<12)) && r->effect_row_third) ||
           (next.valid && r->native_id!=next.native_id))return 0;
        uint16_t difference=next.valid?(uint16_t)(r->sequence-next.last_sequence):1;
        if(next.valid && difference==0x8000)return 0;
        /* Relaxed (V108): other definitions also leave effect_seen alone, so
           only recorded status18 history requires the enemy source. */
        if((next.effect18_seen || (!relaxed_fragments && next.effect_seen&&!next.effect82_seen&&!next.effect81_seen&&
           !next.effect33_seen&&!next.effect36_seen)) && !ticket->effect_source_id)return 0;
        if(next.effect82_seen&&!ticket->allow_status82)return 0;
        if(next.effect81_seen&&!ticket->allow_status81)return 0;
        if(next.effect33_seen&&!ticket->allow_status33)return 0;
        if(next.effect36_seen&&!ticket->allow_status36)return 0;
        unsigned first_seen=next.effect_seen,second_seen=next.effect_second_seen;
        for(unsigned index=0;index<3;index++)if(r->key_mask&(1u<<(10+index))) {
            const unsigned char *row=index==2?r->effect_row_third:index?r->effect_row_second:r->effect_row;
            unsigned is82=row&&effect82(row),is81=row&&effect81(row);
            unsigned seen=index==2?next.effect_third_seen:index?next.effect_second_seen:next.effect_seen;
            unsigned is33=row&&effect33(row,r->native_id),is36=row&&effect36(row,r->native_id);
            unsigned is18=row&&!index&&ticket->effect_source_id&&effect18(row,ticket->effect_source_id);
            unsigned other=row&&!is82&&!is81&&!is33&&!is36&&!is18&&relaxed_row(row,r->native_id);
            if(!next.valid || (relaxed_marker?!next.values[997]:next.values[997]!=1) ||
               (index&&!first_seen&&!r->effect_row) ||
               (index==2&&!second_seen&&!r->effect_row_second) ||
               (is82&&!ticket->allow_status82) || (is81&&!ticket->allow_status81) ||
               (is33&&!ticket->allow_status33) || (is36&&!ticket->allow_status36) ||
               (row?!(is82||is81||is33||is36||is18||other):!seen) ||
               ((r->key_mask&(1u<<9)) && (!r->values[9] || (relaxed_marker?!r->values[9][0]:r->values[9][0]!=1))) ||
               (!seen && (!difference || difference>=0x8000)))return 0;
            if(difference && difference<0x8000) {
                next.effect_seen=1;
                if(is82)next.effect82_seen=1;
                else if(is81)next.effect81_seen=1;
                else if(is33)next.effect33_seen=1;
                else if(is36)next.effect36_seen=1;
                else if(is18)next.effect18_seen=1;
                if(index==1)next.effect_second_seen=1;
                else if(index==2)next.effect_third_seen=1;
            }
        }
        /* Relaxed (V107) rows 3..7: the same row shapes, structural only;
           the flow independently checks every inbound status18 source. */
        for(unsigned x=0;x<XCX_NATIVE_PLAYER_ROWS_MAX-3;x++)if(r->extra_mask&(1u<<x)) {
            const unsigned char *row=r->effect_rows_extra[x];
            if(!relaxed_fragments || !next.valid || (row && !known_row(row,r->native_id,1)) ||
               ((r->key_mask&(1u<<9)) && (!r->values[9] || !r->values[9][0])))
                return admit_refuse("relaxed status row",10+256*(x+3),NULL,NULL,0);
        }
        size_t offset=0;
        for(unsigned k=0;k<XCX_NATIVE_PLAYER_KEYS;k++) {
            if(r->key_mask&(1u<<k)) {
                const unsigned char *v=r->values[k];if(!v)return 0;
                if((k==5 && v[0]) || (k==9 && v[0]>1 && !relaxed_marker))return admit_refuse("key5/key9 value",k,NULL,v,1);
                if(k==6 && !memchr(v,0,0x40))return 0;
                if(k==2 || k==3)for(unsigned j=0;j<lengths[k];j+=4)if(!finite32(v+j))return 0;
                if(k==8 && ticket->battle_scalar_max>0 &&
                   (v[0]>1 || u32(v+4)>(uint32_t)ticket->battle_scalar_max))return 0;
                if(k==7 && ticket->body_hp_max>0 &&
                   (v[0]!=1 || (!u32(v+4) && !(ticket->body_hp_policy&XCX_NATIVE_PLAYER_HP_ZERO)) ||
                    u32(v+4)>(uint32_t)ticket->body_hp_max))return 0;
                if(k==7 && (ticket->body_hp_policy&XCX_NATIVE_PLAYER_HP_NO_REVIVE) && u32(v+4) &&
                   difference && difference<0x8000)return 0;
                if(next.valid && k!=2 && k!=3 && k!=4 && memcmp(next.values+offset,v,lengths[k])) {
                    if(k==7) {
                        /* Native43e818 publishes signed bank2 bodyHP. Healing
                           and older retained snapshots may exceed live HP;
                           their original bytes need independent caller proof. */
                        if(ticket->body_hp_max<=0 || next.values[offset]!=1 ||
                           memcmp(next.values+offset,v,4) ||
                           memcmp(next.values+offset+8,v+8,72))
                            return admit_refuse(ticket->body_hp_max<=0?"key7 no HP bound":"key7 pinned selector/parts",k,next.values+offset,v,80);
                    } else if(k==9 && relaxed_marker) {
                        /* Relaxed: the nested-state marker moves on a world
                           reload (1 -> 2). Keep it nonzero; newer wins. */
                        if(!v[0])return 0;
                        if(difference && difference<0x8000)next.values[offset]=v[0];
                    } else {
                        /* Original43e93c publishes bank2's scalar, consumed through
                           battle virtual+150. It can rise or fall during combat.
                           Only the explicit living-mode caller supplies a bound. */
                        if(k!=8 || ticket->battle_scalar_max<=0 || next.values[offset]>1 ||
                           memcmp(next.values+offset+1,v+1,3))return admit_refuse("pinned key changed",k,next.values+offset,v,lengths[k]);
                        if(!v[0]) {
                            /* A queued absent snapshot may precede activation.
                               It cannot erase the marker, alter the absent scalar,
                               or contradict an equal/newer publication. */
                            if(next.values[offset]!=1 || difference<=0x8000 ||
                               memcmp(next.values+offset+4,v+4,4))return 0;
                        } else if(!next.values[offset]) {
                            /* Original43e93c marks the first changed local scalar
                               present. Commit that one-way marker only when newer. */
                            if(!difference || difference>=0x8000)return 0;
                            next.values[offset]=1;
                        }
                    }
                }
                if(!next.valid)memcpy(next.values+offset,v,lengths[k]);
            }
            offset+=lengths[k];
        }
        if(!next.valid) {
            next.valid=1;next.native_id=r->native_id;next.peer_id=ticket->peer_id;
            next.last_sequence=r->sequence;next.wire_slot=0;
        } else {
            if(difference && difference<0x8000)next.last_sequence=r->sequence;
        }
    }
    /* Relaxed (V107) fragments: the expected peer object, a valid cutoff
       and no ambiguous half-range sequence. Values are unknown until
       reassembly, so the baseline is neither read nor advanced here. */
    for(unsigned i=0;i<p->fragment_count;i++) {
        const XcxNativePlayerPropertyFragment *f=&p->fragments[i];
        if(!f->native_id || (f->native_id>>48)!=ticket->peer_id ||
           (ticket->native_id && f->native_id!=ticket->native_id) ||
           (next.valid && f->native_id!=next.native_id) ||
           !xcx_native_player_publication_cutoff(f->sequence,f->purge_sequence) ||
           (f->kind!=2 && f->kind!=3) || (!next.valid && f->kind!=3) ||
           (next.valid && (uint16_t)(f->sequence-next.last_sequence)==0x8000))
            return admit_refuse("relaxed fragment identity/sequence",0,NULL,NULL,0);
    }
    *out=next;return 1;
}

/* V209: opaque native object registry (see coop_native_player_packet.h). */
static atomic_int opaque_enabled;
static _Atomic uint64_t opaque_list[XCX_NATIVE_OPAQUE_IDS];
static atomic_uint opaque_used;
void xcx_native_opaque_enable(int enabled){atomic_store(&opaque_enabled,!!enabled);}
int xcx_native_opaque_enabled(void){return atomic_load(&opaque_enabled);}
int xcx_native_opaque_type(unsigned type){return atomic_load(&opaque_enabled) && type==XCX_NATIVE_OPAQUE_TYPE_SKELL;}
int xcx_native_opaque_id(uint64_t id){
    if(!id || !atomic_load(&opaque_enabled))return 0;
    unsigned n=atomic_load(&opaque_used);if(n>XCX_NATIVE_OPAQUE_IDS)n=XCX_NATIVE_OPAQUE_IDS;
    for(unsigned i=0;i<n;i++)if(atomic_load(&opaque_list[i])==id)return 1;
    return 0;
}
void xcx_native_opaque_add(uint64_t id){
    if(!id || xcx_native_opaque_id(id))return;
    unsigned slot=atomic_fetch_add(&opaque_used,1);
    if(slot<XCX_NATIVE_OPAQUE_IDS)atomic_store(&opaque_list[slot],id);
}
unsigned xcx_native_opaque_ids(uint64_t *out,unsigned capacity){
    unsigned n=atomic_load(&opaque_used),k=0;if(n>XCX_NATIVE_OPAQUE_IDS)n=XCX_NATIVE_OPAQUE_IDS;
    for(unsigned i=0;i<n && k<capacity;i++){uint64_t v=atomic_load(&opaque_list[i]);if(v)out[k++]=v;}
    return k;
}
