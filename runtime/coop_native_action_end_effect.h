#ifndef XCX_COOP_NATIVE_ACTION_END_EFFECT_H
#define XCX_COOP_NATIVE_ACTION_END_EFFECT_H
#include <stdint.h>

typedef struct XcxNativeActionEndEffectSample {
    uint64_t actor,component,vtable,owner,sentinel,next,previous;
    uint64_t primary_base,node_base,node,descriptor,node_next,node_previous,effect_handle;
    uint32_t handle,component_handle,primary_capacity,primary_count,node_capacity,node_count;
    uint8_t cleanup_flag;
    uint64_t secondary,secondary_vtable,secondary_count,secondary_match,secondary_handles[256];
    uint64_t engine_holder,engine,engine_vtable,buckets,bucket_count,bucket_index;
    uint64_t predecessor,hash_node,hash_next,hash_value,hash_key;
    uint32_t effect_id,lock;
    uint64_t ring_holder,ring,consumer,producer,begin,end;
    uint32_t ring_capacity,producer_count;
} XcxNativeActionEndEffectSample;

/* Read-only prerequisites for the captured one-node component230 cleanup.
   Original1dd5d0/35e810/268a0/a67e10 still own cleanup, locking and command39.
   This helper executes none of them and does not establish engine consumption
   or rendering. The caller owns the current player generation/session, checks
   recipient phase, and includes this result in its complete action snapshots.
   Returns two matching snapshots; clears out on refusal. Ring room is a current
   observation, not a reservation or a guarantee about later native execution. */
int xcx_native_action_end_effect_sample(uint64_t actor,uint32_t handle,uint64_t component,
    XcxNativeActionEndEffectSample *out,const char **why);
#endif
