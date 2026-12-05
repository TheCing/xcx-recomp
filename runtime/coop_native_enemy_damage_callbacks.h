#ifndef XCX_COOP_NATIVE_ENEMY_DAMAGE_CALLBACKS_H
#define XCX_COOP_NATIVE_ENEMY_DAMAGE_CALLBACKS_H
#include "coop_native_enemy_damage_owner.h"

enum { XCX_DAMAGE_NOTIFICATION_ROWS=512, XCX_DAMAGE_D1_ROWS=4 };
typedef struct XcxNativeEnemyDamageCallbacksSample {
    uint64_t target,notification,rows,marker,marker_bank,proc,combat,pool,native_interface,job_manager;
    uint64_t secondary,engine,ui_effect,ui_context;
    uint64_t effect_sentinel,effect_next,effect_previous,effect_nodes_base,effect_primary_base,secondary_count;
    uint64_t effect_nodes[32][5];
    uint32_t effect_count,effect_capacity,effect_primary_count,effect_primary_capacity;
    unsigned char effect_flags[32];
    uint32_t target_handle,row_count,row_capacity,allocator,marker_flags,marker_mask;
    uint32_t marker_free,marker_head,marker_handles[32],marker_matches;
    unsigned char marker_indices[32],marker_bytes[32],notification_enabled,padding[3];
    uint32_t row_selectors[XCX_DAMAGE_NOTIFICATION_ROWS][2],d1_count;
    unsigned char d1_rows[XCX_DAMAGE_D1_ROWS][0xa8],notification_names[0x64];
    uint32_t notification_level,ui_row,ui_handle;
    uint32_t game_state,proc_active[4],proc_current[4],proc_states[4][16],probability[2];
    unsigned char proc_rows[2][0x28],combat_gate,session_gate,padding2[6];
    uint16_t mode_counters[3],padding3;
} XcxNativeEnemyDamageCallbacksSample;

/* UNREGISTERED prerequisites, not damage admission. The caller retains the
   complete owner sample and aggregate nonlethal HP/job budget around this
   sample. SEND executes no recipient callbacks and returns an all-zero sample
   without reading native memory. Fresh guest RECEIVE/PRE takes two coherent
   samples of constructor-owned marker/notification resources and initialized
   generic services. No native callback, registration, write or FP operation.
   The original callbacks still decide busy/probability/queue behavior; their
   renderer/engine consumers are not emulated or promised by this helper. */
int xcx_native_enemy_damage_callbacks_sample(const XcxNativeCombatContext *,
    const XcxNativeEnemyDamageOwnerSample *,XcxNativeEnemyDamageCallbacksSample *,const char **why);
#endif
