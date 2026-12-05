/* Read-only admission for original player actions and bounded defeat records. */
#ifndef XCX_COOP_NATIVE_ACTION_H
#define XCX_COOP_NATIVE_ACTION_H
#include "coop_native_combat.h"

enum { XCX_NATIVE_ACTION_EVENTS=8, XCX_NATIVE_ACTION_FRAME_MAX=280 };
typedef struct XcxNativeActionEvent {
    uint64_t actor_id,target_id,parameter;
    uint16_t event,movement;
    unsigned subtype;
} XcxNativeActionEvent;
typedef struct XcxNativeActionFrame {
    unsigned count;
    XcxNativeActionEvent events[XCX_NATIVE_ACTION_EVENTS];
} XcxNativeActionFrame;

/* One bounded native channel0/subtype0 envelope of untouched category2 records:
   subtype3 target IDs, or subtype2 actor event2c with basic index8/9,
   followed by exactly one subtype2/event7b/parameter0 queue boundary.
   All records name one actor; at least one target/basic record precedes the
   terminal marker. The eight-record bound includes that marker. A marker alone
   or an incomplete group is never admitted.
   The separate end form is exactly two subtype2 records: event1/parameter0
   then event7b/parameter0, both with the same native movement. Recipient motion
   table bounds and native cleanup are checked by runtime authority; the FFFF
   sentinel remains unsupported. It cannot
   mix with target/basic records. Framing grants no state transition authority.
   The separate equipped Arts form is exactly event2c with index0/1/2/6/7 followed by
   event7b/parameter0. It cannot mix with target/basic/end or another Arts request.
   The separate defeat form is event2f/parameter0 then event7b/parameter0, both
   movement173. It is either isolated or followed by exactly three subtype3
   targets [0,0,nonzero]. All five records keep their captured order; only this
   form permits zero targets or a nonterminal marker. Runtime authority must
   bind the nonzero target to the owned enemy and validate native defeat state.
   The separate post-Art form contains one to three distinct19/0,5f/2,70/0
   records followed by7b/0. Observed movements499/858/920 are framed;
   movement921 is limited to separate19/0+7b/0 or70/0+7b/0. Recipient ownership and native
   callback prerequisites are checked separately from this pure framing.
   It cannot mix with target/basic/Arts/end/defeat. At most one19 per frame
   bounds the two child-queue reservations across eight reliable messages.
   Header and stack padding stay opaque; record order is preserved.
   Decoding supplies no authority. No damage/status companion is admitted. */
int xcx_native_action_frame_decode(const void *,size_t,XcxNativeActionFrame *);
/* EXPERIMENT (native_admission = relaxed only). Framing without gameplay
   semantics: 1..8 native subtype2 (32-byte) or subtype3 (24-byte) records,
   one nonzero actor, a target never equal to the actor, exact inner length.
   Any event id, parameter or movement; no terminal 7b required (the native
   recipient queue releases on a later marker). Supplies no authority: the
   runtime still binds the actor to an owned player, targets to the owned
   enemy, and movements to the recipient's motion map. */
int xcx_native_action_frame_decode_framed(const void *,size_t,XcxNativeActionFrame *);
/* Strict decode, or the framed form when the relaxed experiment is enabled. */
int xcx_native_action_frame_decode_any(const void *,size_t,XcxNativeActionFrame *);
void xcx_native_action_set_relaxed(int enabled);
int xcx_native_action_relaxed(void);
/* Indices present in the captured test profile. This is only framing;
   current descriptors, callbacks and ownership still need runtime admission. */
static inline int xcx_native_action_is_equipped_arts(uint64_t index) {
    return index<=2 || index==6 || index==7;
}
/* Pure recognition of the two exact defeat forms; supplies no ownership or
   native state authority and does not change the frame. */
int xcx_native_action_frame_is_defeat(const XcxNativeActionFrame *);
/* Returns bits0/1/2 for a complete19/5f/70 post-Art group, zero otherwise.
   Pure framing only; native recipient prerequisites remain default-closed. */
/* Nonzero for a complete post-defeat downed-motion group: 17 and/or 1b then
   7b, one actor, parameter 0, one shared non-sentinel movement. */
int xcx_native_action_frame_is_downed(const XcxNativeActionFrame *);
/* A frame whose first five records are a complete defeat group, followed only
   by records without a 7b terminator: truncate it to the defeat group in place
   and return the omitted record count; 0 leaves the frame unchanged. */
unsigned xcx_native_action_frame_trim_defeat_tail(unsigned char *bytes,size_t *size);
unsigned xcx_native_action_frame_followup_mask(const XcxNativeActionFrame *);
typedef int (*XcxNativeActionAuthority)(void *,const XcxNativeCombatContext *,
    const XcxNativeActionFrame *,const unsigned char *,size_t);
/* Disabled unless explicitly registered. Same owner/phase and native reliable
   replay contract as combat authority; callbacks never mutate game state. */
int xcx_native_action_set_authority(XcxNativeActionAuthority,void *);
int xcx_native_action_admit(const XcxNativeCombatContext *,const void *,size_t);
#endif
