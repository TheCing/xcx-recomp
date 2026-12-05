#ifndef XCX_COOP_NATIVE_ACTION_FOLLOWUP_H
#define XCX_COOP_NATIVE_ACTION_FOLLOWUP_H
#include <stddef.h>
#include <stdint.h>
#include "coop_native_action_weapon.h"

enum { XCX_NATIVE_FOLLOWUP_QUEUE_BYTES=0x84c-0x274 };
/* Read-only validation of the original weapon child's 32-entry request queue,
   sampled from child+274 through+84b. Required space includes pending native
   event19 callbacks and the complete incoming reliable batch. This proves
   only partition/capacity, never child ownership or native event admission. */
int xcx_native_action_followup_queue(const void *bytes,size_t size,unsigned required);

enum { XCX_NATIVE_FOLLOWUP_WEAPON=1, XCX_NATIVE_FOLLOWUP_PROC=2, XCX_NATIVE_FOLLOWUP_VISIBLE=4 };
typedef struct XcxNativeFollowupChild {
    uint64_t effect_owner,accessory,movement,child,request_entry,kind_getters[3];
    unsigned char kind_header[24],movement_header[40],child_header[33];
    unsigned char queue[XCX_NATIVE_FOLLOWUP_QUEUE_BYTES];
} XcxNativeFollowupChild;
typedef struct XcxNativeActionFollowupSample {
    XcxNativeActionWeaponSample weapon;
    XcxNativeFollowupChild children[2];
    uint64_t proc,proc_vtable;
    uint32_t mask,pending19,reserved,proc_selected;
    uint16_t slot;
    uint8_t party_ready;
    unsigned char party[0x54],proc_row[0x410];
} XcxNativeActionFollowupSample;
/* Actual remote recipient prerequisites only. SEND retains its owned source
   bytes; RECEIVE/PRE must obtain this current snapshot before native dispatch.
   One19 per admitted frame, at most8 frames per reliable packet, plus every
   already queued19 callback determine the child reservation. No writes/calls. */
int xcx_native_action_followup_sample(uint64_t actor,uint32_t handle,unsigned mask,
    unsigned pending19,XcxNativeActionFollowupSample *out,const char **why);
#endif
