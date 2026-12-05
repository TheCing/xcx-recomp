/* V465: one lift for both players. A request that one game's lift receives is given to the other game's own
   lift object through the original's own receiver.

   Found by play (campaign QA 2026-11-29, the prologue's West Gate lift; docs/campaign-qa-playthrough.md F5): when
   one player operates a lift, the lift's floor rises on the other game too, while that game's own lift object
   keeps the state "below" (no game flag written, no console prompt above, the gate to the upper landing closed).
   A player carried up is locked on the lift; a player that waited finds an empty shaft. Both players pressing
   "Activate" in the same moment worked: then each game's lift object received the request.

   The original (read in the image): a lift is a gimmick object with a state machine (state function at +0x138;
   0x38ea84 start, 0x38f000 "below", 0x38f5a0 "above"), run each frame by its update 0x38ec9c(gimmick). Requests
   reach it only through its receiver 0x38f480(gimmick, message), messages 0x43/0x44/0x45, which the console's
   gimmick calls on this game when this game's player uses the console. On a transition 0x38ca00 posts an event
   to the gimmick's model actor and writes the gimmick's own game flag with the local setter 0xc94a0. Nothing
   tells another game's gimmick object: in a mission of the original no second player stands at an open-world
   lift. (V461's guess that the model event is published was disproved by its own readout: those actors have no
   network id.)

   Why insufficient here: two players share the open world; one of them uses the console.

   The adapter, with the original's own call and nothing else:
   - on the game whose receiver 0x38f480 is called by its own code: the call runs unchanged, and (gimmick key,
     message) is sent to the other game. The key is the first word of the gimmick's data block (+0x70), the
     base of the game flags the original itself derives for that gimmick (0x38cab0: data[0] + vtable+0x60()),
     which is the same on both games because it comes from the game's data.
   - on the other game: at the next update 0x38ec9c of the gimmick with that key, the original receiver
     0x38f480(gimmick, message) is called once. That game's own state machine then does everything: model,
     flags, gates, prompts. A request the original refuses in that game's state (already moving, already
     requested) is refused there as it would be for its own player.
   No flag, position or state of a gimmick is written by the adapter.

   native_gimmick_share = original switches the sharing off (each game's lift then needs its own player's press).

   The helpers here are pure, for tests/coop_native_field_gimmick_check.c. */
#ifndef XCX_COOP_NATIVE_FIELD_GIMMICK_H
#define XCX_COOP_NATIVE_FIELD_GIMMICK_H
#include <stdint.h>
#include <string.h>

enum { XCX_GIMMICK_RECORD_BYTES=8,
       /* requests carried together as repeated state: a console can send its lift more than one message in a
          frame; the newest four are repeated until newer ones replace them */
       XCX_GIMMICK_RECORDS=4,
       XCX_GIMMICK_BYTES=XCX_GIMMICK_RECORDS*XCX_GIMMICK_RECORD_BYTES,
       /* how long the sender repeats a request (a press is an action of a moment; heartbeats carry it many
          times in this time), and how long the receiver waits for its own lift object of that key */
       XCX_GIMMICK_REPEAT_MS=3000, XCX_GIMMICK_PENDING_MS=2000 };
typedef struct XcxGimmickRequest { uint16_t serial,message; uint32_t key; } XcxGimmickRequest;   /* serial never 0 */

static inline void xcx_native_gimmick_encode(const XcxGimmickRequest *r,unsigned char out[XCX_GIMMICK_RECORD_BYTES]) {
    out[0]=(unsigned char)r->serial;out[1]=(unsigned char)(r->serial>>8);
    out[2]=(unsigned char)r->message;out[3]=(unsigned char)(r->message>>8);
    out[4]=(unsigned char)r->key;out[5]=(unsigned char)(r->key>>8);out[6]=(unsigned char)(r->key>>16);out[7]=(unsigned char)(r->key>>24);
}
/* 1 for a record that holds a request (a serial). */
static inline int xcx_native_gimmick_decode(const unsigned char in[XCX_GIMMICK_RECORD_BYTES],XcxGimmickRequest *r) {
    r->serial=(uint16_t)(in[0]|in[1]<<8);r->message=(uint16_t)(in[2]|in[3]<<8);
    r->key=(uint32_t)in[4]|(uint32_t)in[5]<<8|(uint32_t)in[6]<<16|(uint32_t)in[7]<<24;
    return r->serial!=0;
}
static inline uint16_t xcx_native_gimmick_next_serial(uint16_t serial) { return (uint16_t)(serial==UINT16_MAX?1:serial+1); }
/* 1 when a received serial is newer than the last one applied (applied 0 = none yet); the distance is taken
   modulo 65536 so the wrap keeps the order. */
static inline int xcx_native_gimmick_newer(uint16_t serial,uint16_t applied) {
    return serial && (!applied || (uint16_t)(serial-applied)<0x8000u) && serial!=applied;
}

/* 1 while something that began at since_ms is at most limit_ms old. */
static inline int xcx_native_gimmick_current(uint64_t now_ms,uint64_t since_ms,uint64_t limit_ms) {
    return now_ms>=since_ms && now_ms-since_ms<=limit_ms;
}

#ifndef XCX_NATIVE_FIELD_GIMMICK_PURE
#include "cpu.h"
#include "coop_native_session_transport.h"
/* 0x38f480 hook: this game's lift receiver is called. Always 0 (the original runs). */
int xcx_native_field_gimmick_receive(Cpu *c);
/* 0x38ec9c hook: a lift's per-frame update. Always 0 (the original runs). */
int xcx_native_field_gimmick_update(Cpu *c);
/* Both games, once per session update. */
void xcx_native_field_gimmick_tick(XcxNativeSessionTransport *t,unsigned role);
_Static_assert(XCX_GIMMICK_BYTES==XCX_NATIVE_GIMMICK_BYTES,"the transport carries the gimmick records");
#endif
#endif
