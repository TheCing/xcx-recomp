/* V274: a quest boss that only the guest's quest asks for.

   What the original does (read in the image; investigation document section
   5n). A quest boss of this kind is not requested by a script. It is an
   ordinary enemy placement (a "spawner" of the placement manager) whose pop
   entries carry a `gameCondId`; the spawner's method 0x383cd0 passes when
   every entry's condition passes the game's condition check 0xc89f0, which
   reads that game's own quest state. When a scene of the quest has written
   the quest's step, the spawner's per-frame update asks the placement spawn
   0x384aa0 for the enemy, once.

   In the shared world the guest turns away its own placements and uses the
   host's enemies (coop_native_enemies.c). A boss that only the guest's quest
   asks for has no host enemy: the host's own condition for it is false (its
   quest is elsewhere or done), so the host never places it, and the guest's
   request is turned away with nothing to answer it (run
   native-auto-v273-20261123-220914: "scripted placement bank 6 ordinal 14
   data 734 ... has no host copy here; turned away").

   The adapter does two things, both with original calls, and writes no quest
   state on either game:
   - Guest: the turned-away request (bank, row, enemy data, point) is sent to
     the host as repeated state. When the host's enemy has arrived as a copy,
     the guest's spawner is asked to pop again with the original
     0x383090(spawner, 1), which its own distance pop also uses; its update
     then asks again and gets the host's copy (V195 binding), so the guest's
     own quest tracks the shared boss.
   - Host: it looks up its own spawner of that bank and row and, when its own
     condition keeps it from popping and it has nothing alive or queued, asks
     it with the original forced request 0x3835a4(spawner, 0x64, 1), the
     worker of the script function ForceRequestEnpop. The original then
     places the enemy through its own update, links it to the spawner and
     marks the spawner extinct at its death, as for any requested boss. A
     spawner whose own condition passes is left to the host's own game.
     Until that enemy is gone, the condition method 0x383cd0 of that one
     spawner answers "passes" on the host, because the original's budget pass
     asks it before it serves any queue, a requested one included.

   The helpers here are pure, for tests/coop_native_quest_placement_check.c. */
#ifndef XCX_COOP_NATIVE_QUEST_PLACEMENT_H
#define XCX_COOP_NATIVE_QUEST_PLACEMENT_H
#include <stdint.h>
#include <string.h>

enum { XCX_PLACEMENT_REQUEST_BYTES=20,
       /* requests the guest keeps and sends together, one per placement; the
          transport's XCX_NATIVE_PLACEMENT_BYTES is this many records */
       XCX_PLACEMENT_REQUESTS=8,
       /* memory safety of the host's search through the manager's containers: a
          count read from a container that is not one must not run away */
       XCX_PLACEMENT_SPAWNER_WALK=4096 };   /* = XCX_NATIVE_PLACEMENT_BYTES of the transport */
typedef struct XcxPlacementRequest {
    uint16_t serial;       /* never 0; a new request has a new serial */
    uint16_t bank,row,data;
    float xyz[3];
} XcxPlacementRequest;

static inline void xcx_native_placement_encode(const XcxPlacementRequest *r,unsigned char out[XCX_PLACEMENT_REQUEST_BYTES]) {
    out[0]=(unsigned char)r->serial;out[1]=(unsigned char)(r->serial>>8);
    out[2]=(unsigned char)r->bank;out[3]=(unsigned char)(r->bank>>8);
    out[4]=(unsigned char)r->row;out[5]=(unsigned char)(r->row>>8);
    out[6]=(unsigned char)r->data;out[7]=(unsigned char)(r->data>>8);
    memcpy(out+8,r->xyz,12);
}
/* 1 for a request this game can act on: a serial, an enemy, a finite point. */
static inline int xcx_native_placement_decode(const unsigned char in[XCX_PLACEMENT_REQUEST_BYTES],XcxPlacementRequest *r) {
    r->serial=(uint16_t)(in[0]|in[1]<<8);r->bank=(uint16_t)(in[2]|in[3]<<8);
    r->row=(uint16_t)(in[4]|in[5]<<8);r->data=(uint16_t)(in[6]|in[7]<<8);
    memcpy(r->xyz,in+8,12);
    if(!r->serial || !r->data)return 0;
    for(unsigned i=0;i<3;i++)if(!(r->xyz[i]==r->xyz[i]) || r->xyz[i]>1.0e7f || r->xyz[i]<-1.0e7f)return 0;
    return 1;
}
/* The next serial: 1..65535, never 0. */
static inline uint16_t xcx_native_placement_next_serial(uint16_t serial) {
    return (uint16_t)(serial==UINT16_MAX?1:serial+1);
}

/* The slot a new request of the guest takes: the slot of the same placement,
   else an unused one, else the oldest answered one, else the oldest. Serials
   are compared as distances behind the newest, so the wrap at 65535 keeps the
   order. */
static inline unsigned xcx_native_placement_slot(const int *used,const int *open,const int *same,const uint16_t *serials,uint16_t newest) {
    unsigned best=0;int best_rank=-1;unsigned best_age=0;
    for(unsigned i=0;i<XCX_PLACEMENT_REQUESTS;i++) {
        int rank=same[i]?3:!used[i]?2:!open[i]?1:0;
        unsigned age=(uint16_t)(newest-serials[i]);
        if(rank>best_rank || (rank==best_rank && age>best_age)){best=i;best_rank=rank;best_age=age;}
    }
    return best;
}
/* V460. 1 when a kept request and a new one are the same placement: the same bank and row and the same
   spawner object of this game. The original keeps a pop request in the spawner itself (flag word +0x2a8), and
   one encounter can have several spawners of one bank and row (campaign QA 2026-11-29, West Gate: guest
   requests 4 and 5, spawners 4d34e0580 and 4d34e0840). A request kept without a spawner (0) is told apart
   by bank and row only, as before. */
static inline int xcx_native_placement_same(unsigned kept_bank,unsigned kept_row,uint64_t kept_spawner,unsigned bank,unsigned row,uint64_t spawner) {
    return kept_bank==bank && kept_row==row && (!kept_spawner || !spawner || kept_spawner==spawner);
}
/* What the host does with a request, from its own spawner of that bank and row.
   - found: the host has such a spawner with pop entries;
   - own_condition: the original's 0x383cd0 on it (1 = the host's own game may
     pop it, by its own rules and at its own time);
   - live, queued: the spawner's living enemies (+0x214) and the nodes waiting
     in its queue (+0x1cc);
   - state: its state byte (+0x2ac; 4 and 5 = being removed, where the
     original's request 0x3835a4 itself does nothing);
   - requested: flag bit 0 (+0x2a8), a request that stands. */
/* V286. Which of the guest's own placements is answered with the host's copy
   of that enemy, so that the guest's spawner lists it and the guest's quest
   script follows it (V195).
   - requested: flag bit 0 of the spawner whose update asks (+0x2a8). The
     original sets it for a spawner a script asks for by pop id (RequestEnpop
     0x3df610 -> 0x3835a4, which serves only spawners with that bit) and clears
     it, setting "extinct", at the removal of its last enemy (0x382dd0..); the
     script reads the death from that bit (CheckExtinctEnpop 0x3df7d0). It is
     the original's own mark of a script's encounter, for an enemy of any size.
   - level_zero and large: the rule of V195 to V285, kept for the placements a
     quest enables by condition (gameCondId) and does not request (the
     affinity bosses of V204 and V274 to V282). "large" is the last argument
     of 0x384aa0, 1 when the row's ChrSize is 4 or 5 (0x384410..0x384424): a
     size class, not a mark of a script. A story boss of ordinary size
     (user's V285 session: bank 5 row 602 data 4076, requested by pop id
     13001, level 0, large 0) was therefore turned away and the guest's
     mission stopped at it. */
static inline int xcx_native_placement_bind(int requested,uint32_t level,unsigned large) {
    return requested || (!level && large==1);
}
enum { XCX_PLACEMENT_HOST_NO_SPAWNER=0, XCX_PLACEMENT_HOST_OWN=1, XCX_PLACEMENT_HOST_PRESENT=2,
       XCX_PLACEMENT_HOST_BUSY=3, XCX_PLACEMENT_HOST_REQUEST=4 };
static inline int xcx_native_placement_host_verdict(int found,int own_condition,uint32_t live,uint32_t queued,unsigned state,int requested) {
    if(!found)return XCX_PLACEMENT_HOST_NO_SPAWNER;
    /* alive, or already requested and waiting in the queue (a repeated request) */
    if(live || (requested && queued))return XCX_PLACEMENT_HOST_PRESENT;
    if(own_condition)return XCX_PLACEMENT_HOST_OWN;
    if((state&0xfeu)==4)return XCX_PLACEMENT_HOST_BUSY;
    /* A queue that an earlier distance pop built does not count: with the
       condition false the original never serves it (V277 run: the host's
       spawner of the guest's boss, "own condition 0 state 0 ... queued 1"). */
    return XCX_PLACEMENT_HOST_REQUEST;
}
/* Host: 1 while the spawner requested for the guest keeps the answer "passes"
   from its condition method: a readable spawner that is not extinct and
   either still requested (its enemy not placed yet, or alive: the original
   clears the request bit and sets "extinct" together, at the removal of the
   last enemy) or has an enemy alive. */
static inline int xcx_native_placement_condition_stands(int readable,int requested,uint32_t live,int extinct) {
    return readable && !extinct && (requested || live);
}
/* Guest: 1 when its spawner is asked to pop again: a request is open, the
   host's enemy has arrived as a copy, and the spawner (still the same bank and
   row) has nothing alive or queued. */
static inline int xcx_native_placement_guest_reask(int open,int copy,int same_spawner,uint32_t live,uint32_t queued) {
    return open && copy && same_spawner && !live && !queued;
}

#ifndef XCX_NATIVE_QUEST_PLACEMENT_PURE
#include "cpu.h"
#include "coop_native_session_transport.h"
/* 0x383e40 hook: the spawner whose update is running (for the request below). */
void xcx_native_quest_placement_update(uint64_t spawner);
/* 0x383cd0 hook (see the .c file). */
int xcx_native_quest_placement_condition(Cpu *c);
/* Guest, at a turned-away boss placement that no host enemy answered. */
/* V286: 1 when the spawner whose update is running is that bank's and row's
   and carries the original's request bit (flag bit 0). */
int xcx_native_quest_placement_requested(unsigned bank,unsigned row);
void xcx_native_quest_placement_turned_away(unsigned bank,unsigned row,unsigned data,const float xyz[3]);
/* Guest, at a boss placement answered with the host's copy. */
void xcx_native_quest_placement_answered(unsigned bank,unsigned row,unsigned data);
/* Both games, once per session update while in the world. */
void xcx_native_quest_placement_tick(Cpu *c,XcxNativeSessionTransport *t,unsigned role,unsigned area_class);
#endif
#endif
