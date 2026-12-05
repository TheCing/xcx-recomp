// Original observation code from local exact-NSO structural analysis.
// List creation 0x37f690; list count/index 0x3811e8/0x381344;
// record initialization 0x381200 -> 0x35ee30; membership check 0x3dfa60.
#include "coop_enemy_identity.h"

#include <string.h>

#define ROOT_POINTER 0x1dfc490ull
#define MANAGER_VTABLE 0x1c4cf20ull
#define LIST_VTABLE 0x1c4d250ull
#define RECORD_VTABLE 0x1c4d3d0ull
#define BATTLE_VTABLE 0x1c31748ull
#define RECORD_STRIDE 0x2c0ull
#define SOURCE_STRIDE 0x38ull

typedef struct List {
    uint64_t pointer, source, records;
    uint32_t bank, capacity, count;
    unsigned char header[40];
} List;

typedef struct Context {
    uint64_t base, root, manager;
    List lists[2];
} Context;

typedef struct Record {
    uint64_t pointer, sentinel;
    uint32_t bank, key, ordinal, members;
} Record;

typedef struct Ring {
    uint64_t sentinel, node;
    uint32_t handle;
} Ring;

static int pointer(uint64_t address) { return address >= 0x10000 && !(address & 7); }

static int read_field(XcxCoopReadMemory read, uint64_t address, uint64_t offset,
                       void *out, size_t size) {
    if (!pointer(address) || offset > UINT64_MAX - address) return 0;
    uint64_t start = address + offset;
    return size <= UINT64_MAX - start && read(start, out, size);
}

static uint32_t u32(const unsigned char *data) { uint32_t n; memcpy(&n, data, 4); return n; }
static uint64_t u64(const unsigned char *data) { uint64_t n; memcpy(&n, data, 8); return n; }
static int handle_valid(uint32_t handle) { return (handle & 0x7ffffu) != 0; }

static int context_read(uint64_t base, XcxCoopReadMemory read, Context *context) {
    memset(context, 0, sizeof *context);
    context->base = base;
    if (!pointer(base) || base > UINT64_MAX - ROOT_POINTER - 8 ||
        !read_field(read, base, ROOT_POINTER, &context->root, 8) ||
        !read_field(read, context->root, 0x88, &context->manager, 8)) return 0;
    uint64_t vtable;
    if (!read_field(read, context->manager, 0, &vtable, 8) || vtable != base + MANAGER_VTABLE) return 0;
    uint32_t total = 0;
    for (int i = 0; i < 2; ++i) {
        List *list = &context->lists[i];
        if (!read_field(read, context->manager, 8 + i * 8, &list->pointer, 8)) return 0;
        if (!list->pointer) continue;
        if (!read_field(read, list->pointer, 0, list->header, sizeof list->header) ||
            u64(list->header) != base + LIST_VTABLE) return 0;
        list->bank = u32(list->header + 8);
        list->source = u64(list->header + 0x10);
        list->records = u64(list->header + 0x18);
        list->capacity = u32(list->header + 0x20);
        list->count = u32(list->header + 0x24);
        if (list->capacity > XCX_COOP_ENEMY_RECORD_LIMIT || list->count > list->capacity ||
            list->count > XCX_COOP_ENEMY_RECORD_LIMIT - total ||
            (list->count && (!pointer(list->source) || !pointer(list->records))) ||
            list->records > UINT64_MAX - (uint64_t)list->capacity * RECORD_STRIDE ||
            list->source > UINT64_MAX - (uint64_t)list->capacity * SOURCE_STRIDE) return 0;
        total += list->count;
    }
    // Aliased list pointers would enumerate the same records twice.
    return !context->lists[0].pointer || context->lists[0].pointer != context->lists[1].pointer;
}

static int context_same(const Context *context, XcxCoopReadMemory read) {
    Context after;
    return context_read(context->base, read, &after) && !memcmp(context, &after, sizeof after);
}

static int record_read(const Context *context, const List *list, uint32_t index,
                        XcxCoopReadMemory read, Record *record) {
    unsigned char header[0x60], membership[0x30];
    uint32_t source_key;
    memset(record, 0, sizeof *record);
    record->pointer = list->records + (uint64_t)index * RECORD_STRIDE;
    if (!read_field(read, record->pointer, 0, header, sizeof header) ||
        u64(header) != context->base + RECORD_VTABLE ||
        !read_field(read, record->pointer, 0x1e8, membership, sizeof membership) ||
        !read_field(read, list->source, (uint64_t)index * SOURCE_STRIDE, &source_key, 4)) return 0;
    record->key = u32(header + 8);
    record->bank = u32(header + 0x4c);
    record->ordinal = u32(header + 0x58);
    record->sentinel = u64(membership);
    record->members = u32(membership + 0x2c);
    return record->key == source_key && record->bank == list->bank && record->ordinal == index &&
           record->sentinel == record->pointer + 0x1f0;
}

static int ring_read(const Record *record, XcxCoopReadMemory read, Ring *ring) {
    memset(ring, 0, sizeof *ring);
    if (record->members != 1) return 0;
    uint64_t ends[2];
    unsigned char node[20];
    if (!read_field(read, record->sentinel, 0, ends, sizeof ends) ||
        ends[0] == record->sentinel || ends[0] != ends[1] || !pointer(ends[0]) ||
        !read_field(read, ends[0], 0, node, sizeof node) ||
        u64(node) != record->sentinel || u64(node + 8) != record->sentinel) return 0;
    ring->sentinel = record->sentinel;
    ring->node = ends[0];
    ring->handle = u32(node + 16);
    return handle_valid(ring->handle);
}

static int enemy_read(const Context *context, uint32_t handle, XcxCoopReadMemory read,
                       XcxCoopResolveActor resolve, XcxCoopEnemyIdentity *out) {
    uint64_t actor = resolve(handle), component, vtable, owner;
    uint32_t self_handle, owner_handle;
    uint8_t type;
    uint16_t data_id;
    if (!pointer(actor) || !read_field(read, actor, 0xb4, &type, 1) || type != 5 ||
        !read_field(read, actor, 0x130, &self_handle, 4) || self_handle != handle ||
        !read_field(read, actor, 0x200, &component, 8) ||
        !read_field(read, component, 0, &vtable, 8) || vtable != context->base + BATTLE_VTABLE ||
        !read_field(read, component, 8, &owner_handle, 4) || !handle_valid(owner_handle) ||
        resolve(owner_handle) != actor || !read_field(read, component, 0x10, &owner, 8) ||
        (owner && owner != actor) || !read_field(read, actor, 0x28c, &data_id, 2)) return 0;
    out->actor = actor;
    out->battle_component = component;
    out->local_handle = handle;
    out->enemy_data_id = data_id;
    return 1;
}

static int scan_key(const Context *context, uint32_t bank, uint32_t ordinal, uint32_t group_key,
                     XcxCoopReadMemory read, Record *match) {
    unsigned matches = 0;
    for (int list_index = 0; list_index < 2; ++list_index) {
        const List *list = &context->lists[list_index];
        for (uint32_t i = 0; i < list->count; ++i) {
            Record record;
            if (!record_read(context, list, i, read, &record)) return 0;
            if (record.bank == bank && record.ordinal == ordinal) {
                if (++matches != 1) return 0; // Includes dormant/multi-member duplicates.
                if (record.key != group_key) return 0; // Source metadata must also agree.
                *match = record;
            }
        }
    }
    return matches == 1;
}

int xcx_coop_enemy_identity_for_key(uint64_t base, uint32_t bank, uint32_t ordinal, uint32_t group_key,
                                   XcxCoopReadMemory read, XcxCoopResolveActor resolve,
                                   XcxCoopEnemyIdentity *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!read || !resolve || ordinal >= XCX_COOP_ENEMY_RECORD_LIMIT) return 0;
    Context context;
    Record record, after;
    Ring ring, ring_after;
    XcxCoopEnemyIdentity sample = {0}, enemy_after = {0};
    if (!context_read(base, read, &context) || !scan_key(&context, bank, ordinal, group_key, read, &record) ||
        !ring_read(&record, read, &ring) || !enemy_read(&context, ring.handle, read, resolve, &sample) ||
        !scan_key(&context, bank, ordinal, group_key, read, &after) || memcmp(&record, &after, sizeof record) ||
        !ring_read(&after, read, &ring_after) || memcmp(&ring, &ring_after, sizeof ring) ||
        !enemy_read(&context, ring.handle, read, resolve, &enemy_after) ||
        memcmp(&sample, &enemy_after, sizeof sample) || !context_same(&context, read)) return 0;
    sample.source_bank_id = bank;
    sample.group_key = group_key;
    sample.source_ordinal = record.ordinal;
    sample.record = record.pointer;
    *out = sample;
    return 1;
}

int xcx_coop_enemy_identity_for_actor(uint64_t base, uint32_t handle, uint64_t actor,
                                     XcxCoopReadMemory read, XcxCoopResolveActor resolve,
                                     XcxCoopEnemyIdentity *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!read || !resolve || !handle_valid(handle) || !pointer(actor) || resolve(handle) != actor) return 0;
    Context context;
    Record match = {0};
    unsigned matches = 0;
    if (!context_read(base, read, &context)) return 0;
    for (int list_index = 0; list_index < 2; ++list_index) {
        const List *list = &context.lists[list_index];
        for (uint32_t i = 0; i < list->count; ++i) {
            Record record;
            if (!record_read(&context, list, i, read, &record)) return 0;
            if (record.members != 1) continue;
            Ring ring;
            if (!ring_read(&record, read, &ring)) return 0;
            if (ring.handle == handle) {
                if (++matches != 1) return 0;
                match = record;
            }
        }
    }
    XcxCoopEnemyIdentity sample;
    if (matches != 1 || !context_same(&context, read) ||
        !xcx_coop_enemy_identity_for_key(base, match.bank, match.ordinal, match.key, read, resolve, &sample) ||
        sample.local_handle != handle || sample.actor != actor || sample.record != match.pointer) return 0;
    *out = sample;
    return 1;
}

static uint32_t diagnostic_status(XcxCoopEnemyIdentityDiagnostic *out, uint32_t status) {
    out->status = status;
    return status;
}

uint32_t xcx_coop_enemy_identity_diagnostic(uint64_t base, uint32_t handle, uint64_t actor,
                                           XcxCoopReadMemory read, XcxCoopResolveActor resolve,
                                           XcxCoopEnemyIdentityDiagnostic *out) {
    if (!out) return XCX_COOP_ID_DIAG_BAD_ARGUMENT;
    memset(out, 0, sizeof *out);
    if (!read || !resolve || !pointer(base) || base > UINT64_MAX - ROOT_POINTER - 8 ||
        !pointer(actor) || !handle_valid(handle)) return diagnostic_status(out, XCX_COOP_ID_DIAG_BAD_ARGUMENT);
    if (resolve(handle) != actor) return diagnostic_status(out, XCX_COOP_ID_DIAG_STALE_ACTOR);
    if (!read_field(read, base, ROOT_POINTER, &out->root, 8)) return diagnostic_status(out, XCX_COOP_ID_DIAG_ROOT_READ);
    if (!read_field(read, out->root, 0x88, &out->manager, 8) ||
        !read_field(read, out->manager, 0, &out->manager_vtable, 8)) return diagnostic_status(out, XCX_COOP_ID_DIAG_MANAGER_READ);
    if (out->manager_vtable != base + MANAGER_VTABLE) return diagnostic_status(out, XCX_COOP_ID_DIAG_MANAGER_TYPE);
    for (int i = 0; i < 2; ++i) {
        XcxCoopEnemyIdentityListDiagnostic *list = &out->lists[i];
        unsigned char header[40];
        out->current_list = (uint32_t)i;
        if (!read_field(read, out->manager, 8 + i * 8, &list->pointer, 8)) return diagnostic_status(out, XCX_COOP_ID_DIAG_LIST_READ);
        if (!list->pointer) continue;
        if (!read_field(read, list->pointer, 0, header, sizeof header)) return diagnostic_status(out, XCX_COOP_ID_DIAG_LIST_READ);
        list->vtable = u64(header); list->bank = u32(header + 8);
        list->source = u64(header + 0x10); list->records = u64(header + 0x18);
        list->capacity = u32(header + 0x20); list->count = u32(header + 0x24);
        if (list->vtable != base + LIST_VTABLE) return diagnostic_status(out, XCX_COOP_ID_DIAG_LIST_TYPE);
    }
    Context context;
    if (!context_read(base, read, &context)) return diagnostic_status(out, XCX_COOP_ID_DIAG_CONTEXT_GUARD);
    for (int list_index = 0; list_index < 2; ++list_index) {
        const List *list = &context.lists[list_index];
        for (uint32_t index = 0; index < list->count; ++index) {
            Record record;
            unsigned char header[0x60], membership[0x30];
            out->current_list = (uint32_t)list_index; out->current_index = index;
            out->current_record = list->records + (uint64_t)index * RECORD_STRIDE;
            out->current_vtable = out->current_sentinel = 0;
            out->current_key = out->current_bank = out->current_ordinal = out->current_members = 0;
            if (!read_field(read, out->current_record, 0, header, sizeof header)) return diagnostic_status(out, XCX_COOP_ID_DIAG_RECORD_GUARD);
            out->current_vtable = u64(header); out->current_key = u32(header + 8);
            out->current_bank = u32(header + 0x4c); out->current_ordinal = u32(header + 0x58);
            if (!read_field(read, out->current_record, 0x1e8, membership, sizeof membership)) return diagnostic_status(out, XCX_COOP_ID_DIAG_RECORD_GUARD);
            out->current_sentinel = u64(membership); out->current_members = u32(membership + 0x2c);
            if (!record_read(&context, list, index, read, &record)) return diagnostic_status(out, XCX_COOP_ID_DIAG_RECORD_GUARD);
            if (record.key != out->current_key || record.bank != out->current_bank || record.ordinal != out->current_ordinal ||
                record.members != out->current_members || record.sentinel != out->current_sentinel)
                return diagnostic_status(out, XCX_COOP_ID_DIAG_RECORD_GUARD);
            ++out->records_seen;
            if (!record.members) { ++out->empty_records; continue; }
            if (record.members == 1) ++out->single_records; else ++out->multi_records;
            if (record.members > 64 || record.members > XCX_COOP_ENEMY_RECORD_LIMIT - out->nodes_seen)
                return diagnostic_status(out, XCX_COOP_ID_DIAG_MEMBER_LIMIT);
            uint64_t ends[2];
            if (!read_field(read, record.sentinel, 0, ends, sizeof ends)) return diagnostic_status(out, XCX_COOP_ID_DIAG_RING_INVALID);
            uint64_t node = ends[0], previous = record.sentinel;
            for (uint32_t member = 0; member < record.members; ++member) {
                unsigned char bytes[20];
                if (node == record.sentinel || !read_field(read, node, 0, bytes, sizeof bytes) ||
                    u64(bytes + 8) != previous) return diagnostic_status(out, XCX_COOP_ID_DIAG_RING_INVALID);
                ++out->nodes_seen;
                if (u32(bytes + 16) == handle) {
                    ++out->target_matches;
                    out->matched_record = record.pointer; out->matched_key = record.key;
                    out->matched_bank = record.bank; out->matched_ordinal = record.ordinal;
                    out->matched_members = record.members;
                }
                previous = node; node = u64(bytes);
            }
            if (node != record.sentinel || previous != ends[1]) return diagnostic_status(out, XCX_COOP_ID_DIAG_RING_INVALID);
        }
    }
    if (!context_same(&context, read)) return diagnostic_status(out, XCX_COOP_ID_DIAG_CONTEXT_GUARD);
    if (resolve(handle) != actor) return diagnostic_status(out, XCX_COOP_ID_DIAG_STALE_ACTOR);
    if (!out->target_matches) return diagnostic_status(out, XCX_COOP_ID_DIAG_NO_TARGET);
    if (out->target_matches != 1) return diagnostic_status(out, XCX_COOP_ID_DIAG_DUPLICATE_ACTOR);
    if (out->matched_members != 1) return diagnostic_status(out, XCX_COOP_ID_DIAG_MULTI_MEMBER_TARGET);
    XcxCoopEnemyIdentity identity;
    return diagnostic_status(out, xcx_coop_enemy_identity_for_actor(base, handle, actor, read, resolve, &identity)
        ? XCX_COOP_ID_DIAG_VALID : XCX_COOP_ID_DIAG_KEY_GUARD);
}
