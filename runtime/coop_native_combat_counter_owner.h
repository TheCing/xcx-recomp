#ifndef XCX_COOP_NATIVE_COMBAT_COUNTER_OWNER_H
#define XCX_COOP_NATIVE_COMBAT_COUNTER_OWNER_H
#include "coop_native_combat_runtime.h"
#include "coop_native_action_bundle.h"

enum { XCX_NATIVE_COUNTER_SUBJECTS=3 };
typedef struct XcxNativeCombatCounterActor {
    uint64_t id,actor,component,battle,battle_actor;
    uint32_t handle,flags,counter,changed;
    int32_t hp,max_hp;
    unsigned char cleanup,enabled,gate,padding;
} XcxNativeCombatCounterActor;
typedef struct XcxNativeCombatCounterOwnerSample {
    XcxNativePlayerCombatBinding players;
    XcxNativeEnemyCombatBinding enemy;
    /* Fixed order: host human, guest human, retained host-owned enemy. */
    XcxNativeCombatCounterActor actors[XCX_NATIVE_COUNTER_SUBJECTS];
    uint64_t backend,backend_control,peer,peer_control,child,child_control,owner;
    unsigned recipient,fresh;
} XcxNativeCombatCounterOwnerSample;

/* UNREGISTERED owner prerequisite, not counter authority. Two coherent exact
   living-generation samples; host SEND or guest RECEIVE/PRE only, under the
   existing reserved/basic/living/customoff opt-ins. Event IDs must belong to
   the three retained subjects. Counter and changed words are observations:
   no projected arithmetic, classification provenance or replay permission is
   supplied here. The caller must validate every ordered intermediate counter
   against its whole-carrier prefix and prove native relationship ownership.
   SEND/retained bytes describe changes already made at the source; this helper
   does not apply them again. No native calls, writes, registration or persistent
   contribution ledger. Output is zero on refusal. */
int xcx_native_combat_counter_owner_sample(Cpu *,const XcxNativeCombatContext *,
    const XcxNativeCombatCounterFrame *,XcxNativeCombatCounterOwnerSample *,const char **why);
#endif
