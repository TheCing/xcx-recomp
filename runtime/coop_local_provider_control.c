#include "coop_local_provider_control.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

struct XcxLocalControl {
    atomic_uint refs, operation, close_requested, detached;
    atomic_flag owner_busy, cache_busy;
    uint64_t owner;
    XcxLocalProvider *provider; /* Accessed only by the actual owner. */
    XcxLocalSnapshot cached;
};
static int owner_enter(XcxLocalControl *c, uint64_t owner) {
    if (!c || !owner || c->owner != owner) return XCX_LOCAL_REJECTED;
    return atomic_flag_test_and_set_explicit(&c->owner_busy,memory_order_acquire) ?
        XCX_LOCAL_BUSY : XCX_LOCAL_OK;
}
static void owner_leave(XcxLocalControl *c) {
    atomic_flag_clear_explicit(&c->owner_busy,memory_order_release);
}
static void terminal(XcxLocalControl *c, unsigned operation) {
    unsigned pending=0;
    if (operation==1 || operation==2)
        atomic_compare_exchange_strong_explicit(&c->operation,&pending,operation,
                                               memory_order_acq_rel,memory_order_acquire);
}
XcxLocalControl *xcx_local_control_create(XcxLocalProvider *p,uint64_t owner) {
    XcxLocalSnapshot s;
    if (xcx_local_snapshot(p,owner,&s)!=XCX_LOCAL_OK) return NULL;
    XcxLocalControl *c=calloc(1,sizeof *c);
    if (!c) return NULL;
    atomic_init(&c->refs,1); atomic_init(&c->operation,s.operation);
    atomic_init(&c->close_requested,0); atomic_init(&c->detached,0);
    atomic_flag_clear(&c->owner_busy); atomic_flag_clear(&c->cache_busy);
    c->owner=owner; c->provider=p; c->cached=s;
    return c;
}
int xcx_local_control_retain(XcxLocalControl *c) {
    if (!c) return XCX_LOCAL_REJECTED;
    unsigned refs=atomic_load_explicit(&c->refs,memory_order_relaxed);
    while (refs && refs!=UINT32_MAX) {
        if (atomic_compare_exchange_weak_explicit(&c->refs,&refs,refs+1,
                memory_order_relaxed,memory_order_relaxed)) return XCX_LOCAL_OK;
    }
    return XCX_LOCAL_REJECTED;
}
int xcx_local_control_release(XcxLocalControl *c) {
    if (!c) return XCX_LOCAL_REJECTED;
    unsigned refs=atomic_load_explicit(&c->refs,memory_order_relaxed);
    for (;;) {
        if (!refs || (refs==1 && !atomic_load_explicit(&c->detached,memory_order_acquire)))
            return XCX_LOCAL_REJECTED;
        if (atomic_compare_exchange_weak_explicit(&c->refs,&refs,refs-1,
                memory_order_acq_rel,memory_order_relaxed)) break;
    }
    if (refs==1) free(c);
    return XCX_LOCAL_OK;
}
uint32_t xcx_local_control_operation(const XcxLocalControl *c) {
    return c ? atomic_load_explicit(&c->operation,memory_order_acquire) : 2;
}
int xcx_local_control_request_close(XcxLocalControl *c) {
    if (!c) return XCX_LOCAL_REJECTED;
    atomic_store_explicit(&c->close_requested,1,memory_order_release);
    terminal(c,2);
    return XCX_LOCAL_OK;
}
int xcx_local_control_snapshot(XcxLocalControl *c,XcxLocalControlSnapshot *out) {
    if (!out) return XCX_LOCAL_REJECTED;
    memset(out,0,sizeof *out);
    if (!c) return XCX_LOCAL_REJECTED;
    if (atomic_flag_test_and_set_explicit(&c->cache_busy,memory_order_acquire)) return XCX_LOCAL_BUSY;
    out->provider=c->cached;
    out->operation=atomic_load_explicit(&c->operation,memory_order_acquire);
    out->close_requested=atomic_load_explicit(&c->close_requested,memory_order_acquire);
    out->detached=atomic_load_explicit(&c->detached,memory_order_acquire);
    atomic_flag_clear_explicit(&c->cache_busy,memory_order_release);
    return XCX_LOCAL_OK;
}
static int service_owned(XcxLocalControl *c) {
    if (atomic_load_explicit(&c->detached,memory_order_acquire)) return XCX_LOCAL_OK;
    if (atomic_load_explicit(&c->close_requested,memory_order_acquire)) {
        int r=xcx_local_close(c->provider,c->owner);
        if (r!=XCX_LOCAL_OK) return r;
    }
    XcxLocalSnapshot s;
    int r=xcx_local_snapshot(c->provider,c->owner,&s);
    if (r!=XCX_LOCAL_OK) return r;
    if (atomic_flag_test_and_set_explicit(&c->cache_busy,memory_order_acquire)) return XCX_LOCAL_BUSY;
    c->cached=s;
    terminal(c,s.operation);
    atomic_flag_clear_explicit(&c->cache_busy,memory_order_release);
    return XCX_LOCAL_OK;
}
int xcx_local_control_service(XcxLocalControl *c,uint64_t owner) {
    int r=owner_enter(c,owner); if (r!=XCX_LOCAL_OK) return r;
    r=service_owned(c); owner_leave(c); return r;
}
int xcx_local_control_detach(XcxLocalControl *c,uint64_t owner,int native_released) {
    if (native_released!=1) return XCX_LOCAL_REJECTED;
    int r=owner_enter(c,owner); if (r!=XCX_LOCAL_OK) return r;
    if (atomic_load_explicit(&c->detached,memory_order_acquire)) { owner_leave(c); return XCX_LOCAL_REJECTED; }
    r=service_owned(c);
    if (r==XCX_LOCAL_OK) {
        r=xcx_local_destroy(c->provider,c->owner);
        if (r==XCX_LOCAL_OK) {
            c->provider=NULL;
            atomic_store_explicit(&c->detached,1,memory_order_release);
        }
    }
    owner_leave(c); return r;
}
