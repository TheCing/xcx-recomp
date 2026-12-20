#ifndef XCX_COOP_NATIVE_PLAYER_FLOW_H
#define XCX_COOP_NATIVE_PLAYER_FLOW_H
#include "cpu.h"
#include "coop_native_session_transport.h"
#include "coop_native_combat_runtime.h"
void xcx_native_player_flow_register(int enabled);
/* Owner-thread readiness for dependent isolated native experiments. */
int xcx_native_player_flow_ready(void);
/* V288: the party slot index (1 to 3) the other game's player holds here. */
unsigned xcx_native_player_flow_slot(void);
int xcx_native_player_flow_exchange_slot(XcxNativeSessionTransport *,unsigned role);
/* Successful SEND history only; no permission inferred from local SDK rows.
   Returns0 with mask0 unless the exact current owner and baseline are ready. */
int xcx_native_player_flow_status_history(Cpu *,uint64_t object,uint64_t control,
    uint64_t native_id,unsigned *mask);
int xcx_native_player_flow_tick(Cpu *,uint64_t controller,unsigned role,
    uint64_t local_object,uint64_t local_control,uint32_t master_handle,uint64_t positive_actor_ms,int closing);
/* -1 means no property section: retain the existing roster-only admission.
   V218: a property section of opaque objects only (Skell records, their
   acknowledgements or controls) is admitted here with the roster view (1),
   never left to the roster-only framing, which refuses any property section. */
int xcx_native_player_flow_packet(int outbound,uint64_t peer,const void *,size_t,int sent);
/* V218 diagnostic: opaque (Skell) object traffic since the last call, counted
   once per carrier: out[0..3] inbound records, acknowledgements, controls and
   bytes of carriers with a record; out[4..7] the same for sent carriers. */
void xcx_native_player_flow_opaque_wire(unsigned out[8]);
/* Before backend pending-copy creation, optionally retain only the original
   reliable roster of a mixed packet whose HP0 awaits native defeat. Returns1
   with a copied, independently admitted roster view; otherwise0, output bytes
   unchanged and out_size0. Never strips a fresh defeat from its HP property.
   No property ACK/control/publication survives. The caller submits exactly one
   buffer with the unchanged peer, transport sequence and source timestamp;
   ordinary RECEIVE/PRE admission still applies to that chosen buffer. */
/* After the outbound gate refused a mixed carrier: its native roster-only
   view, to be sent under the ordinary roster-only admission. */
/* After a PRE-dispatch refusal of a mixed carrier: its roster-only view when
   only the property section failed. Also the last refusal reason. */
int xcx_native_player_flow_dispatch_roster(const void *,size_t,void *out,size_t capacity,size_t *out_size);
const char *xcx_native_player_flow_refusal(void);
/* Read only: the remote player's current HP (1 if known). */
int xcx_native_player_flow_remote_hp(int32_t *hp);
int xcx_native_player_flow_teammate_place(float xyz[3]);   /* the other player's Skell or character, 0 unknown */
int xcx_native_player_flow_strip_removal(const void *bytes,size_t size,void *out,size_t capacity,size_t *out_size);
int xcx_native_player_flow_send_roster(const void *,size_t,void *out,size_t capacity,size_t *out_size);
int xcx_native_player_flow_receive_roster(uint64_t peer,const void *,size_t,
    void *out,size_t capacity,size_t *out_size);
int xcx_native_player_flow_dispatch(void *,Cpu *,uint64_t,const void *,size_t,unsigned,int);
int xcx_native_player_flow_post_read(Cpu *);
int xcx_native_player_flow_resource_probe(Cpu *);
#endif
