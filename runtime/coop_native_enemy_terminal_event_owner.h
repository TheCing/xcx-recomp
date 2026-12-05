#ifndef XCX_COOP_NATIVE_ENEMY_TERMINAL_EVENT_OWNER_H
#define XCX_COOP_NATIVE_ENEMY_TERMINAL_EVENT_OWNER_H
#include "coop_native_combat.h"
#include "coop_native_enemy_terminal_snapshot.h"

enum { XCX_TERMINAL_EVENT_FRAME=56, XCX_TERMINAL_EVENT_QUEUE=0x10e4-0x38 };
typedef struct {
    unsigned enabled,registration,packet_events;
    unsigned caller_pin_held,caller_source_lock_held,caller_detach_observed;
    uint64_t child,child_control,controller,session,manager;
    uint64_t actor,object,control,record,record_control,native_id;
    uint64_t source_pool,source_object,source_buffer;
    uint32_t handle,token,map,source_offset;
} XcxNativeEnemyTerminalEventTicket;
typedef struct {
    uint64_t controller,session,manager,actor,object,control,record,record_control;
    uint64_t native_id,registry_actor,component,kind,battle;
    uint32_t handle,generation,token,map,flags,kind_state;
    int32_t hp,max_hp,property_hp;
    unsigned recipient,registration,active,free;
    unsigned char actor_header[0x18],object_header[0x68],control_header[24];
    unsigned char record_header[16],record_control_header[24];
    unsigned char component_header[24],kind_header[24],battle_header[24];
    unsigned char queue[XCX_TERMINAL_EVENT_QUEUE];
    unsigned char source_pool[0xf8],source_nodes[5][0x30],source_header[0x30];
    unsigned char source_bytes[512];
    uint64_t source_path[5],source_slots[256],source_rings[4];
    uint64_t source_value,source_head,source_count,source_object,source_buffer;
    uint32_t source_used,source_walked,source_size,source_offset;
    unsigned char terminal_latch,registry_ready,property_present,reserved;
} XcxNativeEnemyTerminalEventSample;

/* UNREGISTERED prerequisite only; this is NOT dispatch authority.
   Caller owns the current owner-thread/session/roster/child authority, an actual
   strong pin, and (SEND only) the native source pool mutex across both reads
   and the subsequent send. The explicit caller_* fields assert that external
   ownership; readable counts cannot prove a pin or mutex. packet_events is an
   independently parsed count over the WHOLE carrier, not just this projection.
   SEND accepts only the exact bytes of one native -2/mode1 head record and a
   current local battle HP of zero. It does not manufacture publication or HP.
   RECEIVE/PRE allow stale positive HP; the actual 2f handler owns its terminal
   transition and does not settle HP. Current actor generation/holder is still
   mandatory even after type4 detachment. No old detached record is read.
   Retained SEND and detached host ownership are intentionally unsupported.
   Callback/status/relation capacity, reliable once-only handling, typed lookup
   availability, final HP/retirement/release remain separate prerequisites.
   No native calls, writes, registration, persistent state or duplicate ledger. */
int xcx_native_enemy_terminal_event_owner_sample(const XcxNativeCombatContext *,
    const void *,size_t,const XcxNativeEnemyTerminalEventTicket *,
    XcxNativeEnemyTerminalRead,XcxNativeEnemyTerminalEventSample *,const char **);
#endif
