#include "coop_native_packet_guard.h"
#include "coop_local_provider.h"
#include <string.h>

static uint16_t u16(const unsigned char *p) {
    return (uint16_t)((uint16_t)p[0] | (uint16_t)p[1]<<8);
}
static uint32_t u32(const unsigned char *p) {
    return (uint32_t)u16(p) | (uint32_t)u16(p+2)<<16;
}
static uint64_t u64(const unsigned char *p) {
    return (uint64_t)u32(p) | (uint64_t)u32(p+4)<<32;
}
int xcx_coop_native_packet_guard(const void *data, size_t size,
                                 const XcxNativePacketTicket *t) {
    static const uint16_t sizes[11]={16,4,12,8,4,24,8,80,16,8,1};
    enum { PROPERTY_BYTES=247 };
    if (!data || !t || !t->object_id || !t->object_type || !t->sequence ||
        t->hp<=0 || size<72 || size>XCX_LOCAL_PACKET_CAPACITY) return 0;
    const unsigned char *p=data;
    if (u16(p)!=0x515 || u16(p+2)!=size || u32(p+4)!=1) return 0;
    unsigned fragments=p[43];
    if (!fragments || fragments>4 || p[40] || p[41] || p[42] || p[44] || p[45] ||
        u16(p+46)!=0xffff) return 0;
    unsigned char stream[PROPERTY_BYTES];
    size_t cursor=48, filled=0;
    for (unsigned i=0;i<fragments;++i) {
        if (size-cursor<24) return 0;
        const unsigned char *r=p+cursor;
        if (u64(r)!=t->object_id || u16(r+8)!=t->object_type || u16(r+10) ||
            u16(r+12)!=t->sequence || r[14]!=3 || r[15] ||
            r[16]!=fragments || r[17]!=i || u16(r+22)!=PROPERTY_BYTES) return 0;
        size_t n=u16(r+18), offset=u16(r+20);
        cursor+=24;
        if (!n || offset!=filled || n>PROPERTY_BYTES-filled || n>size-cursor) return 0;
        memcpy(stream+filled,p+cursor,n); filled+=n; cursor+=n;
    }
    if (filled!=PROPERTY_BYTES || cursor!=size) return 0;
    cursor=0;
    for (unsigned key=0;key<11;++key) {
        if (PROPERTY_BYTES-cursor<6 || u32(stream+cursor)!=key ||
            u16(stream+cursor+4)!=sizes[key]) return 0;
        cursor+=6;
        if (sizes[key]>PROPERTY_BYTES-cursor) return 0;
        const unsigned char *value=stream+cursor;
        if (key==7 && (u32(value)!=1 || u32(value+4)!=(uint32_t)t->hp)) return 0;
        if (key==8 && (u32(value)!=1 || u32(value+4)!=0 || u64(value+8)!=t->counter)) return 0;
        cursor+=sizes[key];
    }
    return cursor==PROPERTY_BYTES;
}
