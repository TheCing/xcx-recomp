#ifndef XCX_COOP_NATIVE_ENEMY_ACTION_RUNTIME_H
#define XCX_COOP_NATIVE_ENEMY_ACTION_RUNTIME_H
/* Explicit opt-in, read-only admission. Native reliable delivery and original
   AI, motion, damage ownership and completion retain all gameplay effects. */
void rt_native_enemy_action_register(void);
const char *xcx_native_enemy_action_runtime_refusal(void);
#endif
