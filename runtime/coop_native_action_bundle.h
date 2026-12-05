#ifndef XCX_COOP_NATIVE_ACTION_BUNDLE_H
#define XCX_COOP_NATIVE_ACTION_BUNDLE_H
#include "coop_native_action.h"
#include "coop_native_enemy_action.h"

enum { XCX_NATIVE_ACTION_BUNDLE_RECORDS=8, XCX_NATIVE_ACTION_BUNDLE_MAX=408,
       XCX_NATIVE_ACTION_BUNDLE_PLAYER=1, XCX_NATIVE_ACTION_BUNDLE_ENEMY=2,
       XCX_NATIVE_ACTION_BUNDLE_COUNTER=3 };

typedef struct XcxNativeCombatCounterEvent {
    uint64_t actor_id;
    uint32_t classification;
    int32_t delta;
    unsigned offset,size;
} XcxNativeCombatCounterEvent;
typedef struct XcxNativeCombatCounterFrame {
    unsigned count;
    XcxNativeCombatCounterEvent events[XCX_NATIVE_ACTION_BUNDLE_RECORDS];
} XcxNativeCombatCounterFrame;
/* One exact category2/subtype5 record, including its eight-byte header.
   This checks only the native +/-1 classification shape, not actor ownership,
   counter bounds or relationship provenance. offset is zero until projection. */
int xcx_native_combat_counter_record_decode(const void *,size_t,XcxNativeCombatCounterEvent *);

typedef struct XcxNativeActionBundleRecord {
    unsigned offset,size,owner;
} XcxNativeActionBundleRecord;

typedef struct XcxNativeActionBundle {
    unsigned count,player_size,enemy_size;
    XcxNativeActionBundleRecord records[XCX_NATIVE_ACTION_BUNDLE_RECORDS];
    XcxNativeActionFrame player;
    XcxNativeEnemyActionFrame enemy;
    unsigned char player_bytes[XCX_NATIVE_ACTION_FRAME_MAX];
    unsigned char enemy_bytes[XCX_NATIVE_ENEMY_ACTION_FRAME_MAX];
    XcxNativeCombatCounterFrame counters;
} XcxNativeActionBundle;

/* Structural projection only; unregistered with transport and dispatch.
   Accept at most one closed player group and one enemy group, using the
   existing codecs to classify each distinct action actor. Counter records form
   one separate projection across actors, never part of either action projection.
   Any of the three groups may be absent; at least one record is required.
   The total limit is eight original records, including the player's marker.
   records[] retains offsets, sizes and order in the caller's original frame.
   The byte projections copy each actor's records in their original order and
   change only the envelope length. They are validation views, never separate
   deliveries or replacements for the original combined packet. The enemy
   decoder's event offsets refer to enemy_bytes, not the original frame.
   No IDs, directions, resources, queue capacity or reservation semantics are
   authorized here. Counter offsets refer to the original combined frame.
   A lone target record is structurally an enemy group only;
   explicit retained actor ownership remains a future authority requirement. */
int xcx_native_action_bundle_decode(const void *,size_t,XcxNativeActionBundle *);
/* V204: the session's two player actor ids (the drains record them from the
   player combat binding; 0 = unknown). With the open (passthrough) enemy
   decoder both decoders frame a single-actor group by structure, so the
   decode above assigns such a group by its actor: a known player's group is
   the player group, any other actor's group is an enemy group. */
void xcx_native_action_bundle_set_players(uint64_t local,uint64_t remote);

/* Default-closed authority for host-originated envelopes containing an enemy
   group. Registration alone does not route any transport packets here. The
   callback must validate both projected groups as one operation, including
   exact current owners, native resources and aggregate queue effects.
   Original reliable handling owns delivery and replay suppression; this API
   is read-only and does not reserve or consume a gameplay action. The ordinary
   registration excludes counters; their explicit registration additionally
   requires exact counter owners and ordered whole-carrier counter bounds. */
typedef int (*XcxNativeActionBundleAuthority)(void *,const XcxNativeCombatContext *,
    const XcxNativeActionBundle *,const unsigned char *,size_t);
int xcx_native_action_bundle_set_authority(XcxNativeActionBundleAuthority,void *);
int xcx_native_action_bundle_set_counter_authority(XcxNativeActionBundleAuthority,void *);
int xcx_native_action_bundle_admit(const XcxNativeCombatContext *,const void *,size_t);
#endif
