/* V262: the guest takes the game clock and the weather from the host.

   What the original does (read in the image, 2026-11-23):
   - Time. The game's set-time routine 0xed8b0(hour, minute, flag) sends the
     session message 0xd (two u16) to every peer when its flag is set, a
     session is ready and this game is the host (0xeda60..0xedaa4, broadcast
     0x456bd8). The receiver's message handler 0x44266c, case 0xd (0x442708),
     calls 0xed8b0(hour, minute, 0). The clock itself is the float at
     *(0x1d56048) + 0x30: 1800 per hour, 30 per minute (getter 0x1e7e34,
     setter 0x1e7c50).
   - Weather. The weather manager is *(0x1df5970). Its lottery does not run on
     a game that is in a session and is not the host (0xe42a4..0xe42bc,
     0xe45cc..0xe45e4). The host's weather routine 0xe2964 sends message 0x28
     (area, weather row, weather type, duration) when it changes the weather
     (0xe2a3c..0xe2a88); the receiver's case 0x28 (0x442f30), on a game that
     is not the host, calls 0xe4110(manager, area, row, type, duration), which
     applies the type with 0xe39c0 and uses neither area nor row. The current
     type is the word at *(manager + 0x18) + 0xc (written by 0xe39c0).
   Both messages are category-1 records in the session's message pool. The
   original sends that pool only while its "mission running" switch
   (controller + 0x10e9) is set; in the open world it is clear and this
   adapter's drains forward action records only, so neither message leaves
   the host. The guest's lottery is off all the same, which is why its
   weather stayed as loaded from its own save.

   What the adapter does: the host's clock minute and weather type travel as
   state with the transport heartbeat, and the guest applies them with the
   same two original routines the original's own handlers call. The original
   mission sets both once at its start for players who load the same
   mission; two different saves that stay together for hours need the state
   repeated, so it is compared on every tick and applied only when it
   differs. */
#ifndef XCX_COOP_NATIVE_ENVIRONMENT_H
#define XCX_COOP_NATIVE_ENVIRONMENT_H
#include "cpu.h"
#include "coop_native_session_transport.h"
#include <stdint.h>

enum {
    XCX_ENVIRONMENT_DAY_MINUTES=1440,
    /* Two clocks that run at the same rate differ by one minute around every
       minute boundary; a set-time call there would run the game's time
       listeners every game minute. A difference of two is a real one. */
    XCX_ENVIRONMENT_MINUTE_TOLERANCE=2,
    /* Spacing of repeated apply calls while a value still differs (a game
       that is loading leaves both routines without effect). */
    XCX_ENVIRONMENT_RETRY_MS=1000
};

/* Pure: the minute of the day for the clock float, or -1 when it is not a
   time of day. */
static inline int xcx_native_environment_minute(float clock) {
    if(!(clock>=0.0f) || !(clock<43200.0f))return -1;
    return (int)(clock/30.0f)%XCX_ENVIRONMENT_DAY_MINUTES;
}
/* Pure: 1 when the guest's minute is to be set to the host's (distance
   around midnight of XCX_ENVIRONMENT_MINUTE_TOLERANCE or more). */
static inline int xcx_native_environment_time_differs(unsigned host,unsigned guest) {
    if(host>=XCX_ENVIRONMENT_DAY_MINUTES || guest>=XCX_ENVIRONMENT_DAY_MINUTES)return 0;
    unsigned d=host>guest?host-guest:guest-host;
    if(d>XCX_ENVIRONMENT_DAY_MINUTES/2)d=XCX_ENVIRONMENT_DAY_MINUTES-d;
    return d>=XCX_ENVIRONMENT_MINUTE_TOLERANCE;
}
/* Pure: 1 when the guest's weather type is to be set to the host's. Type 0
   is "no weather entry yet" on either game and is never applied. */
static inline int xcx_native_environment_weather_differs(unsigned host,unsigned guest) {
    return host && host!=guest;
}

/* Session tick (from world follow). area_class: this game's settled area
   class, 0 while unsettled; nothing is read or applied then. */
void xcx_native_environment_tick(Cpu *c,XcxNativeSessionTransport *t,unsigned role,unsigned area_class);
#endif
