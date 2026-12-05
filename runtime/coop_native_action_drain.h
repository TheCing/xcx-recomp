#ifndef XCX_COOP_NATIVE_ACTION_DRAIN_H
#define XCX_COOP_NATIVE_ACTION_DRAIN_H
#include "cpu.h"
/* Opt-in original broadcast target/basic-action forwarding at the controller
   owner boundary. One mode1 head, optionally followed by one owned mode0 head;
   unchanged selected records, original send and whole-peer cleanup. The mode0
   companion is discarded without forwarding. Returns1 consumed,0 untouched,
   -1 uncertain after native send. */
int rt_native_action_drain(Cpu *,uint64_t controller);
/* Diagnostic-only notification from the existing coherent host14/1 observer.
   Does not enqueue, retry, authorize or alter any native state. */
void rt_native_action_drain_engagement_observed(uint64_t controller,uint64_t native_id);
#endif
