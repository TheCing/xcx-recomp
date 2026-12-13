/* Online co-op from the game's own squad screen.

   The launcher's small window used to be the only way to begin and end an online session: Begin created the
   connect file (coop_native_session.c xcx_opening_offline_tick), End wrote "disconnect=1" to the control file
   and Connect Again emptied it (online_control, online_disconnected). This file registers co-op as the Online
   add-on (docs/sim-online/coop.md, "The registration call"), so the same three steps come from the game's own
   screens, drawn and navigated by the game (WarpedEdge's squad screen hooks, runtime/native_ui_adapter.c):

   - Create Private Squad (the host) and Play in Private Squad (the guest) give the opening permission and
     allow another session after a Leave. The host's details screen opens at once; the guest's opens when the
     link to the host is up, or the game's failure window shows our words (wrong password, 20 s without an
     answer).
   - The details screen's Leave ends the session the ordinary way and no new one starts until a card is chosen
     again. A guest's join that times out leaves the same way.
   - The details screen's status shows the link: waiting (host), calling (guest), linked, then 2 / 2 once the
     game's own session has both players. While it has, online_ext_session(1) tells the Online routing that
     the add-on's session is on, so the Online menu's rows the squad screen hooks name enable and a later Play
     in Private Squad shows the in-squad screen.

   What is typed into Play in Private Squad is not used yet: the host's address and the password still come
   from the launcher. The files and buttons of the launcher keep working beside this.

   The state here is not in a coop_native_*.c file on purpose: those files' static variables are put back after
   every session (runtime/session_state.c), and what the player chose has to outlive the session it ended. */
#include "coop_squad_screen.h"
#include "coop_native_net.h"
#include "cfg.h"
#include "host.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>

static int role;                  /* 1 host, 2 guest; 0: not online co-op, nothing registered */
static atomic_int begun, left, leave_pending;
static atomic_uint pending_wait;  /* the guest's open join wait, answered from the session thread */
static atomic_int ext_on;         /* what online_ext_session was last told */
static atomic_int ending;         /* the last session is still being undone: a card waits for nothing yet */
static const char *shown;         /* the status last accepted by the details screen */
static uint64_t shown_ms;

int xcx_coop_squad_begun(void) { return atomic_load(&begun); }
int xcx_coop_squad_left(void) { return atomic_load(&left); }
int xcx_coop_squad_take_leave(void) { return atomic_exchange(&leave_pending, 0); }

/* A card the player chose: the session may begin, and begin again after a Leave. */
static void choose(const char *card) {
    atomic_store(&leave_pending, 0);
    int was_left = atomic_exchange(&left, 0);
    if (!atomic_exchange(&begun, 1)) rt_log("co-op squad screen: %s chosen; multiplayer may activate", card);
    else if (was_left) rt_log("co-op squad screen: %s chosen again; another session may start", card);
    else rt_log("co-op squad screen: %s chosen; the session goes on", card);
}
/* The guest's wait failed at once (the wrong card): the game's failure window with our words. */
static int refuse(const char *text) {
    unsigned wait = online_addon_wait();
    if (!wait || !online_addon_report(wait, ONLINE_ADDON_FAILED, text)) return 0;
    return 2;
}
/* After a session ends, each game rebuilds its own world (coop_native_session.c after_session), and that waits for
   the player to stand in the world: not in this menu. A card chosen before then would wait the whole 20 s. */
static const char still_ending[] = "The last session is still ending.\nLeave this menu, wait, then try again.";
static int create(char *passcode, int cap) {
    (void)cap;
    passcode[0] = 0;
    if (role != 1) return refuse("This game joins the host: choose Play in Private Squad.");
    if (atomic_load(&ending)) return refuse(still_ending);
    choose("Create Private Squad");
    unsigned wait = online_addon_wait();
    OnlineAddonDetails details = {.mode = ONLINE_ADDON_MODE_CREATED, .label = "Co-op", .status = atomic_load(&ext_on) ? "2 / 2" : "waiting"};
    if (wait && online_addon_report_details(wait, &details)) return 2;
    return 1;
}
static int join(const char *passcode) {
    if (!*passcode && atomic_load(&ext_on)) return 1;   /* the session is up: the in-squad screen */
    if (role != 2) return refuse("This game hosts: choose Create Private Squad.");
    if (atomic_load(&ending)) return refuse(still_ending);
    choose("Play in Private Squad");
    unsigned wait = online_addon_wait();
    if (!wait) return 0;
    atomic_store(&pending_wait, wait);   /* answered by xcx_coop_squad_progress once the link is up */
    return 2;
}
static void leave(void) {
    atomic_store(&pending_wait, 0);
    atomic_store(&left, 1);
    atomic_store(&leave_pending, 1);
    rt_log("co-op squad screen: the player left; the session ends and none starts until a card is chosen again");
}

void xcx_coop_squad_progress(unsigned link, unsigned participants, int open, int undoing) {
    if (!role) return;
    atomic_store(&ending, undoing);
    int on = open && participants >= 2;
    if (on != atomic_load(&ext_on)) {
        atomic_store(&ext_on, on);
        online_ext_session(on);
    }
    unsigned wait = atomic_load(&pending_wait);
    if (wait && (link == XCX_NATIVE_NET_ESTABLISHED || on)) {
        if (atomic_compare_exchange_strong(&pending_wait, &wait, 0)) {
            OnlineAddonDetails details = {.mode = ONLINE_ADDON_MODE_JOINED, .label = "Co-op", .status = on ? "2 / 2" : "linked"};
            if (online_addon_report_details(wait, &details)) rt_log("co-op squad screen: linked to the host; the join is answered");
        }
    } else if (wait && link == XCX_NATIVE_NET_REFUSED) {
        if (atomic_compare_exchange_strong(&pending_wait, &wait, 0))
            (void)online_addon_report(wait, ONLINE_ADDON_FAILED, "The host refused the password.");
    }
    const char *status = !open ? "ended" : on ? "2 / 2" : link == XCX_NATIVE_NET_ESTABLISHED ? "linked"
                       : link == XCX_NATIVE_NET_LISTENING ? "waiting" : "calling";
    uint64_t now = plat_now_ms();
    /* The screen takes a status only while it is open, so the same text is offered again once a second. */
    if (status != shown || now - shown_ms >= 1000) {
        shown_ms = now;
        shown = online_addon_details_status(status) ? status : NULL;
    }
}

void rt_coop_squad_screen_register(void) {
    const char *net = cfg_get("XCX_NATIVE_NET"), *session = cfg_get("XCX_NATIVE_SESSION");
    if (!net || strcmp(net, "online") || !session) return;
    role = !strcmp(session, "host") ? 1 : !strcmp(session, "guest") ? 2 : 0;
    if (!role) return;
    static const OnlineAddon addon = {
        .size = sizeof(OnlineAddon), .name = "online co-op", .options = 1u << OPT_CREATE | 1u << OPT_PASSCODE,
        .create = create, .join = join, .leave = leave, .flags = ONLINE_ADDON_DETAILS,
    };
    if (!online_addon_register(&addon)) {
        role = 0;
        rt_log("co-op squad screen: the Online add-on was not accepted; Begin and End stay in the launcher");
        return;
    }
    rt_log("co-op squad screen: registered as the %s; with Online mode Co-op, %s in the Online menu begins online co-op",
        role == 1 ? "host" : "guest", role == 1 ? "Create Private Squad" : "Play in Private Squad");
}
