#ifndef XCX_COOP_NATIVE_ENEMY_DAMAGE_H
#define XCX_COOP_NATIVE_ENEMY_DAMAGE_H
#include "coop_native_combat.h"
/* Separate default-closed direction for original host-enemy damage addressed
   to the guest player. Reuses the original subtype6 framing without changing
   any control bits or payload bytes. No runtime authority is registered here.
   A future callback must validate native human callbacks, owned actor/session
   lifetimes and the aggregate queued HP budget before original dispatch. */
int xcx_native_enemy_damage_set_authority(XcxNativeCombatAuthority,void *);
int xcx_native_enemy_damage_admit(const XcxNativeCombatContext *,const void *,size_t);
#endif
