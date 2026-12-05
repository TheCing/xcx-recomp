#ifndef XCX_COOP_NATIVE_ENEMY_TERMINAL_PROGRESSION_H
#define XCX_COOP_NATIVE_ENEMY_TERMINAL_PROGRESSION_H
#include "coop_native_enemy_terminal_binding.h"

enum {
    XCX_TERMINAL_WORLD_MODE_SKIP=1,
    XCX_TERMINAL_NO_PARTICIPATION=2,
    XCX_TERMINAL_NO_COMBAT=3,
    XCX_TERMINAL_PROGRESSION_REQUIRED=4
};
typedef struct {
    XcxNativeEnemyTerminalBinding binding;
    uint64_t world,scene_root,scene,controller_control,combat;
    uint32_t game_mode,combat_state,branch;
    uint16_t participation;
    unsigned char game_ready,world_flags,world_ready;
} XcxNativeEnemyTerminalProgression;

/* Unregistered recipient observation, NOT terminal callback authority.
   The caller retains the actual owner-thread/session/world/strong-pin authority
   of the terminal binding adapter throughout this call. The shared reader
   rechecks native ownership; it cannot manufacture that private authority.
   Success means two matching observations, including PROGRESSION_REQUIRED.
   Remote ownership skips the species callback only; it does not suppress the
   participation/combat reward path. Native branch inputs are never rewritten.
   Status, action cancellation, relation queue, movement resources, original
   source publication and once-only dispatch remain separate prerequisites.
   No native calls, writes, registration, history or dispatch permission.
   Explicit enabled==1 is required; other values cause no native reads. */
int xcx_native_enemy_terminal_progression_sample(
    const XcxNativeEnemyTerminalBinding *,unsigned enabled,
    XcxNativeEnemyTerminalRead,XcxNativeEnemyTerminalProgression *,const char **);
#endif
