#ifndef XCX_COOP_NATIVE_ACTION_WEAPON_H
#define XCX_COOP_NATIVE_ACTION_WEAPON_H
#include <stdint.h>

typedef struct XcxNativeActionWeaponEntry {
    uint64_t actor,kind,attachment;
    uint32_t handle,parent;
} XcxNativeActionWeaponEntry;
typedef struct XcxNativeActionWeaponSample {
    uint64_t actor,kind,ui_root,ui_record,ui_context;
    uint32_t handle,weapon_mode,party_slot;
    XcxNativeActionWeaponEntry weapons[2];
} XcxNativeActionWeaponSample;

/* Bounded read-only prerequisites for original1aacf0/1ab434/1ede90.
   Returns two matching owned snapshots; clears out on any refusal. It performs
   no native calls, writes, admission or mode change. The caller must retain its
   player/session authority and compare this with the surrounding action sample.
   Only two current type7 weapons, no child actors/attachments/model callback,
   and one exact native foot-party slot are supported. Visibility bits and the
   UI mode byte are not frozen; original code owns those dynamic values. */
int xcx_native_action_weapon_sample(uint64_t actor,uint32_t handle,
    XcxNativeActionWeaponSample *out,const char **why);
#endif
