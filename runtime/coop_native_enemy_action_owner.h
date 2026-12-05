#ifndef XCX_COOP_NATIVE_ENEMY_ACTION_OWNER_H
#define XCX_COOP_NATIVE_ENEMY_ACTION_OWNER_H
#include "coop_native_combat_runtime.h"
#include "coop_native_enemy_action.h"

enum { XCX_ENEMY_CONTROL_BYTES=0x10e4-0x38,
       XCX_ENEMY_MOVEMENT_BYTES=0x216c-0xfa0 };
typedef struct XcxNativeEnemyActionHuman {
    uint64_t actor,kind,manager,movement,action,battle,component;
    uint32_t handle,flags;
    int32_t hp,max_hp;
} XcxNativeEnemyActionHuman;
typedef struct XcxNativeEnemyActionOwnerSample {
    XcxNativePlayerCombatBinding players;
    XcxNativeEnemyCombatBinding enemy;
    XcxNativeEnemyActionHuman humans[2];
    uint64_t backend,backend_control,peer,peer_control,child,child_control,owner;
    uint64_t ai,kind,manager,movement,action,resource,component,target_id,target_actor;
    uint32_t flags,target_handle,current_target,kind_state,index,recipient,fresh,has_reserve;
    uint32_t state_id,readiness;
    unsigned char enabled,descriptor[0x154],pool_ready,padding[2];
    unsigned char pool[0x5a8],identities[82][12],ai_bytes[0x158];
    unsigned char control_queue[XCX_ENEMY_CONTROL_BYTES];
    unsigned char movement_queue[XCX_ENEMY_MOVEMENT_BYTES];
} XcxNativeEnemyActionOwnerSample;

/* UNREGISTERED prerequisite helper, not complete admission. The caller must
   separately prove the exact native script loader/registration, resource and
   callback requirements, and bind them to this actor/AI/target snapshot before
   any dispatch. This function grants no transport permission and calls/writes
   no native code. Intended config is explicit reserved/basic/living/customoff.
   Host SEND or guest RECEIVE/PRE only. A source/retained publication does not
   need the recipient's transient idle/queue state. Fresh recipient snapshots
   reserve bounded native queue space and refuse an occupied reservation.
   Input must be a decoded original enemy frame. Repeated identical target3 is
   allowed; at most one14/1 and one42(index1/5,100,0), never target clearing.
   Output is zero on refusal; two identical current owner samples are required. */
int xcx_native_enemy_action_owner_sample(Cpu *,const XcxNativeCombatContext *,
    const XcxNativeEnemyActionFrame *,XcxNativeEnemyActionOwnerSample *,const char **why);
#endif
