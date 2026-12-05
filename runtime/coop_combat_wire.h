/* Recording-only original combat capsule over the existing local wire backend. */
#ifndef XCX_COOP_COMBAT_WIRE_H
#define XCX_COOP_COMBAT_WIRE_H
#include "coop_encounter_wire.h"

enum { XCX_COOP_COMBAT_HOST_PORT=27878, XCX_COOP_COMBAT_GUEST_PORT=27879,
       XCX_COOP_COMBAT_FRAME_SIZE=72, XCX_COOP_COMBAT_WIRE_SIZE=200 };
typedef struct XcxCoopCombatFrame {
    uint64_t target_id,source_id;
    uint32_t float_bits[3],control;
    int32_t amount;
} XcxCoopCombatFrame;
typedef struct XcxCoopCombatMessage {
    XcxCoopEncounterMessage encounter;
    uint32_t has_frame;
    unsigned char frame[XCX_COOP_COMBAT_FRAME_SIZE];
} XcxCoopCombatMessage;

/* Exact original frame: channel0/subtype0 (8), inner packet (64) containing
   its 16-byte header and ONE category2/subtype6 cell (8+40). Validate both
   length layers before reading fields. Positive finite-value recording scope
   only: nonzero distinct IDs, positive signed amount, no native HP-block bits
   3/4. Other control/metadata/padding bytes are preserved, not interpreted.
   This does not establish actor ownership, payload semantics, authority,
   admission, freshness, deduplication or permission to invoke native code.
   In particular unknown control bits must not be promoted to an apply gate.
   Output is zeroed on failure; input/output must not alias. */
int xcx_coop_combat_frame_decode(const unsigned char *bytes,size_t size,XcxCoopCombatFrame *out);

/* XCCB v1 reuses the exact existing128-byte encounter fields and rules.
   Control/ordinary observations are128 bytes; only host OBSERVATION may carry
   the untouched original72-byte frame (200 total). No timestamps or sequences
   are generated. The existing one-shot session still owns admission and epoch
   consumption. A proposal's exact HP delta must match the recorded amount.
   These codecs and transport NEVER call a game function or write game memory. */
int xcx_coop_combat_wire_encode(const XcxCoopCombatMessage *,unsigned char *,size_t);
int xcx_coop_combat_wire_decode(const unsigned char *,size_t,XcxCoopCombatMessage *);
int xcx_coop_combat_proposal_matches(const XcxCoopEnemyHpProposal *,
    const XcxCoopCombatMessage *,uint64_t observed_host_target_id,uint64_t observed_host_source_id);

/* Explicit separate loopback ports. Same exclusive/nonblocking socket backend,
   random guest incarnation, endpoint/config filtering and bounded one-datagram
   receive as the existing encounter transport. Open is never automatic.
   Close/stats/incarnation use existing functions. Old send/recv reject this
   dialect, and these send/recv reject old/death dialects. */
XcxCoopEncounterWire *xcx_coop_combat_wire_open(uint32_t role,uint64_t token,
    uint64_t context,uint64_t host_incarnation);
int xcx_coop_combat_wire_send(XcxCoopEncounterWire *,const XcxCoopCombatMessage *);
int xcx_coop_combat_wire_recv(XcxCoopEncounterWire *,XcxCoopCombatMessage *);
#endif
