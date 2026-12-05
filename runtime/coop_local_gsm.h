/* Local __gsm topic ABI for the explicit two-instance provider only.
   Native subscription callbacks, message decoding and game-thread queues stay
   native. This is a replacement service, not a Nintendo service context. */
#ifndef XCX_COOP_LOCAL_GSM_H
#define XCX_COOP_LOCAL_GSM_H
#include "cpu.h"
#include "coop_local_gsm_wire.h"
#include <stddef.h>

typedef struct XcxLocalGsmPair { uint64_t object, control; } XcxLocalGsmPair;
typedef int (*XcxLocalGsmSend)(void *, uint64_t peer, const void *, size_t);
typedef struct XcxLocalGsmStatus {
    XcxLocalGsmPair context;
    uint64_t topic, subscriber, published, received, acknowledged, rejected;
    uint32_t initialized, bound, closed, quiescent, faulted, retired, pending, incoming;
} XcxLocalGsmStatus;

/* After memory initialization and before sealing host functions. Disabled is
   a no-op. Create is owner-only and returns one transferable caller owner plus
   one internal runtime pin. Backend+278/+280 may own the caller reference;
   its normal teardown must release that reference through the SDK. */
int xcx_local_gsm_register(int enabled);
/* V434 online: the peer's message times belong to another computer's clock. */
void xcx_local_gsm_remote_clock(int enabled);
int xcx_local_gsm_create(int enabled, Cpu *, uint64_t native_allocator,
    uint64_t local_id, uint64_t peer_id, XcxLocalGsmSend, void *,
    XcxLocalGsmPair *out);

/* Exact complete-function overrides: allocator1017e50 and publishbef940.
   Return0 leaves all state untouched and continues the original function.
   Return1 is restricted to this module's owned context/topic. Allocator sets
   X0; publish writes the native shared operation pair through original X8.
   Native wrappers must preserve those ABI outputs when restoring Cpu state. */
int rt_coop_local_gsm_allocator(Cpu *);
int rt_coop_local_gsm_publish(Cpu *);
/* Subscription boundary must intercept unsupported owned topics too, so an
   owned opaque implementation can never fall through into Nintendo services.
   These helpers dispatch no native callbacks and do not recurse into cancel. */
int xcx_local_gsm_owns_topic(Cpu *, uint64_t topic);
void xcx_local_gsm_fault(void);

/* Called after native READY construction returns. The controller's original
   GSM shared pair at+28/+30 must match the subscribed topic exactly. Receive
   accepts only the existing transport's configured peer and original times;
   ACK does not report success until native delivery has actually been queued. */
int xcx_local_gsm_pump(Cpu *, uint64_t controller, uint64_t now_ms);
int xcx_local_gsm_receive(Cpu *, uint64_t peer, uint64_t transport_sequence,
    uint64_t source_ms, uint64_t now_ms, const void *, size_t);
/* Cancel first; return0 while the ordinary game tick still owns queued work,
   1 after native unregister is quiescent. Repeat on later owner ticks. */
int xcx_local_gsm_close(Cpu *);
/* Owner-thread snapshot; native publication status itself is atomic and may
   be queried by a native owner on another thread. */
int xcx_local_gsm_status(XcxLocalGsmStatus *);
/* No forced release: caller must prove native callback queues are drained and
   native subscriber owners retired. Unknown owners remain pinned. */
int xcx_local_gsm_retire(Cpu *, int native_owners_released);
#endif
