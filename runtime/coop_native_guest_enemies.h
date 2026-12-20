#pragma once
/* Online co-op: the guest's own enemies while it is far from the host (coop_native_guest_enemies.c). */
#include "cpu.h"
#include <stdint.h>

/* At a placement spawn the guest would turn away (main+0x384c60's entry, x4 the place): 0 to turn it away, 1 to
   spawn it here as a local enemy, 2 to spawn it down the network-enemy path (TEST AID only). */
int xcx_native_guest_enemies_spawn(Cpu *c);
/* At the type-4 post-read (main+0x43b77c), either game: TEST AID log of an object of the guest's (namespace 2). */
void xcx_native_guest_enemies_read_probe(uint64_t object);
/* At main+0x384bac, the placement path's return from 0x384c60 (x0 its enemy or 0): ends a TEST AID share. */
void xcx_native_guest_enemies_spawn_returned(Cpu *c);
/* A placement's actor was made (main+0x384bcc): recorded when it is a local enemy. */
void xcx_native_guest_enemies_created(uint64_t actor);
/* Each controller tick on the guest: retires its own enemies the host has come near; clears the table off session. */
void xcx_native_guest_enemies_tick(Cpu *c,uint64_t controller,int joined);
