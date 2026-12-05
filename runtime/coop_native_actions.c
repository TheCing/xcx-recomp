/* Original native event adapter. No networking or game-data modifications. */
#include "coop_native_actions.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"

#include <string.h>

#define PARTY (MOD_MAIN_BASE + UINT64_C(0x1df58d0))
#define CONTROL_VTABLE (MOD_MAIN_BASE + UINT64_C(0x1c300f8))
#define MOVEMENT_VTABLE (MOD_MAIN_BASE + UINT64_C(0x1c2e6b0))
#define CHILD_VTABLE (MOD_MAIN_BASE + UINT64_C(0x1c34c18))
#define JUMP_ELIGIBILITY (MOD_MAIN_BASE + UINT64_C(0x20399c))
#define ACTOR_EVENT (MOD_MAIN_BASE + UINT64_C(0x1f0650))
#define JUMP_OPTION (MOD_MAIN_BASE + UINT64_C(0x1dc1408))

static int read_at(uint64_t address, void *out, size_t size) {
    return address >= 0x10000 && address < RT_ADDRESS_LIMIT &&
           size <= RT_ADDRESS_LIMIT - address && plat_mem_read(address, out, size);
}
static uint32_t u32(const unsigned char *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t u64(const unsigned char *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static int readable(uint64_t address, uint64_t size) {
    return address >= 0x10000 && address < RT_ADDRESS_LIMIT &&
           size <= RT_ADDRESS_LIMIT - address && plat_mem_readable(address, size);
}

typedef struct NativeObjects {
    uint64_t action_data, state_machine, tag_records, shared_context, shared_state;
    uint32_t tag_count, action_index;
} NativeObjects;

/* The original eligibility helper dereferences control+12b8. Its index helper
   accepts -1 or one of32 entries;24de78 otherwise indexes without a bound.
   These guards cover directly traced prerequisites, not the entire native
   state-machine/event object graph or an atomic lifetime lock. */
static int native_objects(uint64_t actor, uint64_t context, uint64_t child, NativeObjects *o) {
    memset(o, 0, sizeof *o);
    if (!read_at(context + 0x12b8, &o->action_data, 8) ||
        !readable(o->action_data, 0x5130) ||
        !read_at(o->action_data + 0x512c, &o->action_index, 4) ||
        (o->action_index != UINT32_MAX && o->action_index > 31) ||
        !read_at(child + 0x18, &o->state_machine, 8) || !readable(o->state_machine, 0x1c50) ||
        !read_at(child + 0x1e0, &o->tag_records, 8) || !read_at(child + 0x1e8, &o->tag_count, 4) ||
        !o->tag_count || o->tag_count > 308 || !readable(o->tag_records, (uint64_t)o->tag_count * 16) ||
        !read_at(actor + 0x1d0, &o->shared_context, 8)) return 0;
    if (o->shared_context && (!readable(o->shared_context, 0x18) ||
        !read_at(o->shared_context + 8, &o->shared_state, 8))) return 0;
    return 1;
}

/* Validate native intrusive FIFO and free-index partition, including the dummy
   index zero. Maximum capacities are 128 (control) and 100 (movement). No walk
   can exceed the checked queued count. This helper never edits either queue. */
static int queue_valid(const unsigned char *q, unsigned capacity, unsigned stride,
                       unsigned index_offset, unsigned free_offset,
                       unsigned free_count_offset, unsigned count_offset,
                       int require_empty) {
    uint32_t free_count = u32(q + free_count_offset), count = u32(q + count_offset);
    if (!free_count || free_count > capacity || count >= capacity ||
        free_count + count != capacity || (require_empty && count)) return 0;
    if (q[index_offset] || q[free_offset]) return 0;
    unsigned char seen[129] = {0};
    unsigned current = q[index_offset + 1], previous = 0;
    for (unsigned n = 0; n < count; ++n) {
        if (!current || current > capacity || seen[current]) return 0;
        seen[current] = 1;
        const unsigned char *node = q + current * stride;
        if (node[index_offset] != current || node[index_offset + 2] != previous) return 0;
        previous = current;
        current = node[index_offset + 1];
    }
    if (current || q[index_offset + 2] != previous) return 0;
    for (unsigned n = 1; n <= free_count; ++n) {
        unsigned index = q[free_offset + n];
        if (!index || index > capacity || seen[index]) return 0;
        seen[index] = 1;
    }
    return 1;
}

static int binding_valid(uint64_t update_actor, const XcxCoopNativeActionBinding *b,
                         XcxCoopNativeActionResolve resolve, uint64_t *context) {
    unsigned char party[0x34], actor[0x290], component[0x28], child[0x21], control[0x18];
    if (!b->actor || update_actor != b->actor || b->actor == b->master ||
        !b->master || !b->master_handle || !b->follower_handle ||
        b->master_handle == b->follower_handle ||
        !read_at(PARTY, party, sizeof party) ||
        u32(party + 0xc) != b->master_handle || u32(party + 0x20) != b->follower_handle ||
        party[0x16] != 1 || party[0x2a] != 1 || !party[0x15] || party[0x29] ||
        resolve(b->master_handle) != b->master || resolve(b->follower_handle) != b->actor ||
        !read_at(b->actor, actor, sizeof actor) || actor[0xb4] != 2 ||
        u32(actor + 0x130) != b->follower_handle ||
        (u32(actor + 0xd0) & ((1u << 6) | (1u << 16))) ||
        u64(actor + 0x1f8) != b->component || !u64(actor + 0x1f0) ||
        !read_at(b->component, component, sizeof component) ||
        u64(component) != MOVEMENT_VTABLE || u32(component + 8) != b->follower_handle ||
        u64(component + 0x10) != b->actor || u64(component + 0x20) != b->child ||
        !read_at(b->child, child, sizeof child) || u64(child) != CHILD_VTABLE || !child[0x20]) return 0;
    *context = u64(actor + 0x1e0);
    if (!read_at(*context, control, sizeof control) || u64(control) != CONTROL_VTABLE ||
        u32(control + 8) != b->follower_handle || u64(control + 0x10) != b->actor) return 0;
    /* Re-read the slot/handle route after all object reads. */
    unsigned char again[0x34];
    return read_at(PARTY, again, sizeof again) && !memcmp(party, again, sizeof party) &&
           resolve(b->master_handle) == b->master && resolve(b->follower_handle) == b->actor;
}

static int queues_valid(uint64_t context, uint64_t child) {
    unsigned char control[0x10e4 - 0x38], movement[0x216c - 0xfa0];
    return read_at(context + 0x38, control, sizeof control) &&
           queue_valid(control, 128, 32, 24, 0x1058 - 0x38,
                       0x10dc - 0x38, 0x10e0 - 0x38, 1) &&
           read_at(child + 0xfa0, movement, sizeof movement) &&
           queue_valid(movement, 100, 44, 40, 0x20fc - 0xfa0,
                       0x2164 - 0xfa0, 0x2168 - 0xfa0, 0);
}

/* Same null/boolean semantics as native349d30; no global callback is called. */
static int jump_payload(uint64_t *payload) {
    uint64_t option;
    uint8_t flag = 0;
    if (!read_at(JUMP_OPTION, &option, sizeof option) ||
        (option && (option > RT_ADDRESS_LIMIT - 14 || !read_at(option + 13, &flag, 1)))) return 0;
    *payload = flag != 0;
    return 1;
}

int xcx_coop_native_action_apply(int enabled, XcxCoopNativeActions *state, Cpu *cpu,
    uint64_t update_actor, const XcxCoopNativeActionBinding *binding,
    XcxCoopNativeActionResolve resolve, uint64_t edge_id,
    enum XcxCoopNativeActionEdge edge) {
    if (!enabled) return XCX_COOP_ACTION_DISABLED;
    if (!state || !cpu || !binding || !resolve || !edge_id ||
        (edge != XCX_COOP_JUMP_START && edge != XCX_COOP_JUMP_END)) return XCX_COOP_ACTION_INVALID;
    if (edge_id <= state->last_edge_id) return XCX_COOP_ACTION_DUPLICATE;
    state->last_edge_id = edge_id;
    uint64_t context, again, payload = 0;
    NativeObjects objects, after;
    if (!binding_valid(update_actor, binding, resolve, &context)) return XCX_COOP_ACTION_BINDING;
    if (!native_objects(binding->actor, context, binding->child, &objects)) return XCX_COOP_ACTION_BINDING;
    if (!queues_valid(context, binding->child)) return XCX_COOP_ACTION_QUEUE;
    if (!rt_dispatch_lookup(ACTOR_EVENT) ||
        (edge == XCX_COOP_JUMP_START && !rt_dispatch_lookup(JUMP_ELIGIBILITY))) return XCX_COOP_ACTION_DISPATCH;
    if (edge == XCX_COOP_JUMP_START) {
        Cpu saved = *cpu;
        uint64_t allowed = rt_call(cpu, JUMP_ELIGIBILITY, 1, binding->actor);
        *cpu = saved;
        rt_fpcr_sync(cpu);
        if (!(allowed & 1)) return XCX_COOP_ACTION_INELIGIBLE;
        if (!jump_payload(&payload)) return XCX_COOP_ACTION_PAYLOAD;
    }
    if (!binding_valid(update_actor, binding, resolve, &again) || again != context)
        return XCX_COOP_ACTION_BINDING;
    if (!native_objects(binding->actor, context, binding->child, &after) ||
        memcmp(&objects, &after, sizeof objects)) return XCX_COOP_ACTION_BINDING;
    if (!queues_valid(context, binding->child)) return XCX_COOP_ACTION_QUEUE;
    Cpu saved = *cpu;
    rt_call(cpu, ACTOR_EVENT, 3, binding->actor,
            (uint64_t)(edge == XCX_COOP_JUMP_START ? 0x10 : 0x11), payload);
    *cpu = saved;
    rt_fpcr_sync(cpu);
    return XCX_COOP_ACTION_CALLED;
}
