/* Original bounded read-only observer for native movement tags. */
#include "coop_locomotion_observe.h"
#include "host.h"
#include "platform/platform.h"

#include <stddef.h>
#include <string.h>

enum { TAG_RECORD_SIZE = 16 };

typedef struct Links {
    uint64_t component, child, records;
    uint32_t count;
    uint8_t ready;
} Links;

static int range_valid(uint64_t address, size_t size) {
    return address >= 0x10000 && address < RT_ADDRESS_LIMIT &&
           size <= RT_ADDRESS_LIMIT - address;
}

static int read_at(uint64_t address, void *out, size_t size) {
    return range_valid(address, size) && plat_mem_read(address, out, size);
}

static int links_read(uint64_t actor, uint64_t component, uint64_t child, Links *links) {
    if (!range_valid(actor, 0x200) || !range_valid(component, 0x28) ||
        !range_valid(child, 0x1ec)) return 0;
    return read_at(actor + 0x1f8, &links->component, 8) && links->component == component &&
           read_at(component + 0x20, &links->child, 8) && links->child == child &&
           read_at(child + 0x20, &links->ready, 1) &&
           read_at(child + 0x1e0, &links->records, 8) &&
           read_at(child + 0x1e8, &links->count, 4) &&
           links->count <= XCX_COOP_LOCOMOTION_TAG_COUNT;
}

int xcx_coop_locomotion_observe(uint64_t actor, uint64_t component, uint64_t child,
                               XcxCoopLocomotionObservation *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    Links before = {0}, after = {0};
    if (!links_read(actor, component, child, &before)) return 0;
    unsigned char records[XCX_COOP_LOCOMOTION_TAG_COUNT * TAG_RECORD_SIZE];
    if (before.count && !read_at(before.records, records, (size_t)before.count * TAG_RECORD_SIZE)) return 0;
    if (!links_read(actor, component, child, &after) ||
        before.records != after.records || before.count != after.count || before.ready != after.ready) return 0;

    XcxCoopLocomotionObservation result = {0};
    uint64_t seen[XCX_COOP_LOCOMOTION_TAG_WORDS] = {0};
    for (uint32_t i = 0; i < before.count; ++i) {
        const unsigned char *record = records + i * TAG_RECORD_SIZE;
        uint32_t tag;
        memcpy(&tag, record, sizeof tag);
        /* main+20abf0..20ac14 stores registry lookup failures (-1) too.
           Native main+20be90 skips every nonmatching ID, so these records do
           not invalidate the bounded observation of known tags. */
        if (tag >= XCX_COOP_LOCOMOTION_TAG_COUNT) {
            ++result.ignored_tag_count;
            if (tag > result.max_ignored_tag) result.max_ignored_tag = tag;
            continue;
        }
        uint64_t bit = UINT64_C(1) << (tag % 64);
        unsigned word = tag / 64;
        /* Native main+20be90 stops on the first matching record. */
        if (seen[word] & bit) continue;
        seen[word] |= bit;
        if (record[12] & 1) result.active_tags[word] |= bit;
    }
    result.record_count = before.count;
    result.ready = before.ready;
    *out = result;
    return 1;
}

int xcx_coop_locomotion_tag_active(const XcxCoopLocomotionObservation *observation, uint32_t tag) {
    return observation && tag < XCX_COOP_LOCOMOTION_TAG_COUNT &&
           ((observation->active_tags[tag / 64] >> (tag % 64)) & 1);
}
