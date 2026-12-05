/* Explicit local-provider replacement of the native full-start transaction.
   No automatic startup or configuration. Call only at the retained ordinary
   controller update on its actual owner thread. Other threads may only post
   close through the already-retained XcxLocalControl handle. */
#ifndef XCX_COOP_NATIVE_SESSION_START_H
#define XCX_COOP_NATIVE_SESSION_START_H
#include "cpu.h"
#include "coop_local_operation.h"

typedef struct XcxNativeSessionStatus {
    uint64_t controller, session, session_control, session_task;
    uint64_t adapter, backend, operation, operation_control;
    uint64_t owner_thread, local_peer;
    uint32_t attempted, override_entered, constructed, faulted;
    uint32_t close_requested, attached, ready, session_task_done;
    uint32_t controller_pending, world_pending, participant_count, participant_slot;
    uint32_t native_owners_released;
} XcxNativeSessionStatus;

/* After mem_init/loader and before hostfn_seal. Disabled is a complete no-op. */
int xcx_native_session_start_register(int enabled);
/* One attempt per process. Backend pair and control are already owned by the
   caller; this function takes its own native backend pin before construction.
   Executes original 45cab0(host) or45d180(join), whose two full-start entry
   hooks call override below. Preserves the complete supplied Cpu/FP state.
   1 constructed; -1 attempted but quarantined/failed; 0 no attempt. */
int xcx_native_session_start_request(Cpu *, uint64_t controller, int host,
    XcxLocalControl *, uint64_t backend, uint64_t backend_control, uint64_t local_peer);
/* Generator entry hook BEFORE the native prologue, with locals spilled. Returns0
   untouched when not the armed invocation. Returns1 with original X8 pair
   result on handled calls, preserving Cpu except the normal X0 result. */
int xcx_native_session_start_override(Cpu *, int host);
/* Entry hook for original4df2a0, before its prologue. Only the armed original
   host caller LR45cbbc receives our local-provider SSCN namespace table.
   No global server/world metadata changes. 1 changes only X0; 0 untouched. */
int xcx_native_session_start_config_override(Cpu *);
/* Original3b5fbc application-connection getter, scoped only to3bd060's exact
   call for this retained local session. Uses actual local control state;
   never changes the application's Nintendo connection object or its state.
   Closed/uncertain local state returnsfalse to the unchanged native close
   branch. Other callers/sessions execute the original getter. */
int xcx_native_session_start_connection_override(Cpu *);
/* Owner-only native close and readback; no forced done/readiness, queue edits,
   manual task polling or application-owner removal. */
int xcx_native_session_start_close(Cpu *);
int xcx_native_session_start_status(Cpu *, XcxNativeSessionStatus *);
/* Requires ordinary detach, actual session task completion and only our one
   session/operation strong owner left. Runs genuine SDK final releases.
   Busy/uncertain keeps owners pinned; no timeout-based destruction. */
int xcx_native_session_start_retire(Cpu *);
#endif
