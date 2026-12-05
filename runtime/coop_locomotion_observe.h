/* Read-only observations for the exact-version experimental actor adapter. */
#ifndef XCX_COOP_LOCOMOTION_OBSERVE_H
#define XCX_COOP_LOCOMOTION_OBSERVE_H

#include <stdint.h>

/* The checked main NSO registers 308 AT names. These are numeric tag candidates,
   not a claim that a particular animation or player action occurred. */
enum { XCX_COOP_LOCOMOTION_TAG_COUNT = 308, XCX_COOP_LOCOMOTION_TAG_WORDS = 5 };

typedef struct XcxCoopLocomotionObservation {
    uint64_t active_tags[XCX_COOP_LOCOMOTION_TAG_WORDS];
    uint32_t record_count;
    uint32_t ignored_tag_count;
    uint32_t max_ignored_tag; /* zero when ignored_tag_count is zero */
    uint8_t ready;
    uint8_t reserved[3];
} XcxCoopLocomotionObservation;

/* Caller must already validate the actor's live handle and exact game build,
   and call on its update thread. This helper performs no writes or game calls.
   Reads actor+1f8, component+20, child readiness and its 16-byte tag records;
   rechecks actor/component/child/array ownership before publishing the result.
   A changed/unreadable link or count above 308 returns 0 and zeros the entire
   output. The record cap is an observation bound, not a native count invariant.
   IDs outside 0..307 are ignored and counted; native construction can store -1
   for unregistered names. This observes only the known registry subset, not all
   native tags. Empty lists are valid. Duplicate tags use the first record,
   matching the native lookup. This is a bounded observation, not an atomic
   snapshot of concurrently changing record contents or an ownership lock. */
int xcx_coop_locomotion_observe(uint64_t actor, uint64_t expected_component,
                               uint64_t expected_child,
                               XcxCoopLocomotionObservation *out);

/* Returns zero for NULL or an out-of-range tag. */
int xcx_coop_locomotion_tag_active(const XcxCoopLocomotionObservation *observation,
                                  uint32_t tag);

#endif
