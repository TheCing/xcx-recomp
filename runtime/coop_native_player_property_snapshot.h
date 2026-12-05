#ifndef XCX_COOP_NATIVE_PLAYER_PROPERTY_SNAPSHOT_H
#define XCX_COOP_NATIVE_PLAYER_PROPERTY_SNAPSHOT_H
#include <stddef.h>
#include <stdint.h>

typedef int (*XcxNativePlayerPropertyRead)(uint64_t,void *,size_t);
typedef struct XcxNativePlayerStatusProperty {
    uint64_t node;
    int length; /* -1 absent, 0 explicit removal, 80 native status row. */
    unsigned char row[80];
} XcxNativePlayerStatusProperty;
typedef struct XcxNativePlayerPropertySnapshot {
    uint64_t record,native_id;
    unsigned node_count,live_mask,empty_mask;
    XcxNativePlayerStatusProperty status[3];
} XcxNativePlayerPropertySnapshot;

/* Read-only source TX snapshot after the original player serializer. The
   caller must establish current local ownership and publication phase.
   Validates the entire bounded property map: required keys0..9, at most three
   status keys10/266/522, exact sizes, links/order/count and two equal reads.
   Only status payloads are dereferenced. Never writes or calls native code.
   Return0 clears out and MUST NOT be interpreted as an empty/absent property. */
int xcx_native_player_property_snapshot(uint64_t record,uint64_t native_id,
    XcxNativePlayerPropertyRead read,XcxNativePlayerPropertySnapshot *out);
#endif
