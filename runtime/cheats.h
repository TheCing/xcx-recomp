// Cheats in the Atmosphere format (docs/cheats.md): the port's built-in ones and each mod folder's
// cheats/<build id>.txt. Cheats that change data run 12 times a second on a thread of their own, in the interpreter
// of cheat_vm.c; cheats that change code were built into the game by the setup (tools/cheats.py) as patch sets, which
// switching them on or off flips (runtime/cheats.c).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "cheat_vm.h"

typedef struct {
    const char *source;   // the mod folder's name, or CHEATS_BUILTIN
    const char *name;
    int enabled, master;
    CheatState state;
    uint64_t refused;     // writes the cheat aimed at memory that cannot be written
    uint32_t buttons;     // a patched cheat that acts only while these buttons are held (nn::hid bits), else 0
    const char *note;     // CHEAT_UNSUPPORTED: why, from the setup ("" none)
    int session;          // on until the next start only: off again when the game starts next
} CheatRow;

#define CHEATS_BUILTIN "Built-in"

// Reads the cheats and starts their thread. Called once the game's modules are loaded.
void cheats_start(void);
int cheats_active(void);   // cheats are on and at least one is switched on (or a master code runs)
// The buttons the game was handed this poll (nn::hid bits), for the cheats that wait for a button.
void cheats_keys(uint64_t buttons);
// 1 while a switched-on cheat acts on all of these buttons held at once (nn::hid bits). input.c then leaves the chord
// to the game and the cheat instead of taking it for its own (L+R+ZL+ZR, the Quit Game prompt).
int cheats_wait_for(uint64_t buttons);

// For the menu, from its thread. The rows stay valid until cheats_reload.
int cheats_count(void);
CheatRow cheats_row(int i);
void cheats_set(int i, int on);   // kept in cheats-enabled.txt of the mods folder; on switches off its clashes
// A switched-on cheat on until the next start only (session 1), or on for good (0). Kept in cheats-enabled.txt; the
// next start switches the marked ones off. Switching a cheat on or off clears its mark.
void cheats_set_session(int i, int session);
int cheats_on_count(void);   // cheats the menu shows as On (master codes and cheats that can't run left out)
int cheats_all_off(void);    // switches all of those off; returns how many
// The cheats that change the same code as one of the nrows rows (at most CHEATS_CLASH_ROWS), other than those rows, so
// that only one of them can be on (tools/cheats.py clashes): "name, name" in out, "mod: name" for a cheat of another
// source than the first row's, each once and in list order. Returns how many; *shown is how many fit in out, so the
// caller can say how many more there are.
enum { CHEATS_CLASH_ROWS = 16 };
int cheats_clash_names(const int *rows, int nrows, char *out, size_t cap, int *shown);
void cheats_reload(void);         // reads the cheat files again
const char *cheats_build_id(void);   // 16 hex digits, "" when main was not read
int cheats_other_builds(void);       // mod folders whose cheat files are all for another build
