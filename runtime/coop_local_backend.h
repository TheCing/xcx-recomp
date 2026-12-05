/* Explicitly installed native backend ABI for the two-instance experiment.
   No startup hook, socket, game readiness store, actor or HP operation lives here.
   One process-lifetime backend; uncertain native owners stay pinned. */
#ifndef XCX_COOP_LOCAL_BACKEND_H
#define XCX_COOP_LOCAL_BACKEND_H
#include "cpu.h"
#include "coop_local_provider_control.h"

typedef struct XcxLocalBackendPair { uint64_t object, control; } XcxLocalBackendPair;
typedef int (*XcxLocalBackendAdmit)(void *context, uint64_t peer,
    const void *bytes, size_t size, uint64_t source_ms, uint64_t now_ms);
enum { XCX_LOCAL_BACKEND_DISPATCH_BEFORE=0, XCX_LOCAL_BACKEND_DISPATCH_AFTER=1 };
typedef int (*XcxLocalBackendDispatch)(void *context, Cpu *, uint64_t peer,
    const void *bytes, size_t size, unsigned phase, int success);

typedef struct XcxLocalBackendStatus {
    XcxLocalControlSnapshot control;
    XcxLocalBackendPair backend, peer, host;
    uint64_t owner_thread, callbacks, packets, rejected;
    uint32_t faulted, retired;
} XcxLocalBackendStatus;

/* After mem_init, before hostfn_seal/guest threads. Disabled has no effects. */
int xcx_local_backend_register(int enabled);
/* V233: how many packets the original builder may send to the peer in one
   pass (interface slot +0x58, read by 0xbb0350 and passed to 0xbaea80, which
   builds another packet while that count allows and something is left).
   The original transport (0xc01e70) answers 0x200 minus its queued packets
   in the normal state. This backend sends synchronously and keeps no queue;
   it answered 1 since its first version, so anything that did not fit the
   one packet of a pass waited for the next pass. 1 stays the default. */
enum { XCX_LOCAL_SEND_BUDGET_ORIGINAL = 0x200 };
void xcx_local_backend_set_send_budget(unsigned packets);
/* Owner thread: owner must equal plat_thread_id(), Cpu must be kern_cpu().
   Provider's IDs must be 1/2 or 2/1. Control already owns this provider.
   Returns one caller-owned native strong reference plus an internal runtime
   pin. Adapter construction retains the caller's pair normally; caller must
   release its own reference through the SDK. The module retains its own C
   control reference. No listener callback or connect is performed here. */
int xcx_local_backend_create(int enabled, Cpu *, XcxLocalProvider *,
    XcxLocalControl *, XcxLocalBackendPair *out);
/* Before connect, transfer one owned context reference into the native
   backend+278/+280 slot consumed by3bdbf0. Success clears the caller pair;
   failure leaves it unchanged. The backend releases it through the SDK only
   during healthy native disposal. No context is synthesized here. */
int xcx_local_backend_install_context(Cpu *, XcxLocalBackendPair *owned);
/* Set before connect. Send receives a temporary immutable copied packet.
   Non-clock inbound packets are refused unless admit explicitly accepts their
   full original framing/payload. That gate must not dispatch native code.
   Clock44c/44d use the built-in pinned-record/outstanding-request gate. */
int xcx_local_backend_configure(Cpu *, XcxLocalSend send, void *send_context,
    XcxLocalBackendAdmit admit, void *admit_context);
/* Optional owner-only bracket, configured before connect. BEFORE runs after
   fresh dispatch admission, with success=0; returning 1 permits the original
   decoder. AFTER runs exactly once whenever that decoder returns, even after
   partial consumption; success means its consumed byte count equals size.
   A refusal at either phase faults/quarantines the backend. BEFORE refusal
   receives no AFTER and must leave no staged scope. AFTER must clear its scope
   even when success=0. Both callbacks may change only their own C state: no
   native calls, input-byte writes or Cpu mutation. Cpu/host FP state is
   preserved; observed Cpu mutation is a refusal. The bytes are temporary.
   A null callback disables the bracket without changing normal admission. */
int xcx_local_backend_configure_dispatch(Cpu *, XcxLocalBackendDispatch, void *context);
int xcx_local_backend_connect(Cpu *);
/* Opt-in local-start/peer separation. Stage before connect; admit once after
   the caller verifies the original roster listener. Neither dispatches native
   callbacks. Enumeration and outbound capacity/sends remain unavailable until
   admission; the original PEER callback can then send before it returns.
   Read cached control.provider stage fields after pump returns. */
int xcx_local_backend_stage_start(Cpu *);
int xcx_local_backend_admit_peer(Cpu *);
/* Call only with a transport-authenticated configured peer, strictly ordered
   transport sequence, and original transport timestamp. Owner-thread only. */
int xcx_local_backend_receive(Cpu *, uint64_t peer, uint64_t sequence,
    uint64_t source_ms, uint64_t now_ms, const void *bytes, size_t size);
int xcx_local_backend_pump(Cpu *, uint64_t now_ms);
/* Only inside the BEFORE dispatch bracket: replace the bytes the native
   receiver will parse with a smaller, already re-admitted roster-only view of
   the same carrier. The unacknowledged property is retransmitted natively. */
int xcx_local_backend_dispatch_replace(const void *bytes, size_t size);
/* Cached, nonblocking, no provider access or native calls on foreign threads. */
int xcx_local_backend_status(XcxLocalBackendStatus *);
int xcx_local_backend_request_close(void);
/* Owner-only after the caller establishes all native session/task owners have
   retired. Requires closed callbacks, sole backend/record pins, zero child weak
   slots and zero backend weak owners. Actual SDK releases dispose the cache and
   records before provider detach. Failure conserves every remaining owner. */
int xcx_local_backend_retire(Cpu *, int native_owners_released);
#endif
