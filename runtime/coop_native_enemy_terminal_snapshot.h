#ifndef XCX_COOP_NATIVE_ENEMY_TERMINAL_SNAPSHOT_H
#define XCX_COOP_NATIVE_ENEMY_TERMINAL_SNAPSHOT_H
#include <stddef.h>
#include <stdint.h>
#include "coop_native_enemy_packet.h"

typedef int (*XcxNativeEnemyTerminalRead)(uint64_t,void *,size_t);
enum { XCX_NATIVE_ENEMY_TERMINAL_REGISTERED=1, XCX_NATIVE_ENEMY_TERMINAL_DETACHED=2 };
typedef struct {
    unsigned enabled,phase;
    uint64_t object,control,native_id,owner_peer;
    uint64_t manager,record,record_control;
    uint32_t token,map;
    int32_t part_maximum[3];
    unsigned char values[XCX_NATIVE_ENEMY_VALUES];
} XcxNativeEnemyTerminalTicket;
typedef struct {
    uint64_t control_vtable,strong,weak;
    uint64_t object,control,native_id,owner_peer,manager,record,record_control;
    uint64_t record_strong,record_weak;
    uint32_t token,map;
    unsigned phase,ready;
    unsigned char record_prefix[16];
    unsigned char values[XCX_NATIVE_ENEMY_VALUES];
} XcxNativeEnemyTerminalSnapshot;

/* UNREGISTERED remote-object prerequisite only. enabled=0 reads nothing.
   Caller must own an actual strong pin and the previously established ID,
   generation token, initial part maxima and exact accepted terminal values.
   DETACHED additionally requires its own observed native unregister transition;
   this reader does not manufacture that history or prove actor retirement.
   No actor/registry/old detached-record reads, native calls or writes. This is
   not permission for fresh publication, flags2 delivery, ACKs, death or release.
   Host-owned control allocation is intentionally unsupported by this first
   helper. Session/peer/current generation and lifecycle authority are external. */
int xcx_native_enemy_terminal_snapshot(const XcxNativeEnemyTerminalTicket *,
    XcxNativeEnemyTerminalRead,XcxNativeEnemyTerminalSnapshot *,const char **);
#endif
