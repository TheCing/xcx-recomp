/* Replacement local __gsm subscription service. All game callbacks and future
   movement/cancellation remain native; no game readiness flag is assigned. */
#ifndef XCX_COOP_LOCAL_SUBSCRIPTION_H
#define XCX_COOP_LOCAL_SUBSCRIPTION_H
#include "cpu.h"
#include <stdint.h>
typedef struct XcxLocalSubscriptionStatus {
    uint64_t topic,subscriber,subscriber_control,context,owner_thread,deliveries;
    uint32_t configured,subscribed,bound,ready_queued,canceled,faulted,retired,initial_queued;
} XcxLocalSubscriptionStatus;
/* Register after memory init and before hostfn_seal. Disabled is no-op. */
int xcx_local_subscription_register(int enabled);
/* Exact topic/context/allocator already belong to the local GSM service.
   The service retains context and allocator until this module retires. */
int xcx_local_subscription_configure(Cpu *,uint64_t topic,uint64_t allocator,uint64_t context);
/* Original1017ce0..1017e50 entry, before its prologue. Handles only configured
   topic and exact original4d9990 caller. Native X8 receives the real40-byte
   future constructed by1046a40. Unsupported provider-owned topics receive an
   empty native future and fault the local service; never enter Nintendo code.
   Returns0 untouched for topics outside the local provider. */
int xcx_local_subscription_override(Cpu *);
/* Bind the actual installed controller+28/+30 pair before either callback can
   be invoked. This acquires a real SDK strong reference to the subscriber. */
int xcx_local_subscription_bind_owner(Cpu *,uint64_t subscriber,uint64_t control);
/* One canonical initial topic message precedes the native READY queue item. */
int xcx_local_subscription_initial(Cpu *,uint64_t message,uint64_t control);
int xcx_local_subscription_ready(Cpu *);
/* Already decoded ORIGINAL native message envelope, not a serialized property
   map. Caller owns its pair for the call. Native101ddc4 must accept it; native
   callback then retains/copies it into the original game-thread queue. */
int xcx_local_subscription_receive(Cpu *,uint64_t message,uint64_t control);
/* Calls native1046bc0 on the original subscriber future when bound. A close
   before binding quarantines ownership until native future cancellation. */
int xcx_local_subscription_cancel(Cpu *);
/* Owner-thread snapshot; only the cancel GuestFn accepts a foreign thread. */
int xcx_local_subscription_status(XcxLocalSubscriptionStatus *);
/* Requires caller proof of ordinary queue drain and owner release, plus fresh
   empty native queue, future weakcount0 and sole subscriber strong owner.
   Uncertain lifetime stays pinned; never manually drain or force completion. */
int xcx_local_subscription_retire(Cpu *,int native_queue_drained);
#endif
