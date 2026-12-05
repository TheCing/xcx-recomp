#ifndef XCX_COOP_NATIVE_ENEMY_ACTION_OBSERVE_H
#define XCX_COOP_NATIVE_ENEMY_ACTION_OBSERVE_H
#include "coop_native_combat_runtime.h"
/* Diagnostic identity only; ready remains zero. Does not grant authority. */
int xcx_native_enemies_publication_target(Cpu *,uint64_t source_id,
    XcxNativeEnemyCombatBinding *,const char **why);
/* Existing native456bd8 entry, before its original publication. Always zero. */
int xcx_native_enemy_action_publish_observe(Cpu *);
#endif
