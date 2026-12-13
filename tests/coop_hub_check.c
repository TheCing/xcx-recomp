// runtime/coop_hub.c on peers that exist only in memory: each is an address and a list of the datagrams the hub sent
// there. Run by tests/coop_hub_test.py.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../runtime/coop_wire.c"
#include "../runtime/coop_hub.c"

enum { PEERS = 8, INBOX = 64, MAX = 1416, GENERATION = 7 };

typedef struct {
    size_t size;
    uint8_t bytes[MAX];
} Datagram;

// Peer p has address 100 + p and says HELLO with nonce 0xabc0 + p. Peer 0 creates every room. Token and peer id are
// filled in from the WELCOME.
static struct {
    Datagram inbox[INBOX];
    unsigned count;
    uint64_t token, cookie;
    unsigned id;
    uint32_t sequence;
} peer[PEERS];

static CoopHub hub;
static uint64_t now = 1000;
static unsigned checks;
static uint64_t next_token = 0x1000;
static int challenge;   // the next room asks for cookies
static int flood;       // inboxes are not kept: the random run only looks at what the hub sends

#define CHECK(c) do { checks++; if (!(c)) { printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static void deliver(void *context, uint64_t to, const uint8_t *datagram, size_t size) {
    (void)context;
    if (!(to >= 100 && to < 100 + PEERS && size >= COOP_WIRE_HEADER && size <= hub.config.datagram_max)) CHECK(0);
    if (flood) return;
    unsigned p = (unsigned)(to - 100);
    CHECK(peer[p].count < INBOX);
    Datagram *d = &peer[p].inbox[peer[p].count++];
    d->size = size;
    memcpy(d->bytes, datagram, size);
}

static uint64_t new_token(void *context) {
    (void)context;
    return next_token += 0x9e3779b97f4a7c15ull;
}

static CoopHubConfig config(unsigned capacity, int confirm, unsigned generation) {
    return (CoopHubConfig){.capacity = (uint8_t)capacity, .confirm_seats = (uint8_t)confirm,
                           .challenge = (uint8_t)challenge, .generation = (uint16_t)generation, .datagram_max = MAX,
                           .loss_ms = 10000, .hold_ms = 5000, .seat_ms = 3000, .creator_address = 100,
                           .creator_nonce = 0xabc0, .send = deliver, .token = new_token};
}

static void open_room(unsigned capacity, int confirm, unsigned generation) {
    CoopHubConfig c = config(capacity, confirm, generation);
    CHECK(coop_hub_open(&hub, &c, now));
    memset(peer, 0, sizeof peer);
}

static void clear(void) {
    for (unsigned p = 0; p < PEERS; p++) peer[p].count = 0;
}

static uint64_t drops(void) {
    uint64_t n = 0;
    for (unsigned i = 0; i < COOP_HUB_DROP_COUNT; i++) n += hub.dropped[i];
    return n;
}

// Peer p sends: a header with the given fields, then `size` payload bytes. Returns the datagram's length.
static size_t give(unsigned p, unsigned kind, unsigned src, unsigned dst, unsigned generation, const uint8_t *payload,
                   size_t size, uint8_t *copy) {
    uint8_t d[MAX + 64];
    CoopWireHeader h = {.version = COOP_WIRE_VERSION, .kind = (uint8_t)kind, .src = (uint8_t)src, .dst = (uint8_t)dst,
                        .generation = (uint16_t)generation, .sequence = peer[p].sequence++, .parts = 1};
    CHECK(coop_wire_put(&h, d));
    if (size) memcpy(d + COOP_WIRE_HEADER, payload, size);
    if (copy) memcpy(copy, d, COOP_WIRE_HEADER + size);
    coop_hub_receive(&hub, 100 + p, d, COOP_WIRE_HEADER + size, now);
    return COOP_WIRE_HEADER + size;
}

static void say_hello(unsigned p, uint64_t nonce) {
    uint8_t body[COOP_HUB_HELLO_SIZE] = {COOP_HUB_HELLO};
    put64(body + COOP_HUB_HELLO_NONCE, nonce);
    put64(body + COOP_HUB_HELLO_COOKIE, peer[p].cookie);
    give(p, COOP_WIRE_CONTROL, 0, 0, 0, body, sizeof body, NULL);
}

// A CONTROL message of member p with the given token; `extra` < 0 for none.
static void say_control(unsigned p, unsigned message, uint64_t with_token, int extra) {
    uint8_t body[10] = {(uint8_t)message};
    put64(body + COOP_HUB_TOKEN, with_token);
    if (extra >= 0) body[9] = (uint8_t)extra;
    give(p, COOP_WIRE_CONTROL, peer[p].id, 0, hub.config.generation, body, extra >= 0 ? 10 : 9, NULL);
}

// Member p asks for the member with this peer id and seating number to be kicked.
static void kick(unsigned p, unsigned id, unsigned seating) {
    uint8_t body[COOP_HUB_KICK_SIZE] = {COOP_HUB_KICK};
    put64(body + COOP_HUB_TOKEN, peer[p].token);
    body[COOP_HUB_KICK_PEER] = (uint8_t)id;
    body[COOP_HUB_KICK_SEATING] = (uint8_t)seating;
    give(p, COOP_WIRE_CONTROL, peer[p].id, 0, hub.config.generation, body, sizeof body, NULL);
}

// The payload of the n-th datagram in p's inbox, which must be a CONTROL datagram of the hub for peer id `dst`.
static const uint8_t *said(unsigned p, unsigned n, unsigned dst, size_t *size) {
    CoopWireHeader h;
    const uint8_t *body;
    CHECK(n < peer[p].count);
    CHECK(coop_wire_get(peer[p].inbox[n].bytes, peer[p].inbox[n].size, &h, &body, size));
    CHECK(h.kind == COOP_WIRE_CONTROL && h.src == 0 && h.dst == dst && h.generation == hub.config.generation);
    CHECK(h.parts == 1 && peer[p].inbox[n].size <= COOP_HUB_CONTROL_MAX);
    return body;
}

// p's inbox holds exactly one datagram, the hub's message `message` with these bytes after it. `dst` is p's peer id,
// or 0 when the hub answers an address without a seat.
static void heard_as(unsigned p, unsigned dst, unsigned message, const uint8_t *rest, size_t rest_size) {
    size_t size;
    CHECK(peer[p].count == 1);
    const uint8_t *body = said(p, 0, dst, &size);
    CHECK(size == 1 + rest_size && body[0] == message && !memcmp(body + 1, rest, rest_size));
}

static void heard(unsigned p, unsigned message, const uint8_t *rest, size_t rest_size) {
    heard_as(p, peer[p].id, message, rest, rest_size);
}

static void heard_full(unsigned p, uint64_t nonce) {
    uint8_t rest[8];
    put64(rest, nonce);
    heard_as(p, 0, COOP_HUB_FULL, rest, sizeof rest);
}

static void heard_end(unsigned p, unsigned reason) {
    heard_as(p, 0, COOP_HUB_END, (uint8_t[]){(uint8_t)reason}, 1);
}

// Peer p says HELLO and must get peer id `id`; its WELCOME is checked and taken out of its inbox.
static void join(unsigned p, unsigned id, unsigned roster_after) {
    size_t size;
    unsigned before = peer[p].count;
    say_hello(p, 0xabc0 + p);
    CHECK(peer[p].count == before + 1);
    const uint8_t *w = said(p, before, id, &size);
    CHECK(size == COOP_HUB_WELCOME_SIZE && w[0] == COOP_HUB_WELCOME && w[COOP_HUB_WELCOME_PEER] == id);
    CHECK(w[COOP_HUB_WELCOME_CREATOR] == 1 && w[COOP_HUB_WELCOME_CAPACITY] == hub.config.capacity);
    CHECK(w[COOP_HUB_WELCOME_ROSTER] == roster_after && get64(w + COOP_HUB_WELCOME_NONCE) == 0xabc0 + p);
    peer[p].token = get64(w + COOP_HUB_WELCOME_TOKEN);
    peer[p].id = id;
    peer[p].count = before;
}

static void four_join(void) {
    open_room(4, 0, GENERATION);
    CHECK(hub.creator == 1 && coop_hub_roster(&hub) == 0x1);
    join(0, 1, 0x1);                                                                // the creator fetches its token
    CHECK(peer[0].count == 0);
    join(1, 2, 0x3);
    heard(0, COOP_HUB_PEER_JOINED, (uint8_t[]){2, 0x3, 1, 1}, 4);
    clear();
    join(2, 3, 0x7);
    join(3, 4, 0xf);
    for (unsigned p = 0; p < 3; p++) CHECK(peer[p].count == (p < 2 ? 2u : 1u));
    CHECK(coop_hub_roster(&hub) == 0xf && !drops());
    for (unsigned a = 0; a < 4; a++)
        for (unsigned b = a + 1; b < 4; b++) CHECK(peer[a].token != peer[b].token);
    clear();
}

static void routing(void) {
    uint8_t payload[1400], sent[MAX];
    for (unsigned i = 0; i < sizeof payload; i++) payload[i] = (uint8_t)(i * 7 + 1);
    four_join();

    // To one peer: that peer alone gets it, byte for byte. The hub does not read the payload: a full packet goes too.
    size_t n = give(1, COOP_WIRE_CARRIER, 2, 3, GENERATION, payload, 1400, sent);
    CHECK(peer[2].count == 1 && peer[2].inbox[0].size == n && !memcmp(peer[2].inbox[0].bytes, sent, n));
    CHECK(!peer[0].count && !peer[1].count && !peer[3].count && hub.forwarded == 1);
    clear();
    give(3, COOP_WIRE_LINK, 4, 1, GENERATION, payload, 40, NULL);
    CHECK(peer[0].count == 1 && !peer[1].count && !peer[2].count && !peer[3].count);
    clear();

    // To all: each other member once, and not the sender.
    n = give(1, COOP_WIRE_STATE, 2, 0, GENERATION, payload, 300, sent);
    for (unsigned p = 0; p < 4; p++) {
        CHECK(peer[p].count == (p == 1 ? 0u : 1u));
        if (p != 1) CHECK(peer[p].inbox[0].size == n && !memcmp(peer[p].inbox[0].bytes, sent, n));
    }
    CHECK(hub.forwarded == 5 && !drops());
    clear();

    // Each of these goes nowhere and is counted under its own reason.
    static const struct { unsigned from, kind, src, dst, generation, size; int reason; } bad[] = {
        {1, COOP_WIRE_CARRIER, 2, 0, GENERATION, 100, COOP_HUB_DROP_TO_ALL},       // a game packet to all
        {1, COOP_WIRE_LINK, 2, 0, GENERATION, 100, COOP_HUB_DROP_TO_ALL},
        {1, COOP_WIRE_CARRIER, 3, 4, GENERATION, 100, COOP_HUB_DROP_SRC},          // another member's id
        {1, COOP_WIRE_STATE, 0, 0, GENERATION, 100, COOP_HUB_DROP_SRC},            // the hub's
        {1, COOP_WIRE_CARRIER, 2, 3, GENERATION - 1, 100, COOP_HUB_DROP_GENERATION},
        {1, COOP_WIRE_STATE, 2, 0, GENERATION + 1, 100, COOP_HUB_DROP_GENERATION},
        {1, COOP_WIRE_CARRIER, 2, 3, GENERATION, 1401, COOP_HUB_DROP_OVERSIZE},
        {1, COOP_WIRE_CARRIER, 2, 2, GENERATION, 100, COOP_HUB_DROP_DST},          // itself
        {1, COOP_WIRE_CARRIER, 2, 5, GENERATION, 100, COOP_HUB_DROP_DST},          // no such peer id
        {5, COOP_WIRE_CARRIER, 2, 3, GENERATION, 100, COOP_HUB_DROP_STRANGER},     // a member's id from another address
        {5, COOP_WIRE_STATE, 0, 0, GENERATION, 100, COOP_HUB_DROP_STRANGER},
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        uint64_t before = hub.dropped[bad[i].reason], all = drops();
        give(bad[i].from, bad[i].kind, bad[i].src, bad[i].dst, bad[i].generation, payload, bad[i].size, NULL);
        CHECK(hub.dropped[bad[i].reason] == before + 1 && drops() == all + 1);
        for (unsigned p = 0; p < PEERS; p++) CHECK(!peer[p].count);
    }
    uint64_t malformed = hub.dropped[COOP_HUB_DROP_MALFORMED];
    coop_hub_receive(&hub, 101, payload, 10, now);                                  // shorter than a header
    memset(sent, 0, COOP_WIRE_HEADER);
    coop_hub_receive(&hub, 101, sent, COOP_WIRE_HEADER, now);                       // version 0
    // HELLO is from nobody to the hub: with a peer id in src or dst it is not one.
    uint8_t hello_body[COOP_HUB_HELLO_SIZE] = {COOP_HUB_HELLO, 1};
    give(5, COOP_WIRE_CONTROL, 2, 0, GENERATION, hello_body, sizeof hello_body, NULL);
    give(5, COOP_WIRE_CONTROL, 0, 1, GENERATION, hello_body, sizeof hello_body, NULL);
    give(5, COOP_WIRE_CONTROL, 0, 0, GENERATION, hello_body, sizeof hello_body - 1, NULL);
    CHECK(hub.dropped[COOP_HUB_DROP_MALFORMED] == malformed + 5 && hub.forwarded == 5 && !peer[5].count);

    // A fifth game gets FULL with its own nonce, and holds no seat afterwards.
    say_hello(4, 0x5555);
    heard_full(4, 0x5555);
    CHECK(coop_hub_roster(&hub) == 0xf);
    clear();

    // A repeated HELLO is answered with the same WELCOME and takes no second seat. A new nonce from a seated address,
    // a game started again there, is told FULL, and the seat stays its old member's.
    say_hello(2, 0xabc2);
    size_t size;
    const uint8_t *w = said(2, 0, 3, &size);
    CHECK(peer[2].count == 1 && w[0] == COOP_HUB_WELCOME && w[COOP_HUB_WELCOME_PEER] == 3);
    CHECK(get64(w + COOP_HUB_WELCOME_TOKEN) == peer[2].token);
    clear();
    say_hello(2, 0x7777);
    heard_full(2, 0x7777);
    CHECK(hub.dropped[COOP_HUB_DROP_HELLO] == 1 && !peer[0].count && hub.seat[2].nonce == 0xabc2);
    clear();

    // A room of three: peer id 4 is nobody, and a fourth game gets FULL.
    open_room(3, 0, GENERATION);
    join(0, 1, 0x1);
    join(1, 2, 0x3);
    join(2, 3, 0x7);
    clear();
    give(1, COOP_WIRE_CARRIER, 2, 4, GENERATION, payload, 100, NULL);
    CHECK(hub.dropped[COOP_HUB_DROP_DST] == 1 && drops() == 1);
    say_hello(3, 0xabc3);
    heard_full(3, 0xabc3);
    CHECK(coop_hub_roster(&hub) == 0x7);
}

// The creator is the game the room was opened for, whoever is heard first.
static void creator_race(void) {
    open_room(4, 0, GENERATION);
    join(3, 2, 0x3);                                                                // a joiner's HELLO arrives first
    CHECK(hub.creator == 1 && hub.seat[0].address == 100 && peer[0].count == 1);    // PEER_JOINED waits at the creator
    clear();
    join(0, 1, 0x3);
    kick(3, 1, 1);
    CHECK(hub.dropped[COOP_HUB_DROP_NOT_CREATOR] == 1);
    kick(0, 2, 1);
    heard(3, COOP_HUB_END, (uint8_t[]){COOP_HUB_KICKED}, 1);

    // A seating number goes from 255 to 1: 0 stays "nobody yet".
    open_room(4, 0, GENERATION);
    join(0, 1, 0x1);
    hub.seat[1].seating = 255;
    join(1, 2, 0x3);
    CHECK(hub.seat[1].seating == 1 && hub.seat[1].seated_as == 1 && hub.seat[2].seating == 0);
}

static void leaving(void) {
    four_join();
    // Leaving and kicking need the member's own token, a KICK the creator's seat, and CONTROL goes to the hub only.
    say_control(2, COOP_HUB_END, peer[1].token, COOP_HUB_LEFT);
    CHECK(hub.dropped[COOP_HUB_DROP_TOKEN] == 1);
    kick(1, 3, 1);
    CHECK(hub.dropped[COOP_HUB_DROP_NOT_CREATOR] == 1);
    kick(0, 1, 1);
    CHECK(hub.dropped[COOP_HUB_DROP_DST] == 1);
    uint8_t end[COOP_HUB_END_SIZE] = {COOP_HUB_END};
    put64(end + COOP_HUB_TOKEN, peer[2].token);
    give(2, COOP_WIRE_CONTROL, 3, 1, GENERATION, end, sizeof end, NULL);
    CHECK(hub.dropped[COOP_HUB_DROP_DST] == 2);
    give(2, COOP_WIRE_CONTROL, 3, 0, GENERATION - 1, end, sizeof end, NULL);
    give(2, COOP_WIRE_CONTROL, 2, 0, GENERATION, end, sizeof end, NULL);
    CHECK(hub.dropped[COOP_HUB_DROP_GENERATION] == 1 && hub.dropped[COOP_HUB_DROP_SRC] == 1);
    give(2, COOP_WIRE_CONTROL, 3, 0, GENERATION, end, 5, NULL);
    give(2, COOP_WIRE_CONTROL, 3, 0, GENERATION, (uint8_t[]){99, 0, 0, 0, 0, 0, 0, 0, 0}, 9, NULL);
    // A valid END as part 0 of 2: the hub joins no control message, so it is not one.
    uint8_t split[COOP_WIRE_HEADER + sizeof end];
    CoopWireHeader part = {.version = COOP_WIRE_VERSION, .kind = COOP_WIRE_CONTROL, .src = 3,
                           .generation = GENERATION, .sequence = 900, .split_id = 1, .parts = 2};
    CHECK(coop_wire_put(&part, split));
    memcpy(split + COOP_WIRE_HEADER, end, sizeof end);
    coop_hub_receive(&hub, 102, split, sizeof split, now);
    CHECK(hub.dropped[COOP_HUB_DROP_MALFORMED] == 3 && coop_hub_roster(&hub) == 0xf);
    for (unsigned p = 0; p < PEERS; p++) CHECK(!peer[p].count);

    // Peer 3 leaves: the others are told, with its seating number, and the seat is held for 5 seconds.
    say_control(2, COOP_HUB_END, peer[2].token, COOP_HUB_LEFT);
    for (unsigned p = 0; p < 4; p++)
        if (p == 2) CHECK(!peer[p].count);
        else heard(p, COOP_HUB_PEER_LEFT, (uint8_t[]){3, COOP_HUB_LEFT, 0xb, 1}, 4);
    clear();
    give(1, COOP_WIRE_CARRIER, 2, 3, GENERATION, end, 10, NULL);                   // to the member that left
    give(2, COOP_WIRE_CARRIER, 3, 2, GENERATION, end, 10, NULL);                   // from it
    CHECK(hub.dropped[COOP_HUB_DROP_DST] == 3 && hub.dropped[COOP_HUB_DROP_STRANGER] == 1 && !peer[1].count);
    now += 4999;
    coop_hub_tick(&hub, now);
    say_hello(5, 0xabc5);
    heard_full(5, 0xabc5);
    clear();
    now += 1;
    coop_hub_tick(&hub, now);
    join(5, 3, 0xf);
    CHECK(peer[0].count == 1 && peer[1].count == 1 && peer[3].count == 1 && peer[5].token != peer[2].token);
    clear();

    // Peer id 3 is another game now. A member that missed both the PEER_LEFT and the PEER_JOINED sees the same
    // roster, and the seat's seating number changed; a KICK meant for the member before does not hit this one.
    say_control(3, COOP_HUB_ALIVE, peer[3].token, -1);
    heard(3, COOP_HUB_ALIVE, (uint8_t[]){1, 0xf, 0, 1, 1, 2, 1}, 7);
    clear();
    kick(0, 3, 1);
    CHECK(hub.dropped[COOP_HUB_DROP_DST] == 4 && coop_hub_roster(&hub) == 0xf && !peer[5].count);

    // The creator kicks peer 2: it is told END, the others PEER_LEFT, and its seat is held like any that was left.
    kick(0, 2, 1);
    heard(1, COOP_HUB_END, (uint8_t[]){COOP_HUB_KICKED}, 1);
    heard(0, COOP_HUB_PEER_LEFT, (uint8_t[]){2, COOP_HUB_KICKED, 0xd, 1}, 4);
    CHECK(peer[3].count == 1 && peer[5].count == 1 && hub.seat[1].state == COOP_HUB_SEAT_HELD);
    clear();
    say_hello(6, 0xabc6);
    heard_full(6, 0xabc6);
    clear();

    // Its next keep-alive, should the END be lost, gets the same news.
    say_control(1, COOP_HUB_ALIVE, peer[1].token, -1);
    heard_end(1, COOP_HUB_NOT_MEMBER);
    clear();

    // The creator leaves: the room ends for everyone left in it, and stays ended.
    say_control(0, COOP_HUB_END, peer[0].token, COOP_HUB_LEFT);
    heard(3, COOP_HUB_END, (uint8_t[]){COOP_HUB_CLOSED}, 1);
    heard(5, COOP_HUB_END, (uint8_t[]){COOP_HUB_CLOSED}, 1);
    CHECK(!peer[0].count && hub.ended && !coop_hub_roster(&hub));
    clear();
    give(3, COOP_WIRE_STATE, 4, 0, GENERATION, end, 10, NULL);
    CHECK(hub.dropped[COOP_HUB_DROP_ENDED] == 1 && !peer[5].count && !peer[3].count);
    // A game that asks for a seat or keeps one alive is told so. Nothing shorter than the answer gets one.
    say_hello(6, 1);
    heard_end(6, COOP_HUB_CLOSED);
    say_control(3, COOP_HUB_ALIVE, peer[3].token, -1);
    heard_end(3, COOP_HUB_CLOSED);
    clear();
    give(6, COOP_WIRE_CONTROL, 0, 0, GENERATION, NULL, 0, NULL);                    // a bare header
    give(6, COOP_WIRE_CONTROL, 0, 0, GENERATION, end, 1, NULL);
    give(6, COOP_WIRE_CONTROL, 0, 0, GENERATION, end, sizeof end, NULL);
    CHECK(hub.dropped[COOP_HUB_DROP_ENDED] == 6);
    for (unsigned p = 0; p < PEERS; p++) CHECK(!peer[p].count);

    // The next generation in the same hub: the old one's datagrams are not its own.
    open_room(2, 0, GENERATION + 1);
    join(0, 1, 0x1);
    join(4, 2, 0x3);
    clear();
    give(0, COOP_WIRE_CARRIER, 1, 2, GENERATION, end, 10, NULL);
    CHECK(hub.dropped[COOP_HUB_DROP_GENERATION] == 1 && !peer[4].count);
    give(0, COOP_WIRE_CARRIER, 1, 2, GENERATION + 1, end, 10, NULL);
    CHECK(peer[4].count == 1);
    say_hello(5, 0xabc5);
    heard_full(5, 0xabc5);                                                          // a room of two
}

static void silence(void) {
    uint8_t payload[8] = {0};
    four_join();
    // Anything the hub accepts counts as heard; a dropped datagram does not.
    now += 6000;
    say_control(0, COOP_HUB_ALIVE, peer[0].token, -1);
    heard(0, COOP_HUB_ALIVE, (uint8_t[]){1, 0xf, 0, 1, 1, 1, 1}, 7);
    give(1, COOP_WIRE_CARRIER, 2, 1, GENERATION, payload, 8, NULL);
    give(2, COOP_WIRE_STATE, 3, 0, GENERATION, payload, 8, NULL);
    give(3, COOP_WIRE_CARRIER, 4, 1, GENERATION - 1, payload, 8, NULL);
    say_control(3, COOP_HUB_ALIVE, peer[3].token + 1, -1);
    clear();
    now += 4000;
    coop_hub_tick(&hub, now);
    CHECK(coop_hub_roster(&hub) == 0x7 && hub.seat[3].state == COOP_HUB_SEAT_HELD);
    for (unsigned p = 0; p < 3; p++) heard(p, COOP_HUB_PEER_LEFT, (uint8_t[]){4, COOP_HUB_LOST, 0x7, 1}, 4);
    CHECK(!peer[3].count);
    clear();
    say_hello(6, 0xabc6);                                                           // held after a loss too
    heard_full(6, 0xabc6);
    clear();

    // A keep-alive's answer repeats the roster, so a lost PEER_LEFT is made up for.
    say_control(1, COOP_HUB_ALIVE, peer[1].token, -1);
    heard(1, COOP_HUB_ALIVE, (uint8_t[]){1, 0x7, 0, 1, 1, 1, 1}, 7);
    clear();

    // The creator falls silent: the room ends with that reason.
    now += 3000;
    say_control(1, COOP_HUB_ALIVE, peer[1].token, -1);
    say_control(2, COOP_HUB_ALIVE, peer[2].token, -1);
    clear();
    now += 3000;
    coop_hub_tick(&hub, now);
    heard(1, COOP_HUB_END, (uint8_t[]){COOP_HUB_LOST}, 1);
    heard(2, COOP_HUB_END, (uint8_t[]){COOP_HUB_LOST}, 1);
    CHECK(hub.ended && !peer[0].count);

    // coop_hub_close tells every member once.
    four_join();
    coop_hub_close(&hub, COOP_HUB_CLOSED);
    coop_hub_close(&hub, COOP_HUB_CLOSED);
    for (unsigned p = 0; p < 4; p++) heard(p, COOP_HUB_END, (uint8_t[]){COOP_HUB_CLOSED}, 1);

    // A tick with a time before a datagram's receipt time is no time passed: nobody is lost, the creator least of
    // all. The silence is still counted from the later time.
    four_join();
    now += 500;
    for (unsigned p = 0; p < 4; p++) say_control(p, COOP_HUB_ALIVE, peer[p].token, -1);
    clear();
    coop_hub_tick(&hub, now - 500);
    coop_hub_tick(&hub, 0);
    CHECK(!hub.ended && coop_hub_roster(&hub) == 0xf && !drops());
    for (unsigned p = 0; p < PEERS; p++) CHECK(!peer[p].count);
    coop_hub_tick(&hub, now + 9999);
    CHECK(coop_hub_roster(&hub) == 0xf);
    coop_hub_tick(&hub, now + 10000);
    CHECK(hub.ended);
}

static void provisional(void) {
    uint8_t payload[8] = {0};
    open_room(4, 1, GENERATION);
    join(0, 1, 0x1);
    CHECK(hub.seat[0].state == COOP_HUB_SEAT_SEATED);                               // the creator's seat is its own
    join(1, 2, 0x1);
    heard(0, COOP_HUB_PEER_JOINED, (uint8_t[]){2, 0x1, 0, 1}, 4);
    clear();
    CHECK(!coop_hub_seat(&hub, 1, now) && !coop_hub_seat(&hub, 3, now) && !coop_hub_seat(&hub, 9, now));
    CHECK(coop_hub_seat(&hub, 2, now) && !coop_hub_seat(&hub, 2, now));
    heard(0, COOP_HUB_PEER_JOINED, (uint8_t[]){2, 0x3, 1, 1}, 4);
    heard(1, COOP_HUB_PEER_JOINED, (uint8_t[]){2, 0x3, 1, 1}, 4);
    clear();

    // A provisional seat reaches the creator and is reached by it; nobody else hears of it.
    join(2, 3, 0x3);
    heard(0, COOP_HUB_PEER_JOINED, (uint8_t[]){3, 0x3, 0, 1}, 4);
    CHECK(!peer[1].count);
    clear();
    // Should that PEER_JOINED be lost, the creator's next keep-alive names the waiting seat. Nobody else's does, nor
    // does it show the seat's new seating number.
    say_control(0, COOP_HUB_ALIVE, peer[0].token, -1);
    heard(0, COOP_HUB_ALIVE, (uint8_t[]){1, 0x3, 0x4, 1, 1, 1, 0}, 7);
    say_control(1, COOP_HUB_ALIVE, peer[1].token, -1);
    heard(1, COOP_HUB_ALIVE, (uint8_t[]){1, 0x3, 0, 1, 1, 0, 0}, 7);
    clear();
    give(2, COOP_WIRE_LINK, 3, 1, GENERATION, payload, 8, NULL);
    give(0, COOP_WIRE_LINK, 1, 3, GENERATION, payload, 8, NULL);
    CHECK(peer[0].count == 1 && peer[2].count == 1 && !drops());
    clear();
    give(2, COOP_WIRE_LINK, 3, 2, GENERATION, payload, 8, NULL);
    give(1, COOP_WIRE_LINK, 2, 3, GENERATION, payload, 8, NULL);
    give(2, COOP_WIRE_STATE, 3, 0, GENERATION, payload, 8, NULL);
    CHECK(hub.dropped[COOP_HUB_DROP_PROVISIONAL] == 3);
    give(0, COOP_WIRE_STATE, 1, 0, GENERATION, payload, 8, NULL);                  // to all: the seated members
    CHECK(peer[1].count == 1 && !peer[2].count && !peer[0].count);
    clear();

    // Not confirmed in time, with keep-alives or without: the seat is taken back and free at once.
    now += 2999;
    say_control(2, COOP_HUB_ALIVE, peer[2].token, -1);
    coop_hub_tick(&hub, now);
    CHECK(hub.seat[2].state == COOP_HUB_SEAT_PROVISIONAL);
    clear();
    now += 1;
    coop_hub_tick(&hub, now);
    heard(2, COOP_HUB_END, (uint8_t[]){COOP_HUB_NOT_SEATED}, 1);
    heard(0, COOP_HUB_PEER_LEFT, (uint8_t[]){3, COOP_HUB_NOT_SEATED, 0x3, 1}, 4);
    CHECK(!peer[1].count && hub.seat[2].state == COOP_HUB_SEAT_FREE);
    clear();
    say_control(0, COOP_HUB_ALIVE, peer[0].token, -1);
    say_control(1, COOP_HUB_ALIVE, peer[1].token, -1);
    clear();

    // The next game in that seat is its seating 2, which is how the creator tells it from the one before when a
    // PEER_LEFT arrives late. The creator kicks it while it waits: no hold, and nobody else hears a thing.
    join(3, 3, 0x3);
    heard(0, COOP_HUB_PEER_JOINED, (uint8_t[]){3, 0x3, 0, 2}, 4);
    clear();
    kick(0, 3, 1);
    CHECK(hub.dropped[COOP_HUB_DROP_DST] == 1 && hub.seat[2].state == COOP_HUB_SEAT_PROVISIONAL);
    kick(0, 3, 2);
    heard(3, COOP_HUB_END, (uint8_t[]){COOP_HUB_KICKED}, 1);
    heard(0, COOP_HUB_PEER_LEFT, (uint8_t[]){3, COOP_HUB_KICKED, 0x3, 2}, 4);
    CHECK(!peer[1].count && hub.seat[2].state == COOP_HUB_SEAT_FREE);
    clear();

    // A provisional seat's own END frees it at once as well.
    join(4, 3, 0x3);
    clear();
    say_control(4, COOP_HUB_END, peer[4].token, COOP_HUB_LEFT);
    heard(0, COOP_HUB_PEER_LEFT, (uint8_t[]){3, COOP_HUB_LEFT, 0x3, 3}, 4);
    CHECK(!peer[1].count && hub.seat[2].state == COOP_HUB_SEAT_FREE);
    clear();

    // Confirmed: everyone hears, with the number the seat has by now.
    join(5, 3, 0x3);
    clear();
    CHECK(coop_hub_seat(&hub, 3, now) && coop_hub_roster(&hub) == 0x7);
    for (unsigned p = 0; p < 6; p++)
        if (p == 0 || p == 1 || p == 5) heard(p, COOP_HUB_PEER_JOINED, (uint8_t[]){3, 0x7, 1, 4}, 4);
        else CHECK(!peer[p].count);
    clear();
    say_control(1, COOP_HUB_ALIVE, peer[1].token, -1);
    heard(1, COOP_HUB_ALIVE, (uint8_t[]){1, 0x7, 0, 1, 1, 4, 0}, 7);

    // A receipt time ahead of the tick's does not take a provisional seat back early either.
    clear();
    now += 100;
    join(6, 4, 0x7);
    coop_hub_tick(&hub, now - 100);
    CHECK(hub.seat[3].state == COOP_HUB_SEAT_PROVISIONAL);
}

// With `challenge`, a HELLO takes a seat only with the cookie the hub sent to its address.
static void cookies(void) {
    // SipHash-2-4's published vector: key 00..0f, message 00..0e.
    uint8_t m[15];
    for (unsigned i = 0; i < sizeof m; i++) m[i] = (uint8_t)i;
    CHECK(siphash((uint64_t[]){0x0706050403020100ull, 0x0f0e0d0c0b0a0908ull}, m, sizeof m) == 0xa129ca6149be45e5ull);

    challenge = 1;
    open_room(4, 0, GENERATION);
    size_t size;
    uint8_t rest[16];
    // The creator's own HELLO goes the same way round.
    for (unsigned p = 0; p < 2; p++) {
        say_hello(p, 0xabc0 + p);
        CHECK(peer[p].count == 1);
        const uint8_t *c = said(p, 0, 0, &size);
        CHECK(size == COOP_HUB_CHALLENGE_SIZE && c[0] == COOP_HUB_CHALLENGE);
        CHECK(get64(c + COOP_HUB_CHALLENGE_NONCE) == 0xabc0 + p);
        CHECK(peer[p].inbox[0].size <= COOP_WIRE_HEADER + COOP_HUB_HELLO_SIZE);   // no longer than the HELLO
        CHECK(coop_hub_roster(&hub) == 0x1 && hub.seat[1].state == COOP_HUB_SEAT_FREE);   // nothing is kept
        peer[p].cookie = get64(c + COOP_HUB_CHALLENGE_COOKIE);
        clear();
        // The same cookie from another address, or with another nonce, is not that address's cookie.
        peer[5].cookie = peer[p].cookie;
        say_hello(5, 0xabc0 + p);
        CHECK(said(5, 0, 0, &size)[0] == COOP_HUB_CHALLENGE);
        peer[p].cookie ^= 1;
        say_hello(p, 0xabc0 + p);
        put64(rest, 0xabc0 + p);
        put64(rest + 8, peer[p].cookie ^ 1);
        heard_as(p, 0, COOP_HUB_CHALLENGE, rest, sizeof rest);
        peer[p].cookie ^= 1;
        clear();
        say_hello(p, 0x1234);
        CHECK(said(p, 0, 0, &size)[0] == COOP_HUB_CHALLENGE && coop_hub_roster(&hub) == 0x1);
        clear();
        join(p, p + 1, p ? 0x3 : 0x1);
    }
    CHECK(coop_hub_roster(&hub) == 0x3 && !drops() && peer[0].cookie != peer[1].cookie);
    // A cookie is for one generation.
    open_room(4, 0, GENERATION + 1);
    peer[1].cookie = cookie(&hub, 101, 0xabc1);
    hub.config.generation = GENERATION + 2;
    CHECK(peer[1].cookie != cookie(&hub, 101, 0xabc1));
    challenge = 0;
}

static uint64_t random_state = 0x243f6a8885a308d3ull;
static uint32_t rnd(uint32_t below) {
    random_state ^= random_state << 13, random_state ^= random_state >> 7, random_state ^= random_state << 17;
    return (uint32_t)(random_state >> 20) % below;
}

// Datagrams nobody would send, by the million, from members and strangers: mostly well-formed headers with random
// fields, real tokens and wrong ones, every length. The hub must send only whole datagrams within datagram_max to
// known addresses (deliver checks each), keep its seats in order, and never leave the creator's seat to another.
static void random_datagrams(void) {
    uint8_t d[MAX + 8];
    flood = 1;
    for (int room = 0; room < 6; room++) {
        challenge = room & 1;
        open_room(2 + room % 3, room >> 1 & 1, GENERATION);
        uint64_t dropped = 0;
        unsigned rooms = 1;
        for (int n = 0; n < 400000; n++) {
            if (hub.ended) {                                                        // the next room, same settings
                dropped += drops(), rooms++;
                open_room(2 + room % 3, room >> 1 & 1, GENERATION);
            }
            unsigned p = rnd(PEERS);
            size_t size = rnd(8) ? COOP_WIRE_HEADER + rnd(48) : rnd(MAX + 8);
            for (size_t i = 0; i < size && i < 64; i++) d[i] = (uint8_t)rnd(256);
            if (rnd(16)) {
                CoopWireHeader h = {.version = COOP_WIRE_VERSION, .kind = (uint8_t)(1 + rnd(4)),
                                    .src = (uint8_t)rnd(6), .dst = (uint8_t)rnd(6),
                                    .generation = (uint16_t)(GENERATION + !rnd(20)), .sequence = rnd(1000),
                                    .parts = (uint8_t)(1 + !rnd(20))};
                if (rnd(2)) h.src = (uint8_t)(p + 1 - rnd(2));
                if (size >= COOP_WIRE_HEADER) CHECK(coop_wire_put(&h, d));
                if (h.kind == COOP_WIRE_CONTROL && size > COOP_WIRE_HEADER + 9) {
                    static const uint8_t length[] = {0, 17, 0, 0, 0, 0, 11, 10, 9, 0};
                    unsigned message = 1 + rnd(9);
                    d[COOP_WIRE_HEADER] = (uint8_t)message;
                    if (rnd(4) && length[message]) size = COOP_WIRE_HEADER + length[message];
                    if (message == COOP_HUB_HELLO) {
                        put64(d + COOP_WIRE_HEADER + COOP_HUB_HELLO_NONCE, rnd(3));
                        if (rnd(2)) put64(d + COOP_WIRE_HEADER + COOP_HUB_HELLO_COOKIE, cookie(&hub, 100 + p, rnd(3)));
                        if (rnd(8)) d[4] = d[5] = 0;
                    } else if (rnd(4) && p < COOP_MAX_PEERS) {
                        put64(d + COOP_WIRE_HEADER + COOP_HUB_TOKEN, hub.seat[rnd(COOP_MAX_PEERS)].token);
                        if (rnd(8)) d[5] = 0;
                    }
                    if (message == COOP_HUB_END && rnd(50)) continue;              // let rooms live a while
                }
            }
            now += rnd(40);
            coop_hub_receive(&hub, 100 + p, d, size, rnd(50) ? now : now - rnd(100000));
            if (!rnd(8)) coop_hub_tick(&hub, rnd(50) ? now : now - rnd(100000));
            if (!rnd(64)) coop_hub_seat(&hub, 1 + rnd(5), now);
            // Keep the creator and whoever sits heard, so that the room is not simply lost to the clock.
            for (unsigned i = 0; i < COOP_MAX_PEERS; i++)
                if (member(&hub.seat[i]) && rnd(4)) hub.seat[i].since = now;
            unsigned members = 0;
            for (unsigned i = 0; i < COOP_MAX_PEERS; i++) {
                const CoopHubSeat *s = &hub.seat[i];
                if (!(s->state <= COOP_HUB_SEAT_HELD && (i < hub.config.capacity || s->state == COOP_HUB_SEAT_FREE)))
                    CHECK(0);
                if (member(s)) {
                    members++;
                    for (unsigned k = 0; k < i; k++)
                        if (member(&hub.seat[k]) && hub.seat[k].address == s->address) CHECK(0);
                }
                if (s->state == COOP_HUB_SEAT_PROVISIONAL && !hub.config.confirm_seats) CHECK(0);
            }
            if (!hub.ended && !(hub.creator == 1 && hub.seat[0].state == COOP_HUB_SEAT_SEATED &&
                                hub.seat[0].address == 100 && members >= 1))
                CHECK(0);
        }
        CHECK(dropped + drops() > 100000 && hub.forwarded + rooms > 100);
    }
    flood = 0;
    challenge = 0;
}

int main(void) {
    // Configs no room can run on.
    CoopHubConfig c = config(1, 0, GENERATION);
    CHECK(!coop_hub_open(&hub, &c, now));
    c = config(5, 0, GENERATION);
    CHECK(!coop_hub_open(&hub, &c, now));
    c = config(4, 0, GENERATION), c.send = NULL;
    CHECK(!coop_hub_open(&hub, &c, now));
    c = config(4, 0, GENERATION), c.token = NULL;
    CHECK(!coop_hub_open(&hub, &c, now));
    c = config(4, 0, GENERATION), c.datagram_max = COOP_HUB_CONTROL_MAX - 1;       // its own WELCOME would not fit
    CHECK(!coop_hub_open(&hub, &c, now));
    c = config(4, 0, GENERATION), c.loss_ms = 0;                                    // the room would end at once
    CHECK(!coop_hub_open(&hub, &c, now));
    c = config(4, 1, GENERATION), c.seat_ms = 0;                                    // and every joiner's seat with it
    CHECK(!coop_hub_open(&hub, &c, now));
    c = config(4, 0, GENERATION), c.seat_ms = 0, c.hold_ms = 0, c.datagram_max = COOP_HUB_CONTROL_MAX;
    CHECK(coop_hub_open(&hub, &c, now));
    CHECK(COOP_HUB_CONTROL_MAX == 41);

    routing();
    creator_race();
    leaving();
    silence();
    provisional();
    cookies();
    unsigned before = checks;
    random_datagrams();
    printf("coop_hub: %u checks passed, and the random datagrams\n", before);
    return 0;
}
