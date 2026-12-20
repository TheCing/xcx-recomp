/* Online co-op: what "Request fast travel" shows the player, with the game's own widgets (coop_travel_request_ui.c).

   Three pieces, each the game's own and drawn by the game:
   - a choice window in the field or over a menu, with our text and our button labels, whose answer is polled;
   - a toast with our text;
   - the map screen's Fast Travel held at the moment the player confirms it, behind a choice "alone, with the party
     or not at all".
   The network side (who is asked, who travels) is not here: it polls xcx_coop_travel_ui_party_choice and uses the
   window and the toast.

   Every function is for the game thread only: the session's tick (coop_native_world_follow.c) or a hook. There is
   one window for the whole game (the game has one dialog holder), so one question at a time. */
#ifndef XCX_COOP_TRAVEL_REQUEST_UI_H
#define XCX_COOP_TRAVEL_REQUEST_UI_H
#include "cpu.h"
#include <stddef.h>

enum { XCX_TRAVEL_UI_TEXT_MAX = 159, XCX_TRAVEL_UI_LABEL_MAX = 31, XCX_TRAVEL_UI_TOAST_MAX = 46 };

/* What xcx_coop_travel_ui_answer returns. */
enum {
    XCX_TRAVEL_UI_NONE,     /* no window of ours is open and no answer waits */
    XCX_TRAVEL_UI_OPEN,     /* the window is up, the player has not answered */
    XCX_TRAVEL_UI_FIRST,    /* the first button (the "yes" of a yes/no question) */
    XCX_TRAVEL_UI_SECOND,   /* the second button (the "no") */
    XCX_TRAVEL_UI_BACK      /* closed with B */
};

/* Opens the game's choice window with `text` (printable ASCII and '\n', at most XCX_TRAVEL_UI_TEXT_MAX characters)
   and two buttons labelled `first` and `second` (at most XCX_TRAVEL_UI_LABEL_MAX characters each). The cursor starts
   on the first button. 1 when the window was requested; 0 when it was not: a window of ours is still open (also the
   map's choice below), the texts are not valid, or the game has no message manager yet. */
int xcx_coop_travel_ui_ask(Cpu *c, const char *text, const char *first, const char *second);
/* The state of the window xcx_coop_travel_ui_ask opened. An answer (FIRST, SECOND, BACK) is returned once; the
   window is closed by the game and the next call returns NONE. */
int xcx_coop_travel_ui_answer(Cpu *c);
/* Closes the window xcx_coop_travel_ui_ask opened without an answer (the request was withdrawn). Nothing happens
   when none is open. */
void xcx_coop_travel_ui_withdraw(Cpu *c);

/* Shows the game's toast with `text` (printable ASCII on one line, at most XCX_TRAVEL_UI_TOAST_MAX characters; the
   limit is the game's own row the text borrows). 1 shown; 0 when an earlier toast of ours still shows, try again in
   a later tick; -1 when it cannot be shown at all (the text, the language of the game's tables, no manager). */
int xcx_coop_travel_ui_toast(Cpu *c, const char *text);

/* Hook at the entry of the map screen's Fast Travel action, main+0x7bb5a4(action object, destination)
   (recomp/coop_hooks.py). While the session's tick runs and the travel is available, the action is held: the
   choice window opens and the action answers "nothing happened" to the map. The tick then follows the answer:
   alone runs the held action (the original's travel, the map closes as always), with the party drops it and
   reports the destination below, B or Cancel drops it. Returns 1 when the call was answered here. */
int xcx_coop_travel_ui_map_confirm(Cpu *c);
/* 1, once, after the player picked "with the party" on the map: *destination is the fast travel destination id the
   map handed to its action (the argument of the original warp main+0x128bc0). The map is still open. */
int xcx_coop_travel_ui_party_choice(unsigned *destination);
/* Runs this game's own fast travel to `destination` now, as the map does it: through the held map action when the
   map that asked is still open (the map closes as after any fast travel), else the original's availability check
   and warp, main+0x562ba8. 1 when the original says the travel began, 0 when it refused or the destination is not
   1 to 65535. */
int xcx_coop_travel_ui_travel(Cpu *c, unsigned destination);

/* As xcx_coop_travel_ui_travel, but only through the held map action: 1 when the map that asked for `destination` is
   still open and its own travel began (the map closes as after any fast travel); 0 otherwise, nothing done. */
int xcx_coop_travel_ui_travel_held(Cpu *c, unsigned destination);

/* The name of a fast travel destination as the game's map shows it ("FN Site 102"), from the game's own tables.
   1 and the name in out, when it is printable ASCII that fits; 0 and an empty out otherwise. Game thread. */
int xcx_coop_travel_ui_place_name(Cpu *c, unsigned destination, char *out, size_t cap);
/* This game's player's name (the avatar's), with the same rules. Any thread. */
int xcx_coop_travel_ui_own_name(char *out, size_t cap);

/* Hook at the entry of the menus' two pad readers the game's choice window uses, main+0x40b93c and main+0x40ba84
   (recomp/coop_hooks.py). While a window of ours is up the game itself gets no input (runtime/input.c input_lease),
   so the map, the field and the player's character under the window stay as they are, and the window's own two
   reads are answered here from the pad (coop_travel_request_ui.c, "the pad while the window is up"). Returns 1 when
   it answered; every other call runs the original. */
int xcx_coop_travel_ui_pad_reader(Cpu *c);

/* Once per session update (coop_native_world_follow.c xcx_native_world_follow_tick): follows the map's choice
   window, puts the toast's row back, and reads the test lines (coop_travel_request_ui.c, "Test aid"). */
void xcx_coop_travel_ui_tick(Cpu *c, unsigned role);
#endif
