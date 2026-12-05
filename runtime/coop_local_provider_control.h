/* Cross-thread operation status and close mailbox for one local provider.
   No native calls, guest memory, sockets or callback dispatch occur here. */
#ifndef XCX_COOP_LOCAL_PROVIDER_CONTROL_H
#define XCX_COOP_LOCAL_PROVIDER_CONTROL_H
#include "coop_local_provider.h"

typedef struct XcxLocalControl XcxLocalControl;
typedef struct XcxLocalControlSnapshot {
    XcxLocalSnapshot provider; /* Last coherent owner-published sample. */
    uint32_t operation;        /* 0 pending, 1 success, 2 failure; terminal. */
    uint32_t close_requested, detached;
} XcxLocalControlSnapshot;

/* Exactly one control may own a provider. Success transfers responsibility for
   eventual provider destruction, not permission for other threads to call it.
   The caller holds the initial owner reference until detach succeeds. Failure
   leaves the provider with its caller. Owner IDs must identify the actual
   calling thread; the runtime bridge checks its platform thread identity. */
XcxLocalControl *xcx_local_control_create(XcxLocalProvider *, uint64_t owner);

/* Every API requires a reference already owned by the caller. Retain does not
   safely acquire ownership from a raw/stale pointer. Publish pre-retained
   handles to task callables; each native callable must release its own handle.
   Last release while attached is refused (and retains that reference). After
   detach, the final release frees only control storage. */
int xcx_local_control_retain(XcxLocalControl *);
int xcx_local_control_release(XcxLocalControl *);

/* Foreign-thread APIs never access the provider. Close is sticky and cancels
   pending operation status immediately; a previously published success stays
   success. It does not interrupt a native callback already executing. */
uint32_t xcx_local_control_operation(const XcxLocalControl *);
int xcx_local_control_request_close(XcxLocalControl *);
/* Nonblocking: BUSY returns a zeroed output. Operation/close are independent
   atomic observations, not claims that the sampled core is already closed. */
int xcx_local_control_snapshot(XcxLocalControl *, XcxLocalControlSnapshot *);

/* Actual provider-owner thread only. Service before pumping and after pump
   returns: apply any close request through the existing core, then publish.
   This function does not pump, emit callbacks, or hold a lock over callbacks.
   A concurrent request may be serviced at the next owner boundary. */
int xcx_local_control_service(XcxLocalControl *, uint64_t owner);
/* Caller must establish native-owner release, not merely a timeout. The scalar
   assertion records that external prerequisite; this module cannot prove it.
   Also requires the core's closed/callback-complete/destroy guards. Cached
   final status remains usable by retained operation handles after detach.
   Does not release the caller's control reference. Uncertainty quarantines. */
int xcx_local_control_detach(XcxLocalControl *, uint64_t owner,
                           int native_owners_released);
#endif
