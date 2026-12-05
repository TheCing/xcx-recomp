#ifndef XCX_COOP_NATIVE_ACTION_ARTS_H
#define XCX_COOP_NATIVE_ACTION_ARTS_H
#include "coop_native_action_weapon.h"

typedef struct XcxNativeActionArtsProcRow {
    uint16_t event,definition,kind,cooldown;
    uint8_t chance,requires_engagement;
    uint16_t reserved;
} XcxNativeActionArtsProcRow;

typedef struct XcxNativeActionArtsSample {
    XcxNativeActionWeaponSample weapon;
    uint64_t target,history,proc,combat,model,core,cache,descriptor,world,dirty;
    uint32_t target_handle,index,history_class[3],history_flags,projected_flags,class_mask;
    uint64_t party_actors[4];
    uint32_t party_handles[4],new_history_class,history_active,transition_allowed;
    uint8_t party_enabled[4];
    uint32_t game_state,proc_active[4],proc_current[4],proc_states[4][16],probability[2];
    uint32_t bone_index,bone_count;
    uint16_t mode_counters[3];
    uint8_t combo[16][3],combat_gate;
    uint8_t reserved;
    XcxNativeActionArtsProcRow notifications[3];
} XcxNativeActionArtsSample;

/* Additional read-only recipient prerequisites for equipped Arts0/1/2/6/7.
   This is not admission. The caller must retain current session/player/enemy,
   equipped descriptor, native queue and callback-resource authority. Invoke on
   RECEIVE/PRE, not SEND: source publication does not execute this handler.
   Two matching snapshots, exact current generations and remote foot slot1;
   bounded history row (active0/1; a denied class transition is the original
   no-write8a340 return), initialized native globals and a clean optional height
   route only. Party-target Arts additionally observe four native selected
   handles; the caller must match each nonzero result to its owned players.
   Original callbacks are neither called nor suppressed here.
   Dynamic positions/transform values are finite observations, not compared
   across samples. Clears out on refusal; no native writes/calls or FP work. */
int xcx_native_action_arts_sample(uint64_t actor,uint32_t handle,
    uint64_t target,uint32_t target_handle,unsigned index,
    XcxNativeActionArtsSample *out,const char **why);
#endif
