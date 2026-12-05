#ifndef XCX_COOP_NATIVE_ENEMY_ACTION_MOTION_H
#define XCX_COOP_NATIVE_ENEMY_ACTION_MOTION_H
#include "coop_native_enemy_action_owner.h"

enum { XCX_ENEMY_MOTION_TAGS=12, XCX_ENEMY_MOTION_BANK_MAX=256 };
typedef struct XcxNativeEnemyActionMotionSample {
    uint64_t actor,movement,action,resource,context,vector_begin,vector_end;
    uint64_t values,bank0,bank2;
    uint32_t handle,references,vector_count,value_count,bank0_count,bank2_count;
    uint32_t engaged,selector,blocked,optional_blocked,preceding_engagement;
    unsigned char movement_header[24],child_header[33],context_header[12];
    unsigned char vector_header[16],resource_header[40];
    unsigned char bank0_rows[XCX_ENEMY_MOTION_BANK_MAX*8];
    unsigned char bank2_rows[XCX_ENEMY_MOTION_BANK_MAX*8];
    uint32_t indices[XCX_ENEMY_MOTION_TAGS];
    unsigned char rows[XCX_ENEMY_MOTION_TAGS][24];
} XcxNativeEnemyActionMotionSample;

/* UNREGISTERED read-only prerequisites, not authority or a bytecode validator.
   Bind with a current owner sample and repeat that owner sample around this
   helper. No native calls, pointers within raw rows, or bytecode targets are
   followed. The selected captured branch is bank0 selector150=0 -> bank2
   tag4/index9. Recipient reservations need native engagement154, or an earlier
   original14/1 in this same ordered frame; no state is synthesized or written.
   SEND checks structure without requiring the recipient's transient state.
   Context row bounds are structural only; original engine services still own
   bytecode execution, allocation, motion resolution and rendering. */
int xcx_native_enemy_action_motion_sample(const XcxNativeCombatContext *,
    const XcxNativeEnemyActionOwnerSample *,const XcxNativeEnemyActionFrame *,
    XcxNativeEnemyActionMotionSample *,const char **why);
#endif
