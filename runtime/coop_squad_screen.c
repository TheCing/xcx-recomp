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

   The host's address goes through the same screens. The host's details screen shows it as a passcode with
   hyphens for dots (100-64-0-1, and -port after it when the port is not 27880): the launcher finds it and
   gives it in native_net_address; the field holds six characters, so the game copies it to the clipboard and
   the field says so. The guest types it into Play in Private Squad, and the session thread calls the host
   there (xcx_coop_squad_peer). Text that is no address leaves the launcher's native_net_peer in place, when
   the launcher gave one. The password still comes from the launcher.

   The state here is not in a coop_native_*.c file on purpose: those files' static variables are put back after
   every session (runtime/session_state.c), and what the player chose has to outlive the session it ended. */
#include "coop_squad_screen.h"
#include "coop_native_net.h"
#include "cfg.h"
#include "host.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static int role;                  /* 1 host, 2 guest; 0: not online co-op, nothing registered */
static atomic_int begun, left, leave_pending;
static atomic_uint pending_wait;  /* the guest's open join wait, answered from the session thread */
static atomic_int ext_on;         /* what online_ext_session was last told */
static atomic_int ending;         /* the last session is still being undone: a card waits for nothing yet */
static atomic_ullong pending_ms;  /* when that wait began */
static const char *shown;         /* the status last accepted by the details screen */
static uint64_t shown_ms;
/* The host's address the guest typed, as "a.b.c.d:port" for the session thread; peer_generation grows with
   each one, after the text is written. */
static char peer_text[32];
static atomic_uint peer_generation;
static atomic_flag peer_lock = ATOMIC_FLAG_INIT;
enum { DEFAULT_PORT = 27880, NO_ANSWER_MS = 18000 };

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
/* An address as the passcode field takes it: four numbers 0 to 255 and an optional port, joined by hyphens.
   Written as "a.b.c.d:port" into out; 0 when the text is no address. */
static int typed_address(const char *text, char *out, size_t size) {
    unsigned part[5], count = 0;
    const char *p = text;
    while (count < 5) {
        unsigned value = 0, digits = 0;
        while (*p >= '0' && *p <= '9') { value = value * 10 + (unsigned)(*p++ - '0'); if (++digits > 5) return 0; }
        if (!digits) return 0;
        part[count++] = value;
        if (*p != '-') break;
        p++;
    }
    if (*p || count < 4) return 0;
    for (unsigned i = 0; i < 4; i++) if (part[i] > 255) return 0;
    unsigned port = count == 5 ? part[4] : DEFAULT_PORT;
    if (!port || port > 65535) return 0;
    snprintf(out, size, "%u.%u.%u.%u:%u", part[0], part[1], part[2], part[3], port);
    return 1;
}
int xcx_coop_squad_peer(unsigned *generation, char *text, size_t size) {
    unsigned now = atomic_load(&peer_generation);
    if (now == *generation) return 0;
    while (atomic_flag_test_and_set(&peer_lock)) {}
    snprintf(text, size, "%s", peer_text);
    now = atomic_load(&peer_generation);
    atomic_flag_clear(&peer_lock);
    *generation = now;
    return 1;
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
    /* The address the launcher found for this computer; no passcode when it gave none or it is not passcode-shaped. */
    const char *address = cfg_get("XCX_NATIVE_NET_ADDRESS");
    char check[32];
    if (!address || !typed_address(address, check, sizeof check)) address = NULL;
    else snprintf(passcode, (size_t)cap, "%s", address);
    OnlineAddonDetails details = {.passcode = address, .field = address ? "copied" : NULL, .mode = ONLINE_ADDON_MODE_CREATED,
                                  .label = "Co-op", .status = atomic_load(&ext_on) ? "2 / 2" : "waiting"};
    if (wait && online_addon_report_details(wait, &details)) return 2;
    return 1;
}
static int join(const char *passcode) {
    if (!*passcode && atomic_load(&ext_on)) return 1;   /* the session is up: the in-squad screen */
    if (role != 2) return refuse("This game hosts: choose Create Private Squad.");
    if (atomic_load(&ending)) return refuse(still_ending);
    char address[32];
    if (typed_address(passcode, address, sizeof address)) {
        while (atomic_flag_test_and_set(&peer_lock)) {}
        snprintf(peer_text, sizeof peer_text, "%s", address);
        atomic_fetch_add(&peer_generation, 1);
        atomic_flag_clear(&peer_lock);
        rt_log("co-op squad screen: the host's address was typed; the session calls it");
    } else {
        const char *peer = cfg_get("XCX_NATIVE_NET_PEER");
        if (!peer || !*peer) return refuse("Type the address the host's screen shows,\nlike 100-64-0-1.");
        rt_log("co-op squad screen: the typed text is no address; the launcher's host address stays");
    }
    choose("Play in Private Squad");
    unsigned wait = online_addon_wait();
    if (!wait) return 0;
    atomic_store(&pending_ms, plat_now_ms());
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
    } else if (wait && (link == XCX_NATIVE_NET_REFUSED || plat_now_ms() - atomic_load(&pending_ms) >= NO_ANSWER_MS)) {
        /* Our words before the game's own 20 s failure; the attempt ends as at that timeout, with a leave. */
        if (atomic_compare_exchange_strong(&pending_wait, &wait, 0)) {
            (void)online_addon_report(wait, ONLINE_ADDON_FAILED, link == XCX_NATIVE_NET_REFUSED ? "The host refused the password."
                                                               : "No answer from the host at that address.\nCheck it and the password.");
            leave();
        }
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
