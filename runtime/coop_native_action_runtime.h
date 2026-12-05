#ifndef XCX_COOP_NATIVE_ACTION_RUNTIME_H
#define XCX_COOP_NATIVE_ACTION_RUNTIME_H
/* Register only the explicitly enabled, read-only basic-action authority.
   Original native queue/dispatch remains responsible for all game effects. */
void rt_native_action_register(void);
const char *xcx_native_action_runtime_refusal(void);
#endif
