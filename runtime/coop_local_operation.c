#include "coop_local_operation.h"
#include "host.h"
#include <stdatomic.h>

typedef struct NativeOperation {
    uint64_t control_vtable;
    int64_t strong, weak;
    uint64_t reserved;
    uint64_t operation_vtable, magic;
} NativeOperation;
_Static_assert(offsetof(NativeOperation,operation_vtable)==0x20,"native object offset");
_Static_assert(sizeof(NativeOperation)==0x30,"native control/object allocation");
static XcxLocalOperationFns functions;
static uint64_t *vtables;
static NativeOperation *operation;
static XcxLocalControl *handle;
static atomic_uint used, disposed, deleted, faulted;
static const uint64_t MAGIC=UINT64_C(0x5843584f50455231);

static int object_valid(uint64_t pointer) {
    return operation && pointer==(uint64_t)(uintptr_t)operation+0x20 &&
        !atomic_load_explicit(&deleted,memory_order_acquire) &&
        !atomic_load_explicit(&faulted,memory_order_acquire) &&
        !atomic_load_explicit(&disposed,memory_order_acquire) &&
        operation->magic==MAGIC && operation->operation_vtable==(uint64_t)(uintptr_t)vtables &&
        __atomic_load_n(&operation->strong,__ATOMIC_ACQUIRE)>=0;
}
static void status(Cpu *c) {
    c->x[0]=object_valid(c->x[0]) ? xcx_local_control_operation(handle) : 2;
}
static void request_close(Cpu *c) {
    c->x[0]=object_valid(c->x[0]) ? (uint64_t)xcx_local_control_request_close(handle) : 0;
}
static int control_valid(uint64_t pointer) {
    return operation && pointer==(uint64_t)(uintptr_t)operation &&
        !atomic_load_explicit(&deleted,memory_order_acquire) &&
        !atomic_load_explicit(&faulted,memory_order_acquire) &&
        operation->control_vtable==(uint64_t)(uintptr_t)(vtables+5) &&
        operation->magic==MAGIC && __atomic_load_n(&operation->strong,__ATOMIC_ACQUIRE)==-1;
}
static void dispose(Cpu *c) {
    if (!control_valid(c->x[0]) || atomic_exchange_explicit(&disposed,1,memory_order_acq_rel)) {
        atomic_store_explicit(&faulted,1,memory_order_release);c->x[0]=0;return;
    }
    c->x[0]=1;
}
static void delete_control(Cpu *c) {
    if (!control_valid(c->x[0]) || !atomic_load_explicit(&disposed,memory_order_acquire)) {
        atomic_store_explicit(&faulted,1,memory_order_release);c->x[0]=0;return;
    }
    int64_t weak=__atomic_load_n(&operation->weak,__ATOMIC_ACQUIRE);
    if ((weak!=0 && weak!=-1) || atomic_exchange_explicit(&deleted,1,memory_order_acq_rel)) {
        atomic_store_explicit(&faulted,1,memory_order_release);c->x[0]=0;return;
    }
    if (xcx_local_control_release(handle)!=XCX_LOCAL_OK) {
        atomic_store_explicit(&faulted,1,memory_order_release);c->x[0]=0;return;
    }
    mem_kernel_free(operation,sizeof *operation);
    c->x[0]=1;
}
int xcx_local_operation_register(int enabled,XcxLocalOperationFns *out) {
    if (!enabled || !out) return 0;
    if (!functions.status) {
        functions.status=hostfn_register("xcx local operation status",status);
        functions.request_close=hostfn_register("xcx local operation close request",request_close);
        functions.dispose=hostfn_register("xcx local operation dispose",dispose);
        functions.delete_control=hostfn_register("xcx local operation final weak delete",delete_control);
        vtables=mem_kernel_alloc(10*sizeof *vtables,8);
        vtables[4]=functions.status;
        vtables[5+2]=functions.dispose;
        vtables[5+4]=functions.delete_control;
    }
    *out=functions;return 1;
}
int xcx_local_operation_create(int enabled,XcxLocalControl *c,XcxLocalOperationPair *out) {
    if (!enabled || !c || !out || !functions.status) return 0;
    unsigned unused=0;
    if (!atomic_compare_exchange_strong_explicit(&used,&unused,1,memory_order_acq_rel,memory_order_acquire)) return 0;
    if (xcx_local_control_retain(c)!=XCX_LOCAL_OK) {
        atomic_store_explicit(&faulted,1,memory_order_release);return 0;
    }
    handle=c;
    operation=mem_kernel_alloc(sizeof *operation,8);
    operation->control_vtable=(uint64_t)(uintptr_t)(vtables+5);
    operation->operation_vtable=(uint64_t)(uintptr_t)vtables;
    operation->magic=MAGIC;
    *out=(XcxLocalOperationPair){(uint64_t)(uintptr_t)&operation->operation_vtable,(uint64_t)(uintptr_t)operation};
    return 1;
}
