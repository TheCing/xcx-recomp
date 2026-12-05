#ifndef XCX_COOP_NATIVE_PLAYER_PROBE_H
#define XCX_COOP_NATIVE_PLAYER_PROBE_H
#include "cpu.h"
/* Explicit read-only prerequisite capture at the existing actor update hook. */
void xcx_native_player_probe_register(void);
void xcx_native_player_probe_actor(Cpu *,uint64_t,float);
#endif
