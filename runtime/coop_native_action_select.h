#ifndef XCX_COOP_NATIVE_ACTION_SELECT_H
#define XCX_COOP_NATIVE_ACTION_SELECT_H
#include "coop_native_action_bundle.h"
/* The raw native head also contains nonselected property/other companions.
   Its byte bound permits at most62 eight-byte headers; delivery remains8. */
/* V185 (V184 manual): an enemy's death packs its death events and a -1 counter
   record for every relationship into one batch; at 512 bytes such a batch was
   refused unread, so the guest never got its player's -1 and its battle never
   ended. The source bound is now 4096 bytes / 512 records; the selected frame
   bound (8 records, 408 bytes) is unchanged. */
enum { XCX_NATIVE_ACTION_SOURCE_MAX=4096, XCX_NATIVE_ACTION_SOURCE_RECORDS=512 };
typedef struct XcxNativeActionSelection {
    unsigned size,count,player_events,enemy_events;
    unsigned skipped_player,skipped_enemy,omitted_cancellations;
    unsigned char bytes[XCX_NATIVE_ACTION_BUNDLE_MAX];
    unsigned counter_events;
    unsigned enemy_taken;  /* V247: records of this enemy in this group (open mode) */
    unsigned enemy_more;   /* V242: records of this enemy in the batch behind this group */
} XcxNativeActionSelection;
/* Host opt-in selection from one immutable native packed broadcast. Each
   supported actor group is selected completely and keeps its original order.
   Scan at most512 bytes/62 raw records. The combined selected result remains
   at most8 records/408 bytes; excess selection fails without a partial group.
   Unsupported groups are excluded before any authority decision. The exact
   native7a cancellation is an explicit unsupported companion, not a marker
   or prerequisite for14. This first candidate does not synchronize it.
   Once selected, the combined envelope is admitted and handed off atomically;
   a later refusal must never retry just its player projection. No authority,
   source mutation, gameplay writes or native calls occur here. */
int xcx_native_action_select(const void *,size_t,uint64_t player,uint64_t other_player,
    uint64_t enemy,XcxNativeActionSelection *,const char **why);
/* Explicit, presently unintegrated counter-aware variant. All subtype5 records
   must belong to the three exact supplied IDs and pass the counter codec.
   Malformed/foreign counters refuse the whole selection, never a partial
   counter group. Counter-only and mixed groups retain original record order.
   The legacy entry above continues to discard subtype5 companions. */
int xcx_native_action_select_counters(const void *,size_t,uint64_t player,uint64_t other_player,
    uint64_t enemy,XcxNativeActionSelection *,const char **why);
/* Milestone 1 step 2: the counter-aware selection of enemies[which] out of a
   batch that may name every listed shared enemy. Records and counters of the
   other listed enemies are left for their own selections (never refused);
   with_player adds the player group and the players' counters. One listed
   enemy with with_player equals the call above. */
int xcx_native_action_select_shared(const void *,size_t,uint64_t player,uint64_t other_player,
    const uint64_t *enemies,unsigned count,unsigned which,int with_player,XcxNativeActionSelection *,const char **why);
/* V242 (passthrough): the enemy's records of the batch from index `skip` on,
   as one more group of at most 8, in their original order; no player group,
   no counters. enemy_more of the result says whether another group follows. */
int xcx_native_action_select_shared_more(const void *,size_t,uint64_t player,uint64_t other_player,
    const uint64_t *enemies,unsigned count,unsigned which,unsigned skip,XcxNativeActionSelection *,const char **why);
/* V218 (V217 manual and publish tally): the original game publishes a driven
   Skell's own action records (boarding 3d, the 7b queue boundary, target and
   movement events) under the Skell network object's id, in the same packed
   broadcasts as its pilot's, and the drains kept only the players' records.
   This selects one actor's subtype2 (event) and subtype3 (target) records in
   their original order as one reliable frame: 8 zero bytes, the 16-byte batch
   header with the new length, then the untouched records. At most 8 records
   and XCX_NATIVE_ACTION_FRAME_MAX bytes; more refuses the whole selection.
   Pure: no authority, source mutation or native call. Returns 1 with the
   frame in *out (count = records), 0 with *why otherwise. */
int xcx_native_action_select_actor(const void *,size_t,uint64_t actor,XcxNativeActionSelection *,const char **why);
#endif
