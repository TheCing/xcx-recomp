/* See session_state.c. */
#ifndef XCX_SESSION_STATE_H
#define XCX_SESSION_STATE_H
#include <stddef.h>
size_t xcx_session_state_bytes(void);   /* 0: this build cannot put the modules' state back */
int xcx_session_state_saved(void);
int xcx_session_state_save(void);       /* once; later calls keep the first copy */
int xcx_session_state_restore(void);
#endif
