#ifndef XCX_COOP_NATIVE_COST_H
#define XCX_COOP_NATIVE_COST_H
/* Diagnostic (step 3b): host time spent in each co-op subsystem, reported
   by the session every 5 s. Header-only shared counters (selectany/weak). */
#include <stdint.h>
#include "platform/platform.h"
enum { XCX_COST_ENEMIES, XCX_COST_RECEIVE, XCX_COST_PLAYERS, XCX_COST_DRAINS, XCX_COST_ACTOR_ENEMY,
       XCX_COST_ACTOR_PLAYERS, XCX_COST_FLOW_PACKET, XCX_COST_FLOW_RECEIVE, XCX_COST_FLOW_DISPATCH, XCX_COST_COUNT };
#if defined(_WIN32)
__attribute__((selectany))
#else
__attribute__((weak))
#endif
uint64_t xcx_native_cost_ns[XCX_COST_COUNT];
#define XCX_COST_BEGIN uint64_t xcx_cost_t0 = plat_now_ns()
#define XCX_COST_END(id) (xcx_native_cost_ns[id] += plat_now_ns() - xcx_cost_t0)
#endif
