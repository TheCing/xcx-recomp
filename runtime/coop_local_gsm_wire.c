#include "coop_local_gsm_wire.h"
#include <string.h>

static void put64(uint8_t *p,uint64_t value) {
    for (unsigned i=0;i<8;i++) p[i]=(uint8_t)(value>>(8*i));
}
static uint64_t get64(const uint8_t *p) {
    uint64_t value=0;
    for (unsigned i=0;i<8;i++) value|=(uint64_t)p[i]<<(8*i);
    return value;
}
static int valid(const XcxLocalGsmWire *value) {
    return value && (value->kind==XCX_LOCAL_GSM_DATA || value->kind==XCX_LOCAL_GSM_ACK) &&
        value->sequence && value->original_ms && value->cp<=1 && value->ip<=1 && value->ebf<=1;
}
int xcx_local_gsm_wire_encode(const XcxLocalGsmWire *value,uint8_t out[XCX_LOCAL_GSM_WIRE_SIZE]) {
    if (!out || !valid(value)) return 0;
    uint8_t bytes[XCX_LOCAL_GSM_WIRE_SIZE]={ 'X','G','S','M',1,0,0,0 };
    bytes[6]=(uint8_t)value->kind;
    put64(bytes+8,value->sequence);put64(bytes+16,value->original_ms);
    bytes[24]=(uint8_t)value->cp;bytes[25]=(uint8_t)value->ip;bytes[26]=(uint8_t)value->ebf;
    memcpy(out,bytes,sizeof bytes);
    return 1;
}
int xcx_local_gsm_wire_decode(const void *data,size_t size,XcxLocalGsmWire *out) {
    if (!data || !out || size!=XCX_LOCAL_GSM_WIRE_SIZE) return 0;
    const uint8_t *bytes=data;
    if (memcmp(bytes,"XGSM",4) || bytes[4]!=1 || bytes[5] || bytes[7]) return 0;
    for (unsigned i=27;i<XCX_LOCAL_GSM_WIRE_SIZE;i++) if (bytes[i]) return 0;
    XcxLocalGsmWire value={.sequence=get64(bytes+8),.original_ms=get64(bytes+16),
        .kind=bytes[6],.cp=bytes[24],.ip=bytes[25],.ebf=bytes[26]};
    if (!valid(&value)) return 0;
    *out=value;
    return 1;
}
int xcx_local_gsm_wire_same(const XcxLocalGsmWire *a,const XcxLocalGsmWire *b) {
    return valid(a) && valid(b) && a->sequence==b->sequence && a->original_ms==b->original_ms &&
        a->cp==b->cp && a->ip==b->ip && a->ebf==b->ebf;
}
