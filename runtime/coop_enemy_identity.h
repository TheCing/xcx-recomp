#ifndef XCX_COOP_ENEMY_IDENTITY_H
#define XCX_COOP_ENEMY_IDENTITY_H

#include "coop_observe.h"

#define XCX_COOP_ENEMY_RECORD_LIMIT 4096u

typedef struct XcxCoopEnemyIdentity {
    // Candidate key is (source_bank_id, source_ordinal). Group key is source
    // metadata and can repeat (including zero). Equality across loaded maps is
    // unverified; caller still needs a validated map/session/lifecycle protocol.
    uint32_t source_bank_id;
    uint32_t group_key;
    uint32_t source_ordinal;
    uint32_t local_handle;
    uint16_t enemy_data_id;
    uint64_t actor;
    uint64_t battle_component;
    uint64_t record;
} XcxCoopEnemyIdentity;

// Read-only, exact-NSO helpers. Call on the validated actor update thread.
// Return 1 for one matching record with one generation-valid enemy member.
// Invalid, ambiguous, changing and unsupported layouts return 0 and clear out.
// A scan is bounded but more expensive than a target HP read; throttle callers.
int xcx_coop_enemy_identity_for_actor(uint64_t module_base, uint32_t handle,
                                     uint64_t actor, XcxCoopReadMemory read,
                                     XcxCoopResolveActor resolve,
                                     XcxCoopEnemyIdentity *out);
int xcx_coop_enemy_identity_for_key(uint64_t module_base, uint32_t source_bank_id,
                                   uint32_t source_ordinal, uint32_t group_key, XcxCoopReadMemory read,
                                   XcxCoopResolveActor resolve,
                                   XcxCoopEnemyIdentity *out);

enum {
    XCX_COOP_ID_DIAG_BAD_ARGUMENT = 1,
    XCX_COOP_ID_DIAG_STALE_ACTOR,
    XCX_COOP_ID_DIAG_ROOT_READ,
    XCX_COOP_ID_DIAG_MANAGER_READ,
    XCX_COOP_ID_DIAG_MANAGER_TYPE,
    XCX_COOP_ID_DIAG_LIST_READ,
    XCX_COOP_ID_DIAG_LIST_TYPE,
    XCX_COOP_ID_DIAG_CONTEXT_GUARD,
    XCX_COOP_ID_DIAG_RECORD_GUARD,
    XCX_COOP_ID_DIAG_RING_INVALID,
    XCX_COOP_ID_DIAG_MEMBER_LIMIT,
    XCX_COOP_ID_DIAG_NO_TARGET,
    XCX_COOP_ID_DIAG_MULTI_MEMBER_TARGET,
    XCX_COOP_ID_DIAG_DUPLICATE_ACTOR,
    XCX_COOP_ID_DIAG_KEY_GUARD,
    XCX_COOP_ID_DIAG_VALID
};

typedef struct XcxCoopEnemyIdentityListDiagnostic {
    uint64_t pointer, vtable, source, records;
    uint32_t bank, capacity, count;
} XcxCoopEnemyIdentityListDiagnostic;

typedef struct XcxCoopEnemyIdentityDiagnostic {
    uint32_t status;
    uint64_t root, manager, manager_vtable;
    XcxCoopEnemyIdentityListDiagnostic lists[2];
    uint32_t records_seen, single_records, multi_records, empty_records, nodes_seen, target_matches;
    uint32_t current_list, current_index, current_key, current_bank, current_ordinal, current_members;
    uint64_t current_record, current_vtable, current_sentinel;
    uint64_t matched_record;
    uint32_t matched_key, matched_bank, matched_ordinal, matched_members;
} XcxCoopEnemyIdentityDiagnostic;

// Explains a rejected actor lookup using bounded reads only. Raw fields here
// are diagnostic candidates, never authority/replication input. Multi-member
// rings are inspected only to explain rejection, not to relax the finder.
uint32_t xcx_coop_enemy_identity_diagnostic(uint64_t module_base, uint32_t handle,
                                           uint64_t actor, XcxCoopReadMemory read,
                                           XcxCoopResolveActor resolve,
                                           XcxCoopEnemyIdentityDiagnostic *out);

#endif
