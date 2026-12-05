/* Operation-only native ABI for the isolated local-provider experiment.
   Explicitly uninstalled: no normal-startup caller, native session, backend or
   mission activation. GuestFns must be registered before hostfn_seal. */
#ifndef XCX_COOP_LOCAL_OPERATION_H
#define XCX_COOP_LOCAL_OPERATION_H
#include "coop_local_provider_control.h"

typedef struct XcxLocalOperationPair { uint64_t object, control; } XcxLocalOperationPair;
typedef struct XcxLocalOperationFns {
    uint64_t status, request_close, dispose, delete_control;
} XcxLocalOperationFns;

/* Disabled returns without touching output or registering/allocating anything.
   Enabled registration is after mem_init, on the startup thread before guest threads and
   sealing. Repeated enabled calls return the same registered addresses. */
int xcx_local_operation_register(int enabled,XcxLocalOperationFns *);
/* One process-lifetime slot, never reused, including after failed/uncertain
   native work. Requires registration and an already-retained control handle.
   Creates one native shared owner (strong/weak fields0) in mem_kernel_alloc
   storage; caller releases it through the real SDK shared-release ABI. Success
   retains its own independent C handle. No game/session pair is published. */
int xcx_local_operation_create(int enabled,XcxLocalControl *,XcxLocalOperationPair *);

/* Installed slots: operation+20 status; control+10 dispose, +20 final weak
   delete. request_close is separately registered, NOT placed in an invented
   operation virtual slot. A valid status/close invocation owns a native strong
   reference, and SDK disposal/delete owns the corresponding release boundary.
   Native pointer/reference misuse is not an alternative ownership mechanism.
   Dispose marks the operation unusable, without implicitly closing a provider.
   Delete releases the C handle and matching kernel allocation only; provider
   detach/destruction remains on its actual owner thread. Unexpected release
   state quarantines the slot. Indeterminate native execution must retain its
   native owners; no timeout/reset/force-free API is provided. */
#endif
