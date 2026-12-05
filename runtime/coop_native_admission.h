/* Admission modes (native_admission ini key, XCX_NATIVE_ADMISSION).
   strict (default): every custom gameplay check applies.
   relaxed: structural/identity checks plus the relaxed gameplay subset.
   passthrough (experimental): relaxed, and every remaining custom gameplay
   refusal is logged and passed to the original multiplayer code instead.
   Packet framing, buffer bounds, memory access, actor identity and ownership
   checks are unchanged in every mode. */
#ifndef XCX_COOP_NATIVE_ADMISSION_H
#define XCX_COOP_NATIVE_ADMISSION_H
#include <string.h>
#include "cfg.h"
static inline int xcx_native_admission_relaxed(void) {
    const char *v = cfg_get("XCX_NATIVE_ADMISSION");
    return v && (!strcmp(v, "relaxed") || !strcmp(v, "passthrough"));
}
static inline int xcx_native_passthrough(void) {
    const char *v = cfg_get("XCX_NATIVE_ADMISSION");
    return v && !strcmp(v, "passthrough");
}
/* In passthrough: log one overridden gameplay refusal (rate limited per call
   site through *reports) and return 1 so the caller admits. Otherwise 0. */
#ifndef XCX_NATIVE_ADMISSION_PURE
void rt_log(const char *format, ...);
static inline int xcx_native_passthrough_note(unsigned *reports, const char *where, const char *why) {
    if (!xcx_native_passthrough()) return 0;
    if (*reports < 64 || !(*reports & 1023)) rt_log("native passthrough: %s refusal overridden: %s (count %u)", where, why ? why : "unspecified", *reports + 1);
    (*reports)++;
    return 1;
}
#endif
#endif
