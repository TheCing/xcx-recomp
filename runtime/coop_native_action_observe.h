#ifndef XCX_COOP_NATIVE_ACTION_OBSERVE_H
#define XCX_COOP_NATIVE_ACTION_OBSERVE_H
#include "cpu.h"
/* Optional entry diagnostics. Always continue the original native function. */
int xcx_native_action_produce_observe(Cpu *);
int xcx_native_action_publish_observe(Cpu *);
#endif
