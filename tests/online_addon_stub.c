// The add-on registration and lookup that runtime/online_route.c provides in the real build, for test programs that link
// mod_native_ui.c without it: a registration is accepted and nothing is registered.
#include "../runtime/host.h"

int online_addon_register(const OnlineAddon *a) { (void)a; return 1; }
const OnlineAddon *online_addon(void) { return NULL; }
void online_ext_session(int on) { (void)on; }
// mod_native_ui.c logs a dropped leave; a program with its own rt_log keeps that one.
__attribute__((weak)) void rt_log(const char *fmt, ...) { (void)fmt; }
