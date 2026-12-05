/* One explicitly enabled two-instance native session experiment. */
#ifndef XCX_COOP_NATIVE_SESSION_H
#define XCX_COOP_NATIVE_SESSION_H
#include "cpu.h"
void rt_coop_native_session_register(void);
/* Uses the actual current Cpu, preserves its complete value and FP state. */
void rt_coop_native_session_tick(Cpu *, uint64_t subject, unsigned kind);
void xcx_opening_offline_tick(Cpu *, uint64_t controller);
int xcx_opening_connected(void);
#endif
