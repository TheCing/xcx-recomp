#ifndef XCX_COOP_NATIVE_ENEMY_STATUS22_H
#define XCX_COOP_NATIVE_ENEMY_STATUS22_H
#include "coop_native_combat_runtime.h"
#include "coop_native_enemy_packet.h"

/* Read-only prerequisites for the captured Mesgen status22 consumer. Caller
   supplies, and rechecks, current retained owner/session bindings. Two equal
   snapshots require the exact definition, only slot14, and the proven class37
   asset lookup whose eleven hashes exclude en_090402. No resource pointee,
   native function, application, allocation or periodic damage is invoked. */
int xcx_native_enemy_status22_check(const XcxNativePlayerCombatBinding *,
    const XcxNativeEnemyCombatBinding *,const char **why);
typedef struct {
    uint32_t source,state,remote;
    uint8_t revision,received;
} XcxNativeEnemyStatus22Applied;
/* Same check, optionally exposes only the already validated bank bytes for
   bounded diagnostics. Output is cleared on refusal; no additional reads. */
int xcx_native_enemy_status22_inspect(const XcxNativePlayerCombatBinding *,
    const XcxNativeEnemyCombatBinding *,XcxNativeEnemyStatus22Applied *,const char **why);
/* Current owner-thread living-mode adapter. On failure outputs stay zero.
   No authority is inferred from a decoded source ID or a previous sample. */
int xcx_native_enemy_status22_authority(uint64_t id,uint64_t *host_id,uint64_t *guest_id,const char **why);
/* Compare the SDK nested array against the admitted semantics, including an
   empty array after native deletion. Does not supply ownership or admission. */
int xcx_native_enemy_status22_object(uint64_t object,const XcxNativeEnemyBaseline *,const char **why);
#endif
