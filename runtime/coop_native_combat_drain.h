#ifndef XCX_COOP_NATIVE_COMBAT_DRAIN_H
#define XCX_COOP_NATIVE_COMBAT_DRAIN_H
#include "cpu.h"
/* Existing controller owner tick, before its ordinary mode-off discard.
   Living guest only: one strictly owned supported native queue head is handed
   to the original consumer. A bounded single-head batch may contribute exactly
   one damage record; original cleanup discards companions without dispatch.
   No mission flag or adapter queue writes.
   1 consumed, 0 untouched/refused, -1 unexpected native queue result. */
int rt_native_combat_drain(Cpu *,uint64_t controller);
#endif
