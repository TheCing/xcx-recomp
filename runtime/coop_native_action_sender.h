/* V273: the original sender of the action pool, in place of the adapter's
   three drains (native_action_sender = original; passthrough only).

   What the original does (read in the image, 2026-11-23):
   - Producers queue records with 0x4568d0(pool, destination, mode, &header,
     payload) through three wrappers: 0x456b78 (to one station), 0x456bd8
     (to all, destination -2) and 0x456c40 (to all, mode 0). The header word
     is subtype (bits 0-7), length in 8-byte units (bits 8-15) and category
     (bits 16-18). The pool *(0x1dfc980) keeps, per destination, a ring of up
     to 256 packed batches (map at pool + 0x18, ring count + 0x800, head
     + 0x808; a batch: mode + 0x20, size + 0x24, bytes + 0x28).
   - The session controller's update 0x45fd50 reads the "mission running"
     byte controller + 0x10e9 (0x45fd98). Set: 0x45a70c (every network
     object's update) and 0x457900(pool), the publisher. Clear: 0x4579b0(pool),
     which hands every batch to the cleanup 0x457240: discarded.
   - 0x457900 walks the pool's destinations and calls 0x456e50(pool,
     destination) for each. 0x456e50 takes ONE batch from that ring and hands
     its bytes, whole, to the reliable append 0x45d694(controller, station,
     mode, bytes, size): for destination -2 once per station of the session
     list (0x45e8d0) except this game, else once for the destination. An
     append that answers 6 (no room) puts the batch back at the head of the
     ring, for -2 as a batch for that one station. Nothing is selected,
     split or reordered.
   - The receiver hands every record to the handler of its category:
     category 2 (0x44139c, subtypes 2 to 0x17: events, targets, counters,
     damage, reservations and the rest of battle) looks the record's actor
     up by its network id (0x1f57d0) and does nothing when there is none
     (0x441408 and the same test in every case); category 1 (0x44266c,
     subtypes 7 to 0x29) is the mission's session state: subtype 7 writes a
     game flag (0xc94a0), 0xd sets the time, 0x27/0x28 the weather, and
     thirty more.

   What the adapter did until V272: with the byte clear the original
   discards, so three drains (coop_native_action_drain.c,
   coop_native_combat_drain.c, coop_native_enemy_damage_drain.c) took each
   batch first, selected the records of the actors and kinds our decoders
   know, re-framed them one actor per message and consumed the batch. Every
   record outside that selection was lost: the affinity boss's battle start
   three times in three different ways (V262, V265, V271), and all records
   of the subtypes 8, 0xb, 0xf and 0x14 always.

   What this module does:
   - At the entry of the discard 0x4579b0, while the session is announced,
     it calls the original publisher 0x457900 with the same pool and skips
     the discard. The three drains do not run. The mission byte stays clear,
     so 0x45a70c does not run either (the adapter still drives the objects'
     updates itself, unchanged).
   - Category 1 records are not queued (entry of 0x4568d0): they are the
     mission's session state, among them a remote game-flag write, and the
     players of this mode keep independent flags, quests and saves (user
     directive 2026-11-23). They were never sent before either; clock and
     weather keep coming from coop_native_environment.c.
   - Read-only: the guest's own damage records name the host enemy it
     attacks; the copy's slot completes its battle relationship as the combat
     drain used to request (xcx_native_enemy_receive_engage). */
#ifndef XCX_COOP_NATIVE_ACTION_SENDER_H
#define XCX_COOP_NATIVE_ACTION_SENDER_H
#include "cpu.h"
#include <stdint.h>
#include <string.h>
#include <stddef.h>

/* Pure: the header word of a pool record. */
static inline unsigned xcx_native_pool_record_category(uint32_t header) { return (header >> 16) & 7u; }
static inline unsigned xcx_native_pool_record_subtype(uint32_t header) { return header & 255u; }
static inline size_t xcx_native_pool_record_bytes(uint32_t header) { return 8u + ((header >> 8) & 255u) * 8u; }
/* Pure: 1 when a record is the mission's session state (category 1), which
   this mode does not queue. Battle records (category 2) and every other
   category are the original's to send. */
static inline int xcx_native_action_sender_session_state(uint32_t header) { return xcx_native_pool_record_category(header) == 1; }

/* Pure: the target and source of a damage record (0x20506: target id, source
   id lead the body); 0 for any other record. */
static inline int xcx_native_pool_damage(uint32_t header, const unsigned char *body, size_t bytes, uint64_t *target, uint64_t *source) {
    if (header != 0x20506 || !body || bytes < 16) return 0;
    memcpy(target, body, 8); memcpy(source, body + 8, 8); return 1;
}
/* Pure: 1 when a damage record is the guest's own hit on a host enemy (ids of
   namespace 2 hit one of namespace 1). */
static inline int xcx_native_pool_guest_hit(uint64_t target, uint64_t source) { return (target >> 48) == 1 && (source >> 48) == 2; }
/* Pure, read-only walk of one packed batch ({u32 size, u32 0, u64 4} then
   records). Calls each(header, body, body bytes, context) for every record
   and returns their number; -1 when the bytes are not a batch. Never writes. */
static inline int xcx_native_pool_batch_walk(const void *bytes, size_t size,
    void (*each)(uint32_t, const unsigned char *, size_t, void *), void *context) {
    const unsigned char *p = bytes; uint32_t total, zero; uint64_t four; size_t off = 16; int n = 0;
    if (!bytes || size < 16) return -1;
    memcpy(&total, p, 4); memcpy(&zero, p + 4, 4); memcpy(&four, p + 8, 8);
    if (total != size || zero || four != 4) return -1;
    while (off < size) {
        uint32_t h; size_t len;
        if (size - off < 8) return -1;
        memcpy(&h, p + off, 4); len = xcx_native_pool_record_bytes(h);
        if (len > size - off) return -1;
        if (each) each(h, p + off + 8, len - 8, context);
        n++; off += len;
    }
    return n;
}

/* 1 when native_action_sender = original and the admission is passthrough. */
int xcx_native_action_sender_original(void);
/* From the session tick: whether the session is announced and not closing. */
void xcx_native_action_sender_live(int live, unsigned role);
/* Hook, entry of 0x4579b0 (the original's discard of the pool). */
int xcx_native_action_sender_discard(Cpu *c);
/* Hook, entry of 0x4568d0 (a record is queued). */
int xcx_native_action_sender_queue(Cpu *c);
#endif
