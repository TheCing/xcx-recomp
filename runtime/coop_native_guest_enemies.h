#pragma once
/* Online co-op: the guest's own enemies while it is far from the host (coop_native_guest_enemies.c). */
#include "cpu.h"
#include <stdint.h>

/* At a placement spawn the guest would turn away (main+0x384c60's entry, x4 the place): 1 to spawn it here. */
int xcx_native_guest_enemies_spawn(Cpu *c);
/* A placement's actor was made (main+0x384bcc): recorded when it is a local enemy. */
void xcx_native_guest_enemies_created(uint64_t actor);
/* Each controller tick on the guest: retires its own enemies the host has come near; clears the table off session. */
void xcx_native_guest_enemies_tick(Cpu *c,int joined);
