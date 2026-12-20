/* Online co-op: request fast travel, asked by a player and agreed by the host (coop_travel_request.c).
   The windows and toasts are the game's own (coop_travel_request_ui.h); the request and its answer travel in the
   session link's TRIP message (coop_native_session_transport.h); a party travel the host makes is repeated by the
   guest (coop_native_fast_travel.h). */
#ifndef XCX_COOP_TRAVEL_REQUEST_H
#define XCX_COOP_TRAVEL_REQUEST_H
#include "cpu.h"
#include "coop_native_session_transport.h"
/* Once per session update on the game thread (coop_native_world_follow.c xcx_native_world_follow_tick), after
   xcx_coop_travel_ui_tick. role 1 host, 2 guest. */
void xcx_travel_request_tick(Cpu *c,XcxNativeSessionTransport *t,unsigned role);
#endif
