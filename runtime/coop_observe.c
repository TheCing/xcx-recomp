// Original read-only adapter for the exact main NSO guarded by coop_hooks.py.
// Evidence: GetHP 0x3d5e50, GetMHP 0x3d5ed0, GetHpRatioTarget 0x3d0d70,
// the enemy battle vtable at 0x1c31748, and its getters 0x1cc92c/0x1cc978.
#include "coop_observe.h"

#include <math.h>
#include <string.h>

#define ENEMY_BATTLE_VTABLE 0x1c31748ull

static int address(uint64_t pointer) {
    return pointer >= 0x10000 && !(pointer & 7);
}

static int region(XcxCoopReadMemory read, uint64_t start, void *out, size_t size) {
    return start >= 0x10000 && size <= UINT64_MAX - start && read(start, out, size);
}

static int field(XcxCoopReadMemory read, uint64_t pointer, uint64_t offset,
                 void *out, size_t size) {
    if (!address(pointer) || offset > UINT64_MAX - pointer) return 0;
    uint64_t start = pointer + offset;
    return region(read, start, out, size);
}

static int handle_valid(uint32_t handle) {
    return (handle & 0x7ffffu) != 0;
}

static int party_contains(const uint64_t party[4], uint64_t actor) {
    for (int i = 0; i < 4; ++i) if (party[i] && party[i] == actor) return 1;
    return 0;
}

int xcx_coop_observe_enemy_actor(uint64_t module_base, uint32_t handle,
                                 uint64_t expected_actor, const uint64_t party[4],
                                 XcxCoopReadMemory read, XcxCoopResolveActor resolve,
                                 XcxCoopEnemySnapshot *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!read || !resolve || !party || !address(module_base) ||
        module_base > UINT64_MAX - ENEMY_BATTLE_VTABLE ||
        !handle_valid(handle) || !address(expected_actor) ||
        party_contains(party, expected_actor) || resolve(handle) != expected_actor) return 0;

    XcxCoopEnemySnapshot sample = {0};
    sample.local_handle = handle;
    sample.actor = expected_actor;
    uint8_t type;
    uint64_t vtable, owner;
    uint32_t owner_handle, self_handle;
    if (!field(read, sample.actor, 0xb4, &type, sizeof type) || type != 5 ||
        !field(read, sample.actor, 0x130, &self_handle, sizeof self_handle) || self_handle != handle ||
        !field(read, sample.actor, 0x200, &sample.battle_component, sizeof sample.battle_component) ||
        !field(read, sample.battle_component, 0, &vtable, sizeof vtable) ||
        vtable != module_base + ENEMY_BATTLE_VTABLE ||
        !field(read, sample.battle_component, 8, &owner_handle, sizeof owner_handle) ||
        !handle_valid(owner_handle) || resolve(owner_handle) != sample.actor ||
        !field(read, sample.battle_component, 0x10, &owner, sizeof owner) ||
        (owner && owner != sample.actor)) return 0;

    if (!field(read, sample.battle_component, 0x250, &sample.hp, sizeof sample.hp) ||
        !field(read, sample.battle_component, 0x254, &sample.max_hp, sizeof sample.max_hp) ||
        sample.max_hp <= 0 || sample.hp < 0 || sample.hp > sample.max_hp ||
        !field(read, sample.actor, 0x50, sample.xyz, sizeof sample.xyz) ||
        !field(read, sample.actor, 0x28c, &sample.enemy_data_id, sizeof sample.enemy_data_id) ||
        !field(read, sample.battle_component, 0x3e3e, &sample.level, sizeof sample.level) ||
        !field(read, sample.battle_component, 0x32e, &sample.family, sizeof sample.family)) return 0;
    for (int i = 0; i < 3; ++i)
        if (!isfinite(sample.xyz[i]) || fabsf(sample.xyz[i]) > 200000.0f) return 0;

    // Revalidate identity after copying. This is a fail-closed sample on the
    // update thread, not a claim that unrelated guest memory reads are atomic.
    uint32_t self_handle_after, owner_handle_after;
    uint64_t component_after, vtable_after, owner_after;
    uint16_t id_after;
    uint8_t type_after;
    if (resolve(sample.local_handle) != sample.actor ||
        !field(read, sample.actor, 0xb4, &type_after, sizeof type_after) || type_after != 5 ||
        !field(read, sample.actor, 0x130, &self_handle_after, sizeof self_handle_after) || self_handle_after != handle ||
        !field(read, sample.actor, 0x200, &component_after, sizeof component_after) ||
        component_after != sample.battle_component ||
        !field(read, sample.actor, 0x28c, &id_after, sizeof id_after) || id_after != sample.enemy_data_id ||
        !field(read, sample.battle_component, 0, &vtable_after, sizeof vtable_after) || vtable_after != vtable ||
        !field(read, sample.battle_component, 8, &owner_handle_after, sizeof owner_handle_after) ||
        owner_handle_after != owner_handle || resolve(owner_handle_after) != sample.actor ||
        !field(read, sample.battle_component, 0x10, &owner_after, sizeof owner_after) ||
        (owner_after && owner_after != sample.actor) || resolve(handle) != expected_actor) return 0;
    sample.hp_depleted = sample.hp == 0;
    *out = sample;
    return 1;
}

int xcx_coop_observe_enemy(uint64_t module_base, uint64_t local_actor,
                           const uint64_t party[4], XcxCoopReadMemory read,
                           XcxCoopResolveActor resolve, XcxCoopEnemySnapshot *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!read || !resolve || !party || !address(local_actor) || !party_contains(party, local_actor)) return 0;
    uint8_t local_type, type_after;
    uint32_t handle, target_after;
    // Party creation 0xf37c0 -> 0x106db0 -> 0x1f2150 -> 0x1ecc54
    // passes type 2, corroborated by live local Lao diagnostics.
    if (!field(read, local_actor, 0xb4, &local_type, 1) || local_type != 2 ||
        !field(read, local_actor, 0x138, &handle, 4) || !handle_valid(handle)) return 0;
    uint64_t actor = resolve(handle);
    XcxCoopEnemySnapshot sample;
    if (!xcx_coop_observe_enemy_actor(module_base, handle, actor, party, read, resolve, &sample) ||
        !field(read, local_actor, 0xb4, &type_after, 1) || type_after != 2 ||
        !field(read, local_actor, 0x138, &target_after, 4) || target_after != handle || resolve(handle) != actor) return 0;
    *out = sample;
    return 1;
}

int xcx_coop_observe_party(uint32_t handle, uint64_t expected_actor,
                           XcxCoopReadMemory read, XcxCoopResolveActor resolve,
                           XcxCoopPartyIdentity *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!read || !resolve || !handle_valid(handle) || !address(expected_actor) ||
        resolve(handle) != expected_actor) return 0;
    XcxCoopPartyIdentity sample = {0};
    uint8_t type;
    if (!field(read, expected_actor, 0xb4, &type, sizeof type) || type != 2 ||
        !field(read, expected_actor, 0x28c, &sample.character_data_id, sizeof sample.character_data_id) ||
        !field(read, expected_actor, 0x28e, &sample.party_slot, sizeof sample.party_slot) || sample.party_slot >= 4 ||
        !field(read, expected_actor, 0x248, sample.label, sizeof sample.label)) return 0;
    size_t length = 0;
    int printable = 1;
    while (length < sizeof sample.label && sample.label[length]) {
        unsigned char ch = (unsigned char)sample.label[length++];
        if (ch < 0x20 || ch > 0x7e) printable = 0;
    }
    // Names may be unset or localized. Numeric identity remains useful, but
    // never print an unterminated or non-ASCII buffer as a diagnostic label.
    if (!printable || length == sizeof sample.label) memset(sample.label, 0, sizeof sample.label);
    else memset(sample.label + length, 0, sizeof sample.label - length);
    uint16_t id_after, slot_after;
    uint8_t type_after;
    if (resolve(handle) != expected_actor ||
        !field(read, expected_actor, 0xb4, &type_after, sizeof type_after) || type_after != 2 ||
        !field(read, expected_actor, 0x28c, &id_after, sizeof id_after) || id_after != sample.character_data_id ||
        !field(read, expected_actor, 0x28e, &slot_after, sizeof slot_after) || slot_after != sample.party_slot) return 0;
    sample.local_handle = handle;
    sample.actor = expected_actor;
    *out = sample;
    return 1;
}

static int printable_string(const char *text, size_t capacity, size_t *length) {
    for (size_t i = 0; i < capacity; ++i) {
        unsigned char ch = (unsigned char)text[i];
        if (!ch) { *length = i; return 1; }
        if (ch < 0x20 || ch > 0x7e) return 0;
    }
    return 0;
}

int xcx_coop_observe_area(uint64_t module_base, XcxCoopReadMemory read,
                          XcxCoopAreaSnapshot *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!read || !address(module_base) || module_base > UINT64_MAX - 0x26d7230ull) return 0;
    XcxCoopAreaSnapshot sample = {0};
    unsigned char name_storage[36], controller[32] = {0};
    uint32_t name_length;
    if (!field(read, module_base, 0x1f97dbc, &sample.scene_type, sizeof sample.scene_type) || sample.scene_type > 6 ||
        !field(read, module_base, 0x1f97ed8, name_storage, sizeof name_storage) ||
        !field(read, module_base, 0x26d4b50, &sample.extra_owner, sizeof sample.extra_owner) ||
        !field(read, module_base, 0x26d7228, &sample.transition_owner, sizeof sample.transition_owner)) return 0;
    memcpy(&name_length, name_storage + 32, sizeof name_length);
    size_t string_length;
    if (name_length >= sizeof sample.map_name ||
        !printable_string((const char *)name_storage, 32, &string_length) || string_length != name_length) return 0;
    memcpy(sample.map_name, name_storage, name_length);

    if (sample.extra_owner) {
        if (!field(read, sample.extra_owner, 0x50, &sample.extra_id, sizeof sample.extra_id)) return 0;
        sample.extra_available = 1;
    }
    size_t phase_length = 0;
    if (sample.transition_owner) {
        // ctor 0x2ce44c embeds controller at owner+0x68. The native active test
        // (0x2d0a90/0x2d0b48) uses its callback/member-adjustor tuple.
        if (!field(read, sample.transition_owner, 0x70, controller, sizeof controller)) return 0;
        memcpy(&sample.controller_flags, controller, 4);
        memcpy(&sample.callback, controller + 8, 8);
        memcpy(&sample.adjustor, controller + 16, 8);
        memcpy(&sample.phase_label_pointer, controller + 24, 8);
        sample.controller_available = 1;
        sample.transition_active = sample.callback != 0 || (sample.adjustor & 1) != 0;
        if (sample.phase_label_pointer) {
            if (!region(read, sample.phase_label_pointer, sample.phase_label, sizeof sample.phase_label) ||
                !printable_string(sample.phase_label, sizeof sample.phase_label, &phase_length)) return 0;
            memset(sample.phase_label + phase_length, 0, sizeof sample.phase_label - phase_length);
        }
    }

    uint32_t type_after, extra_after;
    uint64_t extra_owner_after, transition_owner_after;
    unsigned char name_after[36], controller_after[32];
    char phase_after[64];
    if (!field(read, module_base, 0x1f97dbc, &type_after, sizeof type_after) || type_after != sample.scene_type ||
        !field(read, module_base, 0x1f97ed8, name_after, sizeof name_after) || memcmp(name_after, name_storage, sizeof name_after) ||
        !field(read, module_base, 0x26d4b50, &extra_owner_after, sizeof extra_owner_after) || extra_owner_after != sample.extra_owner ||
        !field(read, module_base, 0x26d7228, &transition_owner_after, sizeof transition_owner_after) ||
        transition_owner_after != sample.transition_owner) return 0;
    if (sample.extra_owner &&
        (!field(read, sample.extra_owner, 0x50, &extra_after, sizeof extra_after) || extra_after != sample.extra_id)) return 0;
    if (sample.transition_owner &&
        (!field(read, sample.transition_owner, 0x70, controller_after, sizeof controller_after) ||
         memcmp(controller_after, controller, sizeof controller_after))) return 0;
    if (sample.phase_label_pointer &&
        (!region(read, sample.phase_label_pointer, phase_after, phase_length + 1) ||
         memcmp(phase_after, sample.phase_label, phase_length + 1))) return 0;
    *out = sample;
    return 1;
}

uint32_t xcx_coop_observe_target_diagnostic(uint64_t module_base, uint64_t local_actor,
                                           XcxCoopReadMemory read, XcxCoopResolveActor resolve,
                                           XcxCoopTargetDiagnostic *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!read || !resolve || !address(module_base) || !address(local_actor)) return 0;
    XcxCoopTargetDiagnostic sample = {0};
    sample.local_actor = local_actor;
    if (field(read, local_actor, 0xb4, &sample.local_type, 1)) sample.fields_read |= XCX_COOP_DIAG_LOCAL_TYPE;
    if (field(read, local_actor, 0x130, &sample.local_self_handle, 4)) sample.fields_read |= XCX_COOP_DIAG_LOCAL_SELF;
    if (field(read, local_actor, 0x138, &sample.target_handle, 4)) sample.fields_read |= XCX_COOP_DIAG_LOCAL_TARGET;
    if (field(read, local_actor, 0x28c, &sample.local_data_id, 2) &&
        field(read, local_actor, 0x28e, &sample.local_party_slot, 2)) sample.fields_read |= XCX_COOP_DIAG_LOCAL_IDENTITY;
    if (field(read, local_actor, 0x248, sample.local_label_prefix, sizeof sample.local_label_prefix) &&
        field(read, local_actor, 0x288, &sample.local_label_length, 4)) sample.fields_read |= XCX_COOP_DIAG_LOCAL_LABEL;
    if ((sample.fields_read & XCX_COOP_DIAG_LOCAL_TARGET) && handle_valid(sample.target_handle))
        sample.target_actor = resolve(sample.target_handle);
    if (address(sample.target_actor)) {
        sample.fields_read |= XCX_COOP_DIAG_TARGET_RESOLVED;
        if (field(read, sample.target_actor, 0xb4, &sample.target_type, 1)) sample.fields_read |= XCX_COOP_DIAG_TARGET_TYPE;
        if (field(read, sample.target_actor, 0x130, &sample.target_self_handle, 4)) sample.fields_read |= XCX_COOP_DIAG_TARGET_SELF;
        if (field(read, sample.target_actor, 0x28c, &sample.target_data_id, 2) &&
            field(read, sample.target_actor, 0x28e, &sample.target_party_slot, 2)) sample.fields_read |= XCX_COOP_DIAG_TARGET_IDENTITY;
        if (field(read, sample.target_actor, 0x50, sample.xyz, sizeof sample.xyz)) sample.fields_read |= XCX_COOP_DIAG_TARGET_POSITION;
        if (field(read, sample.target_actor, 0x200, &sample.battle_component, 8)) sample.fields_read |= XCX_COOP_DIAG_COMPONENT;
        if (address(sample.battle_component)) {
            if (field(read, sample.battle_component, 0, &sample.battle_vtable, 8)) sample.fields_read |= XCX_COOP_DIAG_VTABLE;
            if (field(read, sample.battle_component, 8, &sample.owner_handle, 4)) {
                sample.fields_read |= XCX_COOP_DIAG_OWNER_HANDLE;
                if (handle_valid(sample.owner_handle)) sample.owner_actor = resolve(sample.owner_handle);
            }
            if (field(read, sample.battle_component, 0x10, &sample.owner_cache, 8)) sample.fields_read |= XCX_COOP_DIAG_OWNER_CACHE;
            if (field(read, sample.battle_component, 0x250, &sample.hp, 4)) sample.fields_read |= XCX_COOP_DIAG_HP;
            if (field(read, sample.battle_component, 0x254, &sample.max_hp, 4)) sample.fields_read |= XCX_COOP_DIAG_MAX_HP;
        }
    }
    *out = sample;
    return sample.fields_read;
}
