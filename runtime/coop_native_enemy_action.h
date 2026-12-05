#ifndef XCX_COOP_NATIVE_ENEMY_ACTION_H
#define XCX_COOP_NATIVE_ENEMY_ACTION_H
#include <stddef.h>
#include <stdint.h>

/* Structural decoding only. This codec is not registered with transport or
   dispatch and grants no gameplay authority. Original enemy records have no
   player event7b boundary. A future authority must check current ownership,
   direction, resources and supported native state/arguments before dispatch. */
enum { XCX_NATIVE_ENEMY_ACTION_EVENTS=8, XCX_NATIVE_ENEMY_ACTION_FRAME_MAX=408 };
typedef struct XcxNativeEnemyActionEvent {
    uint64_t actor_id,target_id,parameter;
    uint32_t state,arguments[3];
    uint16_t event,movement,tag;
    unsigned subtype,offset,size;
} XcxNativeEnemyActionEvent;
typedef struct XcxNativeEnemyActionFrame {
    unsigned count;
    XcxNativeEnemyActionEvent events[XCX_NATIVE_ENEMY_ACTION_EVENTS];
} XcxNativeEnemyActionFrame;

/* One channel0 envelope with native category2 target3, engagement14, or
   reservation0x13 records for a single enemy. Offsets refer to the original
   frame; no packet is rewritten. Header padding, actor-event padding and the
   reservation's six-byte tail remain opaque. State/index/tag values are
   decoded, not authorized. A target may be zero because native reservation
   also carries target clearing; only a future explicit policy may allow it. */
int xcx_native_enemy_action_frame_decode(const void *,size_t,XcxNativeEnemyActionFrame *);
/* V199 passthrough (set by the runtime with the roster's passthrough flag):
   enemy groups are framed by structure and identity only. Any original
   engagement-class event (subtype 2), reservation state/arguments and the 7a
   cancellation travel to the original receiver; strict/relaxed unchanged. */
extern int xcx_native_enemy_action_open;
#endif
