#ifndef XCX_COOP_NATIVE_PLAYER_FX_OBSERVE_H
#define XCX_COOP_NATIVE_PLAYER_FX_OBSERVE_H
#include "cpu.h"
/* Diagnostic only: every callback returns zero and preserves original flow. */
int xcx_native_player_fx_activate_observe(Cpu *);
int xcx_native_player_fx_descriptor_observe(Cpu *);
int xcx_native_player_fx_transform_observe(Cpu *);
int xcx_native_player_fx_projectile_observe(Cpu *);
int xcx_native_player_fx_effect_observe(Cpu *);
#endif
