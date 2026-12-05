#ifndef XCX_COOP_NATIVE_COMBAT_RUNTIME_H
#define XCX_COOP_NATIVE_COMBAT_RUNTIME_H
#include "cpu.h"
#include "coop_native_combat.h"
typedef struct XcxNativePlayerCombatBinding {
    uint64_t controller,session,local_id,remote_id,local_actor,remote_actor;
    uint32_t local_handle,remote_handle,role;
} XcxNativePlayerCombatBinding;
typedef struct XcxNativeEnemyCombatBinding {
    uint64_t controller,session,id,object,control,actor,battle;
    uint32_t handle;
    int32_t hp,max_hp;
    unsigned ready;
} XcxNativeEnemyCombatBinding;
/* Getters clear output and validate current native generation, component,
   retained ownership, settled world and exact owner Cpu/thread. They acquire
   no additional lock: the callback can run inside player-flow's existing lock.
   They never expose an unpinned object or invoke a native function. */
int xcx_native_player_flow_combat_binding(Cpu *,XcxNativePlayerCombatBinding *);
/* Same strict player binding decision, with an optional first-failing gate. */
int xcx_native_player_flow_combat_inspect(Cpu *,XcxNativePlayerCombatBinding *,const char **why);
int xcx_native_enemies_combat_binding(Cpu *,XcxNativeEnemyCombatBinding *);
/* V241: the same enemy at HP 0 until its slot retires; for forwarding its last
   action records (the death event) only. */
int xcx_native_enemies_dying_binding(Cpu *,XcxNativeEnemyCombatBinding *);
/* Diagnostic only: exact retained target ID/handle/owner, even when readiness,
   publication or freshness prevents authority. Returns ready=0; never admit. */
int xcx_native_enemies_combat_target(Cpu *,uint32_t job_target,XcxNativeEnemyCombatBinding *,const char **why);
int xcx_native_enemy_receive_combat_binding(Cpu *,XcxNativeEnemyCombatBinding *);
void rt_native_combat_register(void);
/* Read-only native damage queue budget shared by independently owned damage
   directions. This supplies no actor or packet authority. The caller must
   validate its current owner thread/target and repeat ownership around it. */
int xcx_native_combat_queue_sample(uint32_t target,uint64_t *pending,const char **why);
/* Existing factory hook, immediately before native70368 transfers ownership.
   Living host only; read-only, bounded diagnostics, never damage authority. */
void rt_native_combat_observe_job(uint64_t manager,uint64_t job,uint64_t sp,uint64_t fp);
const char *xcx_native_combat_runtime_refusal(void);
#endif
