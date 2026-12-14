/* Online co-op from the game's own squad screen (coop_squad_screen.c): the Online menu's Create Private Squad,
   Play in Private Squad and the details screen's Leave take the place of the launcher's Begin, End and Connect
   Again buttons. The session thread (coop_native_session.c) asks what the player chose and tells this file how
   the session is going. */
#ifndef XCX_COOP_SQUAD_SCREEN_H
#define XCX_COOP_SQUAD_SCREEN_H
#include <stddef.h>

/* At start, before the Online mode is applied (rt_boot, before sim_online_init): registers co-op as the Online
   add-on when this game plays online co-op (native_net = online, native_session host or guest). */
void rt_coop_squad_screen_register(void);
/* 1 once the player chose Create Private Squad (host) or Play in Private Squad (guest): the game may activate
   multiplayer, as the launcher's connect file allows it. Stays 1. */
int xcx_coop_squad_begun(void);
/* 1 from the details screen's Leave (or a join that timed out) until the player chooses a card again: no new
   session starts meanwhile, as after the launcher's End. */
int xcx_coop_squad_left(void);
/* 1 once for each Leave: the session thread closes the session. */
int xcx_coop_squad_take_leave(void);
/* The host's address the guest typed into Play in Private Squad, once for each one typed: 1 with "a.b.c.d:port" in
   text when another came since *generation (which is then updated), 0 when none did. */
int xcx_coop_squad_peer(unsigned *generation, char *text, size_t size);
/* The session thread, each controller tick while online co-op is on: the link's state (XCX_NATIVE_NET_*), the
   session's participant count, whether the session is open (not closing or closed) and whether an ended session
   is still being undone (its world not rebuilt yet: no new session can begin). */
void xcx_coop_squad_progress(unsigned link_state, unsigned participants, int open, int ending);

#endif
