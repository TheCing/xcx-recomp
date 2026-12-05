/* Force-included by tools/build_game.py for runtime/coop_native_*.c and coop_local_*.c on Windows: their static
   variables go to the two sections session_state.c saves and puts back. Constants and code are not affected. */
#if defined(_WIN32) && defined(__clang__)
#pragma clang section bss="xcoob$m" data="xcood$m"
#endif
