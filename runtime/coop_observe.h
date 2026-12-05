#ifndef XCX_COOP_OBSERVE_H
#define XCX_COOP_OBSERVE_H

#include <stddef.h>
#include <stdint.h>

// Call only on the actor update thread, behind the exact-NSO hook guard. The read
// callback must reject unreadable/out-of-range guest memory; resolve must check
// the native handle generation without calling guest code. Neither may write.
typedef int (*XcxCoopReadMemory)(uint64_t address, void *out, size_t size);
typedef uint64_t (*XcxCoopResolveActor)(uint32_t handle);

typedef struct XcxCoopEnemySnapshot {
    // This pair identifies an observation in this process, not a shared-world
    // entity. Handles and enemy-data IDs are not unique across game instances.
    uint32_t local_handle;
    uint16_t enemy_data_id;
    uint16_t level;
    uint16_t family;
    uint8_t hp_depleted; // The script IsDead predicate; not completed death/rewards.
    uint64_t actor;
    uint64_t battle_component;
    int32_t hp;
    int32_t max_hp;
    float xyz[3];
} XcxCoopEnemySnapshot;

typedef struct XcxCoopPartyIdentity {
    uint32_t local_handle;
    uint16_t character_data_id;
    uint16_t party_slot;
    uint64_t actor;
    char label[64]; // Optional printable engine identifier; empty if unavailable.
} XcxCoopPartyIdentity;

typedef struct XcxCoopAreaSnapshot {
    // Request-side candidates only: these fields can change before loading ends.
    // An inactive transition is not by itself proof of loaded scene identity.
    uint32_t scene_type;
    char map_name[32];
    uint64_t extra_owner;
    uint32_t extra_id;
    uint8_t extra_available;
    uint64_t transition_owner;
    uint32_t controller_flags;
    uint64_t callback;
    uint64_t adjustor;
    uint64_t phase_label_pointer;
    char phase_label[64];
    uint8_t controller_available;
    uint8_t transition_active;
} XcxCoopAreaSnapshot;

// Return 1 only for a complete validated snapshot. All failure paths clear out.
// These observers never call the game or change guest memory, targets or stats.
int xcx_coop_observe_enemy(uint64_t module_base, uint64_t local_actor,
                           const uint64_t party_actors[4], XcxCoopReadMemory read,
                           XcxCoopResolveActor resolve, XcxCoopEnemySnapshot *out);
// Observe a generation-validated enemy without reading/changing the local
// selected target. Used after a candidate spawn identity lookup; excludes all
// supplied party actors and repeats the same enemy/component/HP safeguards.
int xcx_coop_observe_enemy_actor(uint64_t module_base, uint32_t handle,
                                 uint64_t expected_actor, const uint64_t party_actors[4],
                                 XcxCoopReadMemory read, XcxCoopResolveActor resolve,
                                 XcxCoopEnemySnapshot *out);
int xcx_coop_observe_party(uint32_t handle, uint64_t expected_actor,
                           XcxCoopReadMemory read, XcxCoopResolveActor resolve,
                           XcxCoopPartyIdentity *out);
int xcx_coop_observe_area(uint64_t module_base, XcxCoopReadMemory read,
                          XcxCoopAreaSnapshot *out);

enum {
    XCX_COOP_DIAG_LOCAL_TYPE = 1u << 0,
    XCX_COOP_DIAG_LOCAL_SELF = 1u << 1,
    XCX_COOP_DIAG_LOCAL_TARGET = 1u << 2,
    XCX_COOP_DIAG_LOCAL_IDENTITY = 1u << 3,
    XCX_COOP_DIAG_LOCAL_LABEL = 1u << 4,
    XCX_COOP_DIAG_TARGET_RESOLVED = 1u << 5,
    XCX_COOP_DIAG_TARGET_TYPE = 1u << 6,
    XCX_COOP_DIAG_TARGET_SELF = 1u << 7,
    XCX_COOP_DIAG_TARGET_IDENTITY = 1u << 8,
    XCX_COOP_DIAG_TARGET_POSITION = 1u << 9,
    XCX_COOP_DIAG_COMPONENT = 1u << 10,
    XCX_COOP_DIAG_VTABLE = 1u << 11,
    XCX_COOP_DIAG_OWNER_HANDLE = 1u << 12,
    XCX_COOP_DIAG_OWNER_CACHE = 1u << 13,
    XCX_COOP_DIAG_HP = 1u << 14,
    XCX_COOP_DIAG_MAX_HP = 1u << 15
};

typedef struct XcxCoopTargetDiagnostic {
    uint32_t fields_read;
    uint64_t local_actor;
    uint8_t local_type;
    uint32_t local_self_handle, target_handle;
    uint16_t local_data_id, local_party_slot;
    uint32_t local_label_length;
    unsigned char local_label_prefix[16]; // Escaped/hex logging only, not a string.
    uint64_t target_actor;
    uint8_t target_type;
    uint32_t target_self_handle;
    uint16_t target_data_id, target_party_slot;
    float xyz[3];
    uint64_t battle_component, battle_vtable, owner_actor, owner_cache;
    uint32_t owner_handle;
    int32_t hp, max_hp;
} XcxCoopTargetDiagnostic;

// Partial scalar diagnostics only, never a validated entity or replication
// input. No type/vtable assumptions are used. Check fields_read before logging
// each field; wrong layouts may produce arbitrary numbers. No native calls.
uint32_t xcx_coop_observe_target_diagnostic(uint64_t module_base, uint64_t local_actor,
                                           XcxCoopReadMemory read, XcxCoopResolveActor resolve,
                                           XcxCoopTargetDiagnostic *out);

#endif
