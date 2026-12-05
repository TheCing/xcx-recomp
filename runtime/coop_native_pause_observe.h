#ifndef XCX_COOP_NATIVE_PAUSE_OBSERVE_H
#define XCX_COOP_NATIVE_PAUSE_OBSERVE_H
#include "cpu.h"
/* Entry hook of the original pause manager setter f_70000f30e0(mask, on). */
int xcx_native_pause_observe(Cpu *);
/* Entry hook of the original pause profile request f_700041e638(profile, mask, on). */
int xcx_native_pause_request_observe(Cpu *);
#endif
