#ifndef XCX_COOP_NATIVE_PROPERTY_QUEUE_OBSERVE_H
#define XCX_COOP_NATIVE_PROPERTY_QUEUE_OBSERVE_H
#include <stddef.h>
#include <stdint.h>

enum { XCX_NATIVE_PROPERTY_OBSERVE_EVENTS=8, XCX_NATIVE_PROPERTY_OBSERVE_KEYS=16 };
typedef int (*XcxNativePropertyQueueRead)(uint64_t,void *,size_t);
typedef struct XcxNativePropertyDirtySnapshot {
    uint64_t address;
    unsigned present,count;
    uint32_t keys[XCX_NATIVE_PROPERTY_OBSERVE_KEYS];
} XcxNativePropertyDirtySnapshot;
typedef struct XcxNativePropertyEventSnapshot {
    uint64_t address,native_id,record,record_control;
    unsigned kind,flags,eligibility_byte,dirty_present;
    XcxNativePropertyDirtySnapshot dirty;
} XcxNativePropertyEventSnapshot;
typedef struct XcxNativePropertyQueueSnapshot {
    uint64_t state,owned_id;
    unsigned pending_count,matching_count;
    XcxNativePropertyDirtySnapshot input_dirty;
    XcxNativePropertyEventSnapshot events[XCX_NATIVE_PROPERTY_OBSERVE_EVENTS];
} XcxNativePropertyQueueSnapshot;

/* Diagnostic only. Caller pins the native owner/phase and supplies peer child
   +0x20 as state. dirty_set==0 means unsampled, distinct from sampled empty.
   Reads at most8 pending events and16 nodes per matching dirty tree; validates
   the deque and parent/order/count links. Two complete snapshots must match,
   including raw headers/nodes/foreign entries. No calls, allocation or native
   writes. Unknown event kind/flags are recorded, not granted permission.
   Return0 clears out; invalid/over-limit/read failure is NEVER an empty queue.
   Keys alone cannot distinguish a changed value from a deletion tombstone. */
int xcx_native_property_queue_observe(uint64_t state,uint64_t owned_id,
    uint64_t dirty_set,XcxNativePropertyQueueRead read,XcxNativePropertyQueueSnapshot *out);
#endif
