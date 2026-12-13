// Host check of runtime/coop_wire.c (the co-op datagram): the header's bytes and what is refused, splitting a message
// at a datagram budget, and joining parts that arrive in order, reversed, twice, mixed with another sender's message
// or not at all; what a sender's sequence is after a split that stopped; and that what is left of an old message is
// never completed by a newer one. Run by tests/coop_wire_test.py. No game files.
#include <stdio.h>
#include <string.h>

#include "../runtime/coop_wire.c"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

// The datagrams of one split, as emitted.
enum { KEPT = COOP_WIRE_PARTS_MAX };
static struct { uint8_t bytes[COOP_WIRE_HEADER + COOP_WIRE_MESSAGE_MAX]; size_t size; } sent[KEPT];
static int sent_n, stop_at = -1;   // stop_at: emit refuses its datagram number stop_at (from 0)
static int keep(void *context, const uint8_t *datagram, size_t size) {
    (void)context;
    if (sent_n == stop_at) return 0;
    if (sent_n < KEPT) memcpy(sent[sent_n].bytes, datagram, size), sent[sent_n].size = size;
    sent_n++;
    return 1;
}

static uint8_t text[COOP_WIRE_MESSAGE_MAX + 1];
static uint32_t first = 100, next;   // the sequence a split starts at, and what it reported as the next free one
static CoopWireHeader carrier(uint16_t split_id) {
    return (CoopWireHeader){.version = COOP_WIRE_VERSION, .kind = COOP_WIRE_CARRIER, .src = 2, .dst = 3,
                            .generation = 0xbeef, .sequence = first, .split_id = split_id, .parts = 1};
}
// Part `part` of `parts` of a message that starts at `first`, as a sender numbers it.
static CoopWireHeader part_of(uint16_t split_id, int parts, int part) {
    CoopWireHeader h = carrier(split_id);
    h.parts = (uint8_t)parts, h.part = (uint8_t)part, h.sequence = first + (uint32_t)part;
    return h;
}
static unsigned split(uint16_t split_id, size_t size, size_t budget) {
    CoopWireHeader h = carrier(split_id);
    sent_n = 0, next = 0xdeadbeef;
    return coop_wire_split(&h, text, size, budget, keep, NULL, &next);
}
// Hands datagram i of the last split to the joiner.
static int give(CoopWireJoin *j, int i, const uint8_t **message, size_t *size) {
    CoopWireHeader h;
    const uint8_t *payload;
    size_t n;
    if (!coop_wire_get(sent[i].bytes, sent[i].size, &h, &payload, &n)) return -2;
    return coop_wire_join(j, &h, payload, n, message, size);
}

static CoopWireJoin join, other;

int main(void) {
    for (size_t i = 0; i < sizeof text; i++) text[i] = (uint8_t)(i * 7 + i / 251);
    const uint8_t *message;
    size_t size;

    // The header's bytes: little-endian, in the documented places.
    CoopWireHeader h = {.version = COOP_WIRE_VERSION, .kind = COOP_WIRE_STATE, .flags = 0x5, .src = 0x11, .dst = 0x22,
                        .generation = 0x3344, .sequence = 0x55667788, .split_id = 0x99aa, .part = 2, .parts = 3};
    uint8_t bytes[COOP_WIRE_HEADER + 4] = {0};
    static const uint8_t want[COOP_WIRE_HEADER] = {COOP_WIRE_VERSION, 0, COOP_WIRE_STATE, 0x5, 0x11, 0x22, 0x44, 0x33,
                                                   0x88, 0x77, 0x66, 0x55, 0xaa, 0x99, 2, 3};
    CHECK(coop_wire_put(&h, bytes) && !memcmp(bytes, want, sizeof want));

    // Every field comes back, and the payload is what follows the header.
    CoopWireHeader back;
    const uint8_t *payload;
    size_t n;
    memcpy(bytes + COOP_WIRE_HEADER, "abcd", 4);
    CHECK(coop_wire_get(bytes, sizeof bytes, &back, &payload, &n) && n == 4 && payload == bytes + COOP_WIRE_HEADER);
    CHECK(back.version == h.version && back.kind == h.kind && back.flags == h.flags && back.src == h.src &&
          back.dst == h.dst && back.generation == h.generation && back.sequence == h.sequence &&
          back.split_id == h.split_id && back.part == h.part && back.parts == h.parts);
    CHECK(coop_wire_get(bytes, COOP_WIRE_HEADER, &back, &payload, &n) && n == 0);   // a header alone is a datagram

    // Each kind is accepted, the values around them are not.
    for (int kind = 0; kind < 256; kind++) {
        CoopWireHeader k = h;
        k.kind = (uint8_t)kind;
        CHECK(coop_wire_put(&k, bytes) == (kind >= COOP_WIRE_CONTROL && kind <= COOP_WIRE_LINK));
    }

    // Refused when written: another version, high flag bits, no parts, too many parts, a part past the last.
    // out stays as it was.
    struct { int field, value; } bad[] = {{0, COOP_WIRE_VERSION + 1}, {0, 0}, {1, 0x10}, {1, 0x80}, {2, 0},
                                          {2, COOP_WIRE_PARTS_MAX + 1}, {3, 3}, {3, 255}};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        CoopWireHeader b = h;
        if (bad[i].field == 0) b.version = (uint16_t)bad[i].value;
        if (bad[i].field == 1) b.flags = (uint8_t)bad[i].value;
        if (bad[i].field == 2) b.parts = (uint8_t)bad[i].value, b.part = 0;
        if (bad[i].field == 3) b.part = (uint8_t)bad[i].value;
        uint8_t out[COOP_WIRE_HEADER];
        memset(out, 0xcc, sizeof out);
        CHECK(!coop_wire_put(&b, out) && out[0] == 0xcc && out[15] == 0xcc);
    }

    // Refused when read: the same headers arriving from someone else, and a datagram shorter than a header. Nothing
    // is written.
    static const struct { int at; uint8_t value; } wrong[] = {{0, COOP_WIRE_VERSION + 1}, {1, 1}, {2, 0}, {2, 5},
                                                              {3, 0x10}, {15, 0}, {15, COOP_WIRE_PARTS_MAX + 1}, {14, 3}};
    for (unsigned i = 0; i < sizeof wrong / sizeof *wrong; i++) {
        uint8_t in[COOP_WIRE_HEADER];
        memcpy(in, want, sizeof in);
        in[wrong[i].at] = wrong[i].value;
        memset(&back, 0xee, sizeof back), payload = NULL, n = 77;
        CHECK(!coop_wire_get(in, sizeof in, &back, &payload, &n) && back.kind == 0xee && !payload && n == 77);
    }
    for (size_t shorter = 0; shorter < COOP_WIRE_HEADER; shorter++)
        CHECK(!coop_wire_get(want, shorter, &back, &payload, &n));

    // A message that fits goes as one datagram, part 0 of 1, with the caller's sequence. So does an empty one.
    CHECK(split(1, 1184, 1200) == 1 && sent_n == 1 && sent[0].size == 1200);
    CHECK(coop_wire_get(sent[0].bytes, sent[0].size, &back, &payload, &n) && back.part == 0 && back.parts == 1 &&
          back.sequence == 100 && back.split_id == 1 && back.kind == COOP_WIRE_CARRIER && back.src == 2 &&
          back.dst == 3 && back.generation == 0xbeef && n == 1184 && !memcmp(payload, text, n));
    CHECK(give(&join, 0, &message, &size) == 1 && size == 1184 && message == sent[0].bytes + COOP_WIRE_HEADER);
    CHECK(split(2, 0, 1200) == 1 && sent[0].size == COOP_WIRE_HEADER && give(&join, 0, &message, &size) == 1 && !size);

    // One byte more than fits: two datagrams, the first no longer than the budget, the last no longer than the first,
    // sequence counting up from the caller's.
    CHECK(split(3, 1185, 1200) == 2 && sent_n == 2 && sent[0].size <= 1200 && sent[1].size <= sent[0].size);
    for (int i = 0; i < 2; i++)
        CHECK(coop_wire_get(sent[i].bytes, sent[i].size, &back, &payload, &n) && back.part == i && back.parts == 2 &&
              back.sequence == 100u + (unsigned)i && back.split_id == 3);
    CHECK(give(&join, 0, &message, &size) == 0 && give(&join, 1, &message, &size) == 1 && size == 1185 &&
          !memcmp(message, text, size));

    // The game's full packet (1,400 bytes) at budgets from tight to roomy, and the longest message at the smallest
    // budget that still holds it: parts in order, reversed, and with every part given twice.
    static const struct { size_t size, budget; unsigned parts; } cases[] = {
        {1400, 1200, 2}, {1400, 1416, 1}, {1400, 716, 2}, {1400, 715, 3}, {1400, 104, 16}, {4096, 272, 16},
        {4096, 1200, 4}, {16, 17, 16}, {3, 17, 3}};
    for (unsigned c = 0; c < sizeof cases / sizeof *cases; c++) {
        unsigned parts = split((uint16_t)(10 + c), cases[c].size, cases[c].budget);
        CHECK(parts == cases[c].parts && sent_n == (int)parts);
        for (unsigned i = 0; i < parts; i++) CHECK(sent[i].size <= cases[c].budget);
        for (int order = 0; order < 3 && parts > 1; order++) {
            int got = 0;
            for (unsigned i = 0; i < parts; i++) {
                int at = order == 1 ? (int)(parts - 1 - i) : (int)i;
                got = give(&join, at, &message, &size);
                CHECK(got == (i + 1 == parts));
                if (order == 2 && i + 1 < parts) CHECK(give(&join, at, &message, &size) == 0);   // a part given twice
            }
            CHECK(got == 1 && size == cases[c].size && !memcmp(message, text, size));
        }
    }

    // The last part first, then the middle, then the first: the same message.
    CHECK(split(40, 3000, 1016) == 3);
    CHECK(give(&join, 2, &message, &size) == 0 && give(&join, 1, &message, &size) == 0 &&
          give(&join, 0, &message, &size) == 1 && size == 3000 && !memcmp(message, text, size));

    // Refused whole, with nothing emitted: longer than the longest message, a budget with no room for payload, more
    // parts than allowed, a header the codec refuses.
    CHECK(split(50, COOP_WIRE_MESSAGE_MAX + 1, 1200) == 0 && sent_n == 0);
    CHECK(split(50, 100, COOP_WIRE_HEADER) == 0 && split(50, 100, 0) == 0 && sent_n == 0);
    CHECK(split(50, 16, 16 + 1) == 16 && split(50, 17, 16 + 1) == 0 && sent_n == 0);
    h = carrier(50), h.kind = 9, sent_n = 0;
    CHECK(coop_wire_split(&h, text, 2000, 1200, keep, NULL, &next) == 0 && sent_n == 0 && next == 100);
    CHECK(coop_wire_split(&h, text, 2000, 1200, keep, NULL, NULL) == 0);   // the next sequence may go unasked

    // The sender's next free sequence. Refused whole: the one it started with. All parts out: one past the last.
    CHECK(split(50, COOP_WIRE_MESSAGE_MAX + 1, 1200) == 0 && next == 100);
    CHECK(split(50, 1000, 1200) == 1 && next == 101 && split(50, 3000, 1016) == 3 && next == 103);
    // A transport that stops taking datagrams, at the first part, in the middle and at the last: the split says 0,
    // and the sequence of the datagram it refused counts as spent, since part of it may have left.
    for (stop_at = 0; stop_at < 3; stop_at++)
        CHECK(split(51, 3000, 1016) == 0 && sent_n == stop_at && next == 101 + (uint32_t)stop_at);
    // A sender that goes on from there never uses a sequence twice: the parts that left before the stop, then the
    // next message's.
    stop_at = 1;
    CHECK(split(52, 3000, 1016) == 0 && sent_n == 1 && next == 102);
    CoopWireHeader out0;
    CHECK(coop_wire_get(sent[0].bytes, sent[0].size, &out0, &payload, &n) && out0.sequence == 100);
    stop_at = -1, first = next;
    CHECK(split(53, 3000, 1016) == 3 && next == 105);
    for (int i = 0; i < 3; i++)
        CHECK(coop_wire_get(sent[i].bytes, sent[i].size, &back, &payload, &n) && back.sequence == 102u + (unsigned)i);
    // And the receiver, which got part 0 of the stopped message, joins the next one whole.
    memset(&join, 0, sizeof join);
    h = part_of(52, 3, 0), h.sequence = 100;
    CHECK(coop_wire_join(&join, &h, text, 1000, &message, &size) == 0);
    for (int i = 0; i < 3; i++) CHECK(give(&join, i, &message, &size) == (i == 2));
    CHECK(size == 3000 && !memcmp(message, text, size));
    first = 100;

    // A lost part: the message never arrives, and the next message is not disturbed by what is left of it.
    CHECK(split(60, 3000, 1016) == 3 && give(&join, 0, &message, &size) == 0 && give(&join, 2, &message, &size) == 0);
    CHECK(split(61, 2000, 1016) == 2 && give(&join, 0, &message, &size) == 0 &&
          give(&join, 1, &message, &size) == 1 && size == 2000 && !memcmp(message, text, size));

    // More unfinished messages than slots: the oldest gives way, the newer ones still complete.
    memset(&join, 0, sizeof join);
    for (int m = 0; m <= COOP_WIRE_JOIN_SLOTS; m++)
        CHECK(split((uint16_t)(70 + m), 2000 + (size_t)m, 1216) == 2 && give(&join, 0, &message, &size) == 0);
    for (int m = COOP_WIRE_JOIN_SLOTS; m >= 0; m--) {
        CHECK(split((uint16_t)(70 + m), 2000 + (size_t)m, 1216) == 2);
        int got = give(&join, 1, &message, &size);
        if (m == 0) CHECK(got == 0);   // its first part was the one replaced
        else CHECK(got == 1 && size == 2000 + (size_t)m && !memcmp(message, text, size));
    }

    // Two senders use the same split id at once. Each has its own joiner, so neither sees the other's parts.
    memset(&join, 0, sizeof join);
    CHECK(split(80, 2000, 1016) == 2 && give(&join, 0, &message, &size) == 0);
    for (size_t i = 0; i < sizeof text; i++) text[i] ^= 0xff;
    CHECK(split(80, 2000, 1016) == 2 && give(&other, 0, &message, &size) == 0 &&
          give(&other, 1, &message, &size) == 1 && size == 2000 && !memcmp(message, text, size));
    for (size_t i = 0; i < sizeof text; i++) text[i] ^= 0xff;
    CHECK(split(80, 2000, 1016) == 2 && give(&join, 1, &message, &size) == 1 && !memcmp(message, text, size));

    // The same split id under another generation, kind or part count is another message.
    memset(&join, 0, sizeof join);
    CHECK(split(90, 2000, 1016) == 2 && give(&join, 0, &message, &size) == 0);
    h = part_of(90, 2, 1), h.generation++;
    CHECK(coop_wire_join(&join, &h, text, 1000, &message, &size) == 0);
    h = part_of(90, 2, 1), h.kind = COOP_WIRE_LINK;
    CHECK(coop_wire_join(&join, &h, text, 1000, &message, &size) == 0);
    h = part_of(90, 3, 1);
    CHECK(coop_wire_join(&join, &h, text, 1000, &message, &size) == 0);
    CHECK(give(&join, 1, &message, &size) == 1 && size == 2000 && !memcmp(message, text, size));

    // Parts a sender of this code never makes are refused, and the message they claimed to belong to is dropped:
    // an empty part, two sizes among the parts in front of the last, a last part longer than the others (arriving
    // after them or before), and parts that add up past the longest message.
    memset(&join, 0, sizeof join);
    h = part_of(100, 3, 0);
    CHECK(coop_wire_join(&join, &h, text, 0, &message, &size) == -1);
    CHECK(coop_wire_join(&join, &h, text, 500, &message, &size) == 0);
    h = part_of(100, 3, 1);
    CHECK(coop_wire_join(&join, &h, text, 499, &message, &size) == -1);
    h = part_of(100, 3, 0);
    CHECK(coop_wire_join(&join, &h, text, 500, &message, &size) == 0);   // dropped: this begins it again
    h = part_of(100, 3, 2);
    CHECK(coop_wire_join(&join, &h, text, 501, &message, &size) == -1);
    h = part_of(101, 2, 1);
    CHECK(coop_wire_join(&join, &h, text, 600, &message, &size) == 0);
    h = part_of(101, 2, 0);
    CHECK(coop_wire_join(&join, &h, text, 599, &message, &size) == -1);
    h = part_of(102, 16, 0);
    CHECK(coop_wire_join(&join, &h, text, 300, &message, &size) == -1);   // fifteen parts of 300 are already too long
    h = part_of(103, 16, 15);
    CHECK(coop_wire_join(&join, &h, text, 257, &message, &size) == -1);   // sixteen parts of at least 257 as well
    h = part_of(104, 2, 0);
    CHECK(coop_wire_join(&join, &h, text, COOP_WIRE_MESSAGE_MAX + 1, &message, &size) == -1);

    // A message in one datagram obeys the same limit as a joined one: the longest is delivered, one byte more is
    // refused, so nothing longer than COOP_WIRE_MESSAGE_MAX ever comes out of a joiner. (coop_wire_get reads such a
    // datagram: it parses, it doesn't judge sizes.)
    static uint8_t big[COOP_WIRE_HEADER + COOP_WIRE_MESSAGE_MAX + 1];
    h = carrier(107);
    CHECK(coop_wire_put(&h, big) && coop_wire_get(big, sizeof big, &back, &payload, &n) &&
          n == COOP_WIRE_MESSAGE_MAX + 1);
    message = NULL, size = 77;
    CHECK(coop_wire_join(&join, &back, payload, n, &message, &size) == -1 && !message && size == 77);
    CHECK(coop_wire_join(&join, &back, payload, n - 1, &message, &size) == 1 && size == COOP_WIRE_MESSAGE_MAX);

    // The split id comes round again. An old message is left unfinished (its last part was lost); 65,536 messages
    // later another one has the same split id, kind, generation and part count. Its parts must never complete the
    // old one. Here the new one's last part arrives first, which is the part the old one is missing.
    memset(&join, 0, sizeof join);
    CHECK(split(7, 3000, 1016) == 3 && give(&join, 0, &message, &size) == 0 && give(&join, 1, &message, &size) == 0);
    for (size_t i = 0; i < sizeof text; i++) text[i] ^= 0xff;   // the newer message says something else
    first = 100 + 200;   // near enough that the old parts are still kept: only the sequences tell the two apart
    CHECK(split(7, 3000, 1016) == 3 && give(&join, 2, &message, &size) == 0);
    CHECK(give(&join, 0, &message, &size) == 0 && give(&join, 1, &message, &size) == 1 && size == 3000 &&
          !memcmp(message, text, size));
    // The old message's own last part, arriving late, still completes the old message and nothing else.
    for (size_t i = 0; i < sizeof text; i++) text[i] ^= 0xff;
    first = 100;
    CHECK(split(7, 3000, 1016) == 3 && give(&join, 2, &message, &size) == 1 && size == 3000 &&
          !memcmp(message, text, size));

    // What is left of a message is dropped once the sender is COOP_WIRE_STALE datagrams on, whatever kind of
    // datagram shows that: one short of it the late part still completes the message, at it the parts are gone and
    // the late part begins a message that never completes.
    for (int past = 0; past < 2; past++) {
        memset(&join, 0, sizeof join);
        first = 100;
        CHECK(split(8, 3000, 1016) == 3 && give(&join, 0, &message, &size) == 0 && give(&join, 1, &message, &size) == 0);
        h = carrier(9), h.sequence = 100 + COOP_WIRE_STALE - 1 + (uint32_t)past;
        CHECK(coop_wire_join(&join, &h, text, 10, &message, &size) == 1);   // a message in one datagram, delivered
        CHECK(give(&join, 2, &message, &size) == !past);
        CHECK(join.slot[0].used + join.slot[1].used + join.slot[2].used + join.slot[3].used == past);
    }
    // The same when the sequence is that far the other way (a sender that began to count again).
    memset(&join, 0, sizeof join);
    first = 5000;
    CHECK(split(8, 3000, 1016) == 3 && give(&join, 0, &message, &size) == 0);
    h = carrier(9), h.sequence = 5000 - COOP_WIRE_STALE;
    CHECK(coop_wire_join(&join, &h, text, 10, &message, &size) == 1 && !join.slot[0].used);
    // Across the end of the sequence's range a message still joins: part 0 at the last number, the rest after 0.
    memset(&join, 0, sizeof join);
    first = 0xffffffff;
    CHECK(split(9, 3000, 1016) == 3 && next == 2);
    for (int i = 0; i < 3; i++) CHECK(give(&join, 2 - i, &message, &size) == (i == 2));
    CHECK(size == 3000 && !memcmp(message, text, size));
    // A refused part of a new message, with every slot busy, costs no other message its slot.
    memset(&join, 0, sizeof join);
    first = 100;
    for (int m = 0; m < COOP_WIRE_JOIN_SLOTS; m++)
        CHECK(split((uint16_t)(110 + m), 2000, 1216) == 2 && give(&join, 0, &message, &size) == 0);
    h = part_of(120, 2, 0);
    CHECK(coop_wire_join(&join, &h, text, 0, &message, &size) == -1);
    h = part_of(121, 16, 15);
    CHECK(coop_wire_join(&join, &h, text, 257, &message, &size) == -1);
    for (int m = 0; m < COOP_WIRE_JOIN_SLOTS; m++)
        CHECK(split((uint16_t)(110 + m), 2000, 1216) == 2 && give(&join, 1, &message, &size) == 1 && size == 2000);
    // A part that arrives again with another size is a repeat like any other: its message stays and completes.
    CHECK(split(130, 2000, 1216) == 2 && give(&join, 0, &message, &size) == 0);
    h = part_of(130, 2, 0);
    CHECK(coop_wire_join(&join, &h, text, 7, &message, &size) == 0);
    CHECK(coop_wire_join(&join, &h, text, 0, &message, &size) == 0);
    CHECK(give(&join, 1, &message, &size) == 1 && size == 2000 && !memcmp(message, text, size));
    // The joiner is no replay filter: a delivered message's parts, arriving again, are that message again, and a
    // message in one datagram is delivered as often as it arrives.
    CHECK(give(&join, 0, &message, &size) == 0 && give(&join, 1, &message, &size) == 1 && size == 2000);
    h = carrier(140);
    CHECK(coop_wire_join(&join, &h, text, 10, &message, &size) == 1);
    CHECK(coop_wire_join(&join, &h, text, 10, &message, &size) == 1);
    h = carrier(105), h.parts = 0;
    CHECK(coop_wire_join(&join, &h, text, 10, &message, &size) == -1);    // a header coop_wire_get never returns
    // After all of that the joiner still works.
    CHECK(split(106, 4096, 1200) == 4);
    for (int i = 0; i < 4; i++) CHECK(give(&join, i, &message, &size) == (i == 3));
    CHECK(size == 4096 && !memcmp(message, text, size));

    printf(fails ? "coop_wire_check: %d FAILED\n" : "coop_wire_check: ok\n", fails);
    return fails != 0;
}
