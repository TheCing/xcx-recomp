#ifndef XCX_COOP_NATIVE_PEER_FAULT_OBSERVE_H
#define XCX_COOP_NATIVE_PEER_FAULT_OBSERVE_H
#include "cpu.h"
/* Diagnostic PRE-exclusive-load sites. Zero native reads/writes/calls;
   always returns zero, preserving the complete original atomic sequence.
   The recorded peer address is an unverified register observation only. */
int xcx_native_peer_fault_bafcc0_observe(Cpu *);
int xcx_native_peer_fault_bafd30_observe(Cpu *);
int xcx_native_peer_fault_bafd80_observe(Cpu *);
int xcx_native_peer_fault_bb05f0_observe(Cpu *);
int xcx_native_peer_fault_bea120_observe(Cpu *);
int xcx_native_peer_fault_bea710_observe(Cpu *);
int xcx_native_peer_fault_beb000_observe(Cpu *);
int xcx_native_peer_fault_beb3f0_observe(Cpu *);
int xcx_native_peer_fault_beb650_observe(Cpu *);
int xcx_native_peer_fault_c04340_observe(Cpu *);
int xcx_native_peer_fault_c04440_observe(Cpu *);
int xcx_native_peer_fault_c04490_observe(Cpu *);
int xcx_native_peer_fault_c044e0_observe(Cpu *);
int xcx_native_peer_fault_c076b0_observe(Cpu *);
#endif
