/* Local __gsm service values, never native pointers or serialized ownership.
   Version 1 supports cp/ip/ebf updates only. The sender must first prove the
   native pw string and prp property map are empty, and bfmin/bfmax are zero;
   the receiver reconstructs those four defaults with the native formatter.
   Transport owns paired identities, role, freshness and delivery ordering.
   This codec neither acknowledges publication nor changes native readiness. */
#ifndef XCX_COOP_LOCAL_GSM_WIRE_H
#define XCX_COOP_LOCAL_GSM_WIRE_H
#include <stddef.h>
#include <stdint.h>

enum { XCX_LOCAL_GSM_WIRE_SIZE=48, XCX_LOCAL_GSM_DATA=1, XCX_LOCAL_GSM_ACK=2 };
typedef struct XcxLocalGsmWire {
    uint64_t sequence, original_ms;
    uint32_t kind, cp, ip, ebf;
} XcxLocalGsmWire;

/* Return 1 only for canonical values. Failure does not modify output.
   ACK echoes the exact DATA sequence, original_ms and all three values;
   it is emitted only after the service has accepted native delivery. */
int xcx_local_gsm_wire_encode(const XcxLocalGsmWire *, uint8_t out[XCX_LOCAL_GSM_WIRE_SIZE]);
int xcx_local_gsm_wire_decode(const void *, size_t, XcxLocalGsmWire *out);
/* Compares the publication tuple, deliberately excluding DATA/ACK kind. */
int xcx_local_gsm_wire_same(const XcxLocalGsmWire *, const XcxLocalGsmWire *);
#endif
