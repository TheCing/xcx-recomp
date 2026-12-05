#ifndef XCX_COOP_NATIVE_ENEMY_ACTION_SCRIPT_H
#define XCX_COOP_NATIVE_ENEMY_ACTION_SCRIPT_H
#include <stdint.h>

typedef struct XcxNativeEnemyActionScriptSample {
    uint64_t action_count, action_row, script_name, loader, slot, buffer;
    uint64_t cache_begin, cache_end, cache_capacity, cached_asset, cached_size;
    uint64_t action_vtable, pool_vtable, loader_vtable, loader_secondary;
    uint32_t action_index, pool_index, pool_state, references, module_index, class_index;
    uint32_t cached_hash, slot_flags, slot_status, slot_capacity;
    unsigned char action_ready, pool_ready, cached, padding;
    unsigned char slot_bytes[0xb8], asset_header[0x40];
} XcxNativeEnemyActionScriptSample;

/* Unregistered, read-only prerequisites for native reserved action42.
   This grants no actor/transport authority. The caller must bind it with the
   separately validated native enemy/target/AI sample around final admission.
   First use may select the original first free resource slot: no preload or
   native call occurs here. Existing queued/loading/loaded com_atk is allowed
   only in its corresponding initialized slot; retiring/error states refuse.
   Native allocation, asynchronous IO, VM execution and rendering remain the
   original engine's responsibility. The result is zero on refusal. */
int xcx_native_enemy_action_script_sample(XcxNativeEnemyActionScriptSample *,const char **why);
#endif
