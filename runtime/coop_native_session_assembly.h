/* Read-only native raw-envelope assembly admission. No native calls, writes,
   reference acquisition, allocation or network IO. */
#ifndef XCX_COOP_NATIVE_SESSION_ASSEMBLY_H
#define XCX_COOP_NATIVE_SESSION_ASSEMBLY_H
#include <stddef.h>
#include <stdint.h>
typedef int (*XcxNativeSessionRead)(uint64_t,void *,size_t);
/* Caller owns retained session/controller/backend-peer references and runs on
   their serialized owner boundary. Child membership below verifies that the
   native companion still owns this child; snapshots alone are not a pin or a
   substitute for that caller contract. Call again immediately before native
   c078f0 dispatch, even if the queued packet already passed admission.
   1 permits the exact packet in the observed native state; 0 refuses it. */
int xcx_native_session_assembly_admit(uint64_t controller,uint64_t session,
    uint64_t peer_object,uint64_t peer_control,uint64_t local_id,uint64_t remote_id,
    const void *bytes,size_t size,XcxNativeSessionRead);
#endif
