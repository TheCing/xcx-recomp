/* The co-op session modules' static state as one block that can be put back (V444).

   A session used to be possible once per process: after it ended, dozens of modules still held what they knew
   about it (handles, phases, "attempted" and "no retry" marks, counters), and nothing could start a second one.
   The build places every static variable of runtime/coop_native_*.c and coop_local_*.c in two named sections
   (tools/build_game.py force-includes coop_state_section.h for those files). This file marks their ends. The
   session takes one copy just before it first initializes (after start-up registration, configuration and the
   opening permission), and after a session has ended, been retired and the world rebuilt, the copy is written
   back: the modules are then exactly as they were before the first session, and the ordinary start path runs
   again. Memory the modules allocated during the ended session is not freed (a few kilobytes per session).

   Nothing here is game state: only the adapter's own variables. Other threads' hooks read some of these
   variables; the copy back runs on the session's thread at its controller boundary, after the session's
   transport is closed and the world rebuilt, when those hooks find no session to act on. */
#include "session_state.h"
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#if defined(_WIN32) && defined(__clang__)
#pragma clang section bss="xcoob$a"
char xcx_session_state_zero_begin[16];
#pragma clang section bss="xcoob$z"
char xcx_session_state_zero_end[16];
#pragma clang section bss=""
__attribute__((section("xcood$a"))) char xcx_session_state_data_begin[16]={1};
__attribute__((section("xcood$z"))) char xcx_session_state_data_end[16]={1};

static unsigned char *saved_zero,*saved_data;
static size_t zero_size(void) { return (size_t)((uintptr_t)xcx_session_state_zero_end-(uintptr_t)xcx_session_state_zero_begin); }
static size_t data_size(void) { return (size_t)((uintptr_t)xcx_session_state_data_end-(uintptr_t)xcx_session_state_data_begin); }
size_t xcx_session_state_bytes(void) {
    size_t zero=zero_size(),data=data_size();   /* the linker orders $a, $m, $z; anything else means no such sections */
    return zero && data && zero<((size_t)1<<28) && data<((size_t)1<<28) ? zero+data : 0;
}
int xcx_session_state_saved(void) { return saved_zero!=NULL; }
int xcx_session_state_save(void) {
    if (saved_zero) return 1;
    if (!xcx_session_state_bytes()) return 0;
    unsigned char *a=malloc(zero_size()),*b=malloc(data_size());
    if (!a || !b) { free(a);free(b);return 0; }
    memcpy(a,xcx_session_state_zero_begin,zero_size());memcpy(b,xcx_session_state_data_begin,data_size());
    saved_zero=a;saved_data=b;return 1;
}
int xcx_session_state_restore(void) {
    if (!saved_zero) return 0;
    memcpy(xcx_session_state_zero_begin,saved_zero,zero_size());memcpy(xcx_session_state_data_begin,saved_data,data_size());
    return 1;
}
#else
size_t xcx_session_state_bytes(void) { return 0; }
int xcx_session_state_saved(void) { return 0; }
int xcx_session_state_save(void) { return 0; }
int xcx_session_state_restore(void) { return 0; }
#endif
