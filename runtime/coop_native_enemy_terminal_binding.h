#ifndef XCX_COOP_NATIVE_ENEMY_TERMINAL_BINDING_H
#define XCX_COOP_NATIVE_ENEMY_TERMINAL_BINDING_H
#include "cpu.h"
#include "coop_native_enemy_terminal_snapshot.h"
typedef struct {
    uint64_t controller,session,manager,actor,component,battle,object,control,id;
    uint64_t owner_thread,tls,thread,record,record_control,strong,weak;
    uint32_t role,handle,token,map,flags;
    int32_t hp,max_hp;
    unsigned char object_header[0x68],record_header[16],record_control_header[24];
} XcxNativeEnemyTerminalBinding;

/* Separate, unregistered ownership views; enabled must be exactly1. Existing
   living getters are unchanged. Private owner/thread/world/pin history is
   checked by each adapter before and after the shared read-only snapshot.
   Registered type4 only; removal flag2 may be pending while attached. Current
   native actor generation and holder are mandatory. HP may be0; no ready or
   admission flag exists. This is not source-zero, original-message, callback,
   terminal dispatch, detached lifetime or release permission. No caller yet. */
int xcx_native_enemies_terminal_binding(Cpu *,unsigned enabled,XcxNativeEnemyTerminalBinding *);
int xcx_native_enemy_receive_terminal_binding(Cpu *,unsigned enabled,XcxNativeEnemyTerminalBinding *);
/* Shared bounded reader; seed's private authority must come from the owning
   adapter. Standalone success does not establish a strong pin or session. */
int xcx_native_enemy_terminal_binding_snapshot(const XcxNativeEnemyTerminalBinding *,
    XcxNativeEnemyTerminalRead,XcxNativeEnemyTerminalBinding *);
#endif
