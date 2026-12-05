/* Checked session/task sites for optional observation and local session service. */
#ifndef XCX_COOP_SESSION_OBSERVE_H
#define XCX_COOP_SESSION_OBSERVE_H
#include "cpu.h"
/* kind1: controller after deferred detach, kind2: task entry,
   kind3: outer completion entry. Disabled unless explicitly requested AND
   coop_mode=off. The observer itself only reads. The separately enabled native
   session service runs at kind1 and establishes its own ownership prerequisites.
   Observations describe execution; they grant no lifetime/dispatch authority. */
void rt_coop_session_observe(Cpu *cpu, uint64_t subject, unsigned kind);
#endif
