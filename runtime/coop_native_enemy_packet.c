#include "coop_native_enemy_packet.h"
#include <string.h>

static const uint16_t lengths[XCX_NATIVE_ENEMY_KEYS]={16,4,12,8,4,24,8,80,16,8,1};
static const uint16_t offsets[XCX_NATIVE_ENEMY_KEYS]={0,16,20,32,40,44,68,76,156,172,180};
static uint16_t u16(const unsigned char *p) { return (uint16_t)(p[0]|(uint16_t)p[1]<<8); }
static uint32_t u32(const unsigned char *p) { return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24; }
static uint64_t u64(const unsigned char *p) { return u32(p)|(uint64_t)u32(p+4)<<32; }
static int effect22(const unsigned char *v) {
    uint64_t source=u64(v+8);
    if(v[0]!=14 || (source>>48)<1 || (source>>48)>2 ||
       u32(v+16)!=22 || u32(v+20) || v[24]!=1 ||
       (u32(v+28)&UINT32_C(0x7fffffff))>UINT32_C(0x43340000) ||
       u32(v+36)!=UINT32_C(0x41a00000) || u32(v+40)!=25 ||
       u32(v+44)!=UINT32_C(0x41700000))return 0;
    for(unsigned i=48;i<72;i++)if(v[i])return 0;
    /* Original435c00 uses the same80-byte row as player status. Bytes1..7,
       25..27 and73..79 are ignored; +32 is the source-local scalar omitted
       by the receiver. Byte72 is the wrapping native revision. */
    return 1;
}
static int relaxed_parts;
void xcx_native_enemy_packet_relaxed_parts(int enabled){relaxed_parts=!!enabled;}
static int finite(const unsigned char *p){return (u32(p)&UINT32_C(0x7f800000))!=UINT32_C(0x7f800000);}
/* Relaxed (milestone 1): any status row the original serializer emits on an
   enemy, checked by structure only (V120 fight: a player applied definition
   31 to enemy 2042; the status22-only decoder refused it and the host held
   every later enemy publication). Original435c00 walks slots 1..62; the
   definition indexes the loaded status table; timers, angle and parameters
   are finite; the source is none or a player (namespace 1/2). Bytes 1..7,
   25..27, 32..35 and 73..79 are ignored by the original consumer. */
static int enemy_status_row(const unsigned char *v) {
    uint64_t source=u64(v+8);
    if(!v[0] || v[0]>62 || (source && (source>>48)!=1 && (source>>48)!=2))return 0;
    uint32_t definition=u32(v+16);
    if(!definition || definition>=512 || u32(v+20) || !v[24] || v[24]>4 ||
       !finite(v+28) || (u32(v+28)&UINT32_C(0x7fffffff))>UINT32_C(0x43340000) ||
       !finite(v+36) || (u32(v+36)&UINT32_C(0x80000000)) || u32(v+40)>=1024 || !finite(v+44))return 0;
    for(unsigned i=48;i<72;i+=4)if(!finite(v+i))return 0;
    return 1;
}
static int effect_ok(const unsigned char *v){return effect22(v) || (relaxed_parts && enemy_status_row(v));}
int xcx_native_enemy_status22_row(const void *bytes,size_t size,uint64_t host,uint64_t guest) {
    if(!bytes || size!=XCX_NATIVE_ENEMY_EFFECT_BYTES || (host>>48)!=1 || (guest>>48)!=2 ||
       host==guest || !effect_ok(bytes))return 0;
    const unsigned char *v=bytes;
    uint64_t source=u64(v+8);
    return source==host || source==guest || (relaxed_parts && !source);
}
static int effect_owned(const unsigned char *v,const XcxNativeEnemyPacketTicket *t) {
    return xcx_native_enemy_status22_row(v,XCX_NATIVE_ENEMY_EFFECT_BYTES,t->effect_host_id,t->effect_guest_id);
}
static int effect_equal(const XcxNativeEnemyBaseline *a,const XcxNativeEnemyBaseline *b) {
    if(a->effect_seen!=b->effect_seen || a->effect_present!=b->effect_present)return 0;
    if(!a->effect_seen)return 1;
    return a->effect_row[0]==b->effect_row[0] &&
        !memcmp(a->effect_row+8,b->effect_row+8,17) &&
        !memcmp(a->effect_row+28,b->effect_row+28,4) &&
        !memcmp(a->effect_row+36,b->effect_row+36,37);
}
static int effect_history_valid(const XcxNativeEnemyBaseline *b,const XcxNativeEnemyPacketTicket *t) {
    if(b->effect_seen>1 || b->effect_present>1 || b->effect_present>b->effect_seen)return 0;
    if(b->effect_seen)return b->current[180]==1 && effect_owned(b->effect_row,t);
    for(unsigned i=0;i<XCX_NATIVE_ENEMY_EFFECT_BYTES;i++)if(b->effect_row[i])return 0;
    return 1;
}
static int value_valid(unsigned key,const unsigned char *v,unsigned zeros) {
    if(!v)return 0;
    if(key==2 || key==3 || key==5)for(unsigned i=0;i<(key==5?20u:lengths[key]);i+=4)
        if((u32(v+i)&UINT32_C(0x7f800000))==UINT32_C(0x7f800000))return 0;
    if(key==5 && u16(v+20)>7)return 0;
    if((key==7 || key==8) && v[0]>1)return 0;
    if(key==7) {
        uint64_t count=u64(v+72);
        if(count>16 || (v[0] && ((!zeros && !u32(v+4)) || u32(v+4)>INT32_MAX)))return 0;
        for(uint64_t i=0;i<count;i++)
            if((!zeros && !relaxed_parts && !u32(v+8+4*i)) || u32(v+8+4*i)>INT32_MAX)return 0;
    }
    if(key==10 && v[0]>1)return 0;
    return 1;
}
static int parts_equal(const unsigned char *a,const unsigned char *b) {
    uint64_t count=u64(a+72);
    return count<=16 && count==u64(b+72) && !memcmp(a+8,b+8,(size_t)count*4);
}
static int parts_within(const unsigned char *v,const unsigned char *limit,unsigned zeros) {
    uint64_t count=u64(v+72);
    if(count>16 || count!=u64(limit+72))return 0;
    for(uint64_t i=0;i<count;i++)
        if((!zeros && !relaxed_parts && !u32(v+8+4*i)) || u32(v+8+4*i)>u32(limit+8+4*i))return 0;
    return 1;
}
static int pinned_value(unsigned key,const unsigned char *v,const unsigned char *initial,unsigned reductions,unsigned zeros) {
    if(key==2 || key==3 || key==5)return 1;
    if(key==6)return !memcmp(v,initial,7);
    if(key==7)return reductions?parts_within(v,initial,zeros):parts_equal(v,initial);
    if(key==8)return 1;
    return !memcmp(v,initial,lengths[key]);
}
/* Native consumers read byte presence, then the scalar only when present.
   Equality includes key7's used ancillary entries/count even if HP is absent.
   The caller separately bounds the actual native consumer to this count. */
static int value_equal(unsigned key,const unsigned char *a,const unsigned char *b) {
    if(key==5)return !memcmp(a,b,22);
    if(key==6)return !memcmp(a,b,7);
    if(key==7)return a[0]==b[0] && parts_equal(a,b) && (!a[0] || !memcmp(a+4,b+4,4));
    if(key==8)return a[0]==b[0] && (!a[0] || !memcmp(a+8,b+8,8));
    return !memcmp(a,b,lengths[key]);
}
static int state_equal(const unsigned char *a,const unsigned char *b) {
    for(unsigned key=0;key<XCX_NATIVE_ENEMY_KEYS;key++)
        if(!value_equal(key,a+offsets[key],b+offsets[key]))return 0;
    return 1;
}
static int state_valid(const unsigned char *values,int32_t max_hp,unsigned zeros) {
    if(max_hp<=0)return 0;
    for(unsigned key=0;key<XCX_NATIVE_ENEMY_KEYS;key++)
        if(!value_valid(key,values+offsets[key],zeros))return 0;
    return !values[offsets[7]] || u32(values+XCX_NATIVE_ENEMY_HP_VALUE)<=(uint32_t)max_hp;
}

static size_t record_decode(const void *bytes,size_t size,XcxNativeEnemyPropertyRecord *out,unsigned zeros) {
    if(out)memset(out,0,sizeof *out);
    if(!bytes || !out || size<24)return 0;
    const unsigned char *b=bytes;
    XcxNativeEnemyPropertyRecord r={0};
    r.native_id=u64(b);r.purge_sequence=u16(b+10);r.sequence=u16(b+12);r.kind=b[14];
    if(!r.native_id || u16(b+8)!=4 ||
       !xcx_native_player_publication_cutoff(r.sequence,r.purge_sequence) ||
       (r.kind!=2 && r.kind!=3) || b[16]!=1 || b[17] || u16(b+20))return 0;
    /* V173: header +15 is the record flags byte. The original parser
       (0xbbbdf8 -> 0xbbc370) copies kind (+14) and flags (+15) into the
       entry it hands to 0xbbc200 without validating them; an enemy the game
       retires alive sends its last update with flags 2 (V172 manual). */
    size_t length=u16(b+18);
    if(!length || length>XCX_NATIVE_ENEMY_PAYLOAD_MAX || u16(b+22)!=length || length>size-24)return 0;
    size_t cursor=24,end=24+length;
    while(cursor<end) {
        if(end-cursor<6)return 0;
        uint32_t key=u32(b+cursor);unsigned n=u16(b+cursor+4);cursor+=6;
        /* V252: the original writes an enemy's status rows into its whole
           record too (kind 3). They are checked by structure and left to
           the original receiver; the tracked row stays a delta's key 11. */
        if(relaxed_parts && r.kind==3 && key<=1803 && (key&0xff)==11) {
            if((n!=0 && n!=80) || n>end-cursor || (n && !enemy_status_row(b+cursor)))return 0;
            cursor+=n;continue;
        }
        if(key==11) {
            if(r.kind!=2 || (r.key_mask&0x800) || (n!=0 && n!=80) ||
               n>end-cursor || (n && !effect_ok(b+cursor)))return 0;
            r.key_mask|=0x800;r.effect_row=n?b+cursor:NULL;cursor+=n;continue;
        }
        /* Relaxed: further status rows (keys 267..1803) are checked by the
           same structure and delivered; only the first row is tracked. */
        if(relaxed_parts && key>=267 && key<=1803 && (key&0xff)==11) {
            if(r.kind!=2 || (n!=0 && n!=80) || n>end-cursor || (n && !enemy_status_row(b+cursor)))return 0;
            cursor+=n;continue;
        }
        if(key>=XCX_NATIVE_ENEMY_KEYS || (r.key_mask&(1u<<key)) ||
           n!=lengths[key] || n>end-cursor || !value_valid(key,b+cursor,zeros))return 0;
        r.key_mask|=(uint16_t)(1u<<key);r.values[key]=b+cursor;cursor+=n;
    }
    if(!r.key_mask || (r.kind==3 && r.key_mask!=0x7ff))return 0;
    *out=r;return end;
}
size_t xcx_native_enemy_record_decode(const void *bytes,size_t size,XcxNativeEnemyPropertyRecord *out) {
    return record_decode(bytes,size,out,0);
}
size_t xcx_native_enemy_record_decode_terminal(const void *bytes,size_t size,XcxNativeEnemyPropertyRecord *out) {
    return record_decode(bytes,size,out,1);
}

int xcx_native_enemy_record_admit(const XcxNativeEnemyPropertyRecord *r,
    const XcxNativeEnemyPacketTicket *ticket,XcxNativeEnemyBaseline *out) {
    if(!r || !ticket || !out || (r->effect_row && !(r->key_mask&0x800)) ||
       !ticket->native_id || (ticket->native_id>>48)!=1 ||
       r->native_id!=ticket->native_id || ticket->max_hp<=0 || !ticket->initial_values ||
       ticket->initial_size!=XCX_NATIVE_ENEMY_VALUES || ticket->allow_part_reduction>1 || ticket->allow_terminal_zero>1 ||
       !state_valid(ticket->initial_values,ticket->max_hp,0) ||
       !xcx_native_player_publication_cutoff(r->sequence,r->purge_sequence) ||
       (r->kind!=2 && r->kind!=3) || !r->key_mask || (r->key_mask&~0xfffu) ||
       (r->kind==3 && r->key_mask!=0x7ff))return 0;
    XcxNativeEnemyBaseline next={0};
    if(ticket->baseline) {
        next=*ticket->baseline;
        if(next.valid!=1 || next.native_id!=ticket->native_id || next.max_hp!=ticket->max_hp ||
           !state_equal(next.initial,ticket->initial_values) ||
           !state_valid(next.current,next.max_hp,ticket->allow_terminal_zero) ||
           !effect_history_valid(&next,ticket) || (next.effect_seen && r->kind!=2))return 0;
        for(unsigned key=0;key<XCX_NATIVE_ENEMY_KEYS;key++)
            if(!pinned_value(key,next.current+offsets[key],next.initial+offsets[key],ticket->allow_part_reduction,ticket->allow_terminal_zero) ||
               ((key==7 || key==8) && next.current[offsets[key]]<next.initial[offsets[key]]))return 0;
    } else {
        if(r->kind!=3 || r->key_mask!=0x7ff)return 0;
        next.native_id=ticket->native_id;next.max_hp=ticket->max_hp;next.valid=1;
        memcpy(next.initial,ticket->initial_values,XCX_NATIVE_ENEMY_VALUES);
        memcpy(next.current,ticket->initial_values,XCX_NATIVE_ENEMY_VALUES);
    }
    for(unsigned key=0;key<XCX_NATIVE_ENEMY_KEYS;key++)if(r->key_mask&(1u<<key)) {
        const unsigned char *v=r->values[key];
        if(!value_valid(key,v,ticket->allow_terminal_zero && ticket->baseline) ||
           !pinned_value(key,v,next.initial+offsets[key],ticket->allow_part_reduction,ticket->allow_terminal_zero) ||
           (key==7 && ticket->allow_part_reduction && !parts_within(v,next.current+offsets[key],ticket->allow_terminal_zero)) ||
           (key==7 && ticket->allow_terminal_zero && ticket->baseline && v[0] &&
            ((next.current[offsets[7]] && u32(v+4)>u32(next.current+XCX_NATIVE_ENEMY_HP_VALUE)) ||
             (!next.current[offsets[7]] && !u32(v+4)))) ||
           ((key==7 || key==8) && v[0]<next.current[offsets[key]]) ||
           (!ticket->baseline && !value_equal(key,v,next.initial+offsets[key])))return 0;
        memcpy(next.current+offsets[key],v,lengths[key]);
    }
    if(r->key_mask&0x800) {
        if(!ticket->baseline || r->kind!=2 || next.current[180]!=1)return 0;
        if(r->effect_row) {
            if(!effect_owned(r->effect_row,ticket))return 0;
            next.effect_seen=next.effect_present=1;
            memcpy(next.effect_row,r->effect_row,XCX_NATIVE_ENEMY_EFFECT_BYTES);
        } else {
            if(!next.effect_seen)return 0;
            next.effect_present=0;
        }
    }
    if(!state_valid(next.current,next.max_hp,ticket->allow_terminal_zero && ticket->baseline) ||
       (next.current[offsets[7]] && (ticket->expected_hp<0 || (!ticket->allow_terminal_zero && !ticket->expected_hp) || ticket->expected_hp>ticket->max_hp ||
        u32(next.current+XCX_NATIVE_ENEMY_HP_VALUE)!=(uint32_t)ticket->expected_hp)) ||
       (next.current[offsets[8]] && u64(next.current+XCX_NATIVE_ENEMY_COUNTER_VALUE)!=ticket->expected_counter))return 0;
    if(ticket->baseline) {
        uint16_t difference=(uint16_t)(r->sequence-next.last_sequence);
        if(difference==0x8000)return 0;
        if(!difference || difference>0x8000) {
            if(!state_equal(next.current,ticket->baseline->current) ||
               !effect_equal(&next,ticket->baseline) ||
               !xcx_native_player_publication_cutoff(next.last_sequence,r->purge_sequence))return 0;
            next=*ticket->baseline;
        } else next.last_sequence=r->sequence;
    } else next.last_sequence=r->sequence;
    *out=next;return 1;
}
