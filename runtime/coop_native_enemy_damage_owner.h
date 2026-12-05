#ifndef XCX_COOP_NATIVE_ENEMY_DAMAGE_OWNER_H
#define XCX_COOP_NATIVE_ENEMY_DAMAGE_OWNER_H
#include "coop_native_combat_runtime.h"

typedef struct XcxNativeEnemyDamageActor {
    uint64_t actor,component,kind,movement,action,battle,battle_actor;
    uint32_t handle,flags,current_target;
    int32_t hp,max_hp;
    uint16_t party_index;
    unsigned char active,cleanup,enabled,gate;
} XcxNativeEnemyDamageActor;
typedef struct XcxNativeEnemyDamageOwnerSample {
    XcxNativePlayerCombatBinding players;
    XcxNativeEnemyCombatBinding enemy;
    XcxNativeEnemyDamageActor source,target;
    uint64_t backend,backend_control,peer,peer_control,child,child_control,owner;
    uint64_t counter,notification,notification_rows;
    uint64_t movement_tag_count,movement_tags[16];
    uint32_t notification_count,notification_capacity,notification_allocated;
    uint32_t party_handle,recipient,fresh;
    unsigned char party_ready,party_active,party_foot,padding;
} XcxNativeEnemyDamageOwnerSample;

/* UNREGISTERED owner prerequisites only, never complete damage admission.
   Explicit enemy_damage=living + enemy_actions=reserved/basic/living/customoff.
   Exact retained host Mesgen -> guest player; host SEND or guest RECEIVE/PRE.
   The two coherent read-only samples expose human HP and callback routes.
   No permanent HP-percentage policy is imposed here. Fresh recipients require
   the original living/local-human branch and local foot master; SEND does not
   impose the recipient's transient movement, party, notification or tag state.
   Recipient238 may be null, matching the original7372c skip branch.
   The caller MUST separately prove all original72c74 callback resources,
   threshold/tag capacity and aggregate queued HP budget before dispatch.
   In particular, the notification rows and optional e7490 bank are NOT made
   safe merely by this snapshot. No native call, write, registration or ticket
   consumption occurs. A retained SEND amount is not spent again.
   Input is the decoded original subtype6 frame; output is zero on refusal. */
int xcx_native_enemy_damage_owner_sample(Cpu *,const XcxNativeCombatContext *,
    const XcxNativeCombatFrame *,XcxNativeEnemyDamageOwnerSample *,const char **why);
#endif
