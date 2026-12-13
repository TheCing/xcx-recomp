"""Mod state: game flags and survey reward marks that belong to mods, kept outside the save, for the verified XCX DE
2.0.0 main.

The game reads and writes its flags through one test and one set function (w0 = flag type, w1 = flag id):
  main+0xc96d0  test: returns the value in w0
  main+0xc94a0  set: w2 = value, w3 = notify; leaves the old value in x8
At the entry of each the generated C asks runtime/mod_state.c first; for an id in the mods' range it answers from the
mod state and returns, so the game's flag storage is never read or written for it.

The survey reward grant (main+0x561b90) keeps a claimed mark per reward row in a 320-bit block of the save, indexed by
the row's flag_index (SEG_ExploreReward). Two sites:
  main+0x561cd0  ldr w8, [x24, x27, lsl #2]   the word holding the row's mark (x0 = flag_index, w23 = its bit)
  main+0x561f78  orr w9, w9, w23              the word with the mark set, stored to [x24, x8] next
After each the generated C passes the word through runtime/mod_state.c: for a row in the mods' range the test answers
from the mod state and the claim keeps the game's word as it was, so the block is never changed for mod rows. (For a
mod row the game still stores back, unchanged, the word its index would select: x24 + (flag_index >> 5) * 4, 4 to 8
KiB past the 40-byte block, other save data. The claim gets that word's address and reads it as its last step, after
its own bookkeeping, so the store that follows writes back what the word holds at that moment. That is the same
unlocked read, change and store the game does on its own block for its own rows, from its load at 0x561cd0 to the
store at 0x561f7c, with the read moved next to the store, so the hook opens no window the game's own claim doesn't
have.) The grant's entry (main+0x561b90) forgets the row the last grant tested.

The Collectopedia keeps two 1-bit flags by arithmetic: "registered" = 8555 + the ITM_CollectList row (rows 1-300 in
the game's data) and "reward paid" = 8855 + the collepediareward row (rows 1-115). The ranges touch, so a mod's
collectible row 301 would be reward row 1's flag and a mod's reward row 116 a game flag outside both. Each site that
forms such an id is an add right before the flag test or set (or the register it fills is passed to it); after the
add the generated C passes the id through runtime/mod_state.c, which leaves the game's rows alone and turns a mod
row into an id past 0xFFFF that only the mod state answers (MOD_COLLECT_FLAG, MOD_COLLECT_REWARD in mod_state.h):
  registered (base 8555 in a register, the row in another): main+0x40ef14 (a collectible picked by category),
    main+0x6571dc (a count for another screen), the Collectopedia menu's 0x790560, 0x7917f4, 0x791c7c (the set when
    an item is registered), 0x792110, 0x792214, 0x792314 (the "whole line registered" scans), 0x792920, 0x792d10,
    0x793518, 0x793704
  reward paid: main+0x79204c, 0x792084, 0x7921a0 (w23 = 8856 + the 0-based row main+0x792d50 found), 0x7922a4 (w22),
    0x7923bc (w1 = 8857 + a 0-based count). main+0x792394 tests reward row 1 by a constant and needs nothing.
Two of those are the game's checks over all of its rows, where a mod's row must not count (the player's decision:
the game's own rewards keep their thresholds): main+0x792214, "every row of a category registered" (the reward for a
category on every continent), and main+0x7923bc, "every reward paid" (it unlocks achievement 197). There a mod row
reads as registered or paid (MOD_COLLECT_SET), so it never holds them back.
"""
import re

BUILD = 'ec4ed46bbc4a9ebbe7ce0af7a4a8ebbc09e5724a'
SHA256 = '0a9dbf1f3816dd0fab0a08883d538c74d9b9fd7d939cb29aaf0947d71a201026'
FLAG_GET = 0xc96d0
FLAG_SET = 0xc94a0
GRANT = 0x561b90
CLAIM_STORE = 0x561f7c
ENTRIES = {FLAG_GET: 'if (mod_flag_get(c)) return;',
           FLAG_SET: 'if (mod_flag_set(c)) return;',
           GRANT: 'mod_reward_begin();'}
AFTER = {0x561cd0: 'c->x[8] = mod_reward_test(c->x[0], c->x[8], c->x[23]);',
         0x561f78: 'c->x[9] = mod_reward_claim(c->x[9], c->x[24] + c->x[8]);'}
# The Collectopedia's flag ids (docstring): the add's destination register at each site, and its instruction word.
COLLECT_REGISTERED = {0x40ef14: (1, 0x0b1b02a1),   # add w1, w21, w27
                      0x6571dc: (1, 0x0b080261),   # add w1, w19, w8
                      0x790560: (1, 0x0b080261),   # add w1, w19, w8
                      0x7917f4: (1, 0x0b080281),   # add w1, w20, w8
                      0x791c7c: (1, 0x0b080281),   # add w1, w20, w8
                      0x792110: (1, 0x0b1c0301),   # add w1, w24, w28
                      0x792314: (1, 0x0b1a02e1),   # add w1, w23, w26
                      0x792920: (1, 0x0b080281),   # add w1, w20, w8
                      0x792d10: (1, 0x0b080281),   # add w1, w20, w8
                      0x793518: (1, 0x0b080121),   # add w1, w9, w8
                      0x793704: (1, 0x0b080261)}   # add w1, w19, w8
COLLECT_REWARD = {0x79204c: (23, 0x0b080017),      # add w23, w0, w8
                  0x792084: (23, 0x0b080017),      # add w23, w0, w8
                  0x7921a0: (23, 0x0b080017),      # add w23, w0, w8
                  0x7922a4: (22, 0x0b080016)}      # add w22, w0, w8
# the game's checks over all its rows (docstring): a mod row reads as set there
COLLECT_GAME_ONLY = {0x792214: ('mod_collect_flag_game_only', 0x0b1b0301),          # add w1, w24, w27
                     0x7923bc: ('mod_collect_reward_flag_game_only', 0x0b1502c1)}   # add w1, w22, w21
for _site, (_reg, _word) in COLLECT_REGISTERED.items():
    AFTER[_site] = f'c->x[{_reg}] = mod_collect_flag(c->x[{_reg}]);'
for _site, (_reg, _word) in COLLECT_REWARD.items():
    AFTER[_site] = f'c->x[{_reg}] = mod_collect_reward_flag(c->x[{_reg}]);'
for _site, (_fn, _word) in COLLECT_GAME_ONLY.items():
    AFTER[_site] = f'c->x[1] = {_fn}(c->x[1]);'
# The runtime functions these hooks call ("mod_flag_get(", ...), from their lines: a chunk that calls one includes
# mod_state.h. By name, as the register planner rewrites the arguments (c->x[8] becomes a local) in the emitted text.
CALLS = tuple(sorted({f + '(' for line in (*ENTRIES.values(), *AFTER.values())
                      for f in re.findall(r'\b(mod_\w+)\(', line)}))
WORDS = {FLAG_GET: 0xf000f649,   # adrp x9, <the flag tables' page>: the first instruction of both functions
         FLAG_SET: 0xf000f649,
         GRANT: 0xd10383ff,      # sub sp, sp, #0xe0
         0x561cd0: 0xb87b7b08,   # ldr w8, [x24, x27, lsl #2]
         0x561f78: 0x2a170129,   # orr w9, w9, w23
         CLAIM_STORE: 0xb8286b09}   # str w9, [x24, x8]: the claim's store reads x24 + x8 as the hook does
WORDS.update({site: word for site, (_reg, word) in (*COLLECT_REGISTERED.items(), *COLLECT_REWARD.items(),
                                                    *COLLECT_GAME_ONLY.items())})


def verified(mod):
    if mod.name != 'main' or mod.nso.build_id != BUILD:
        return False
    if mod.nso.source_sha256 != SHA256 or mod.base != 0x7000000000:
        raise ValueError('mod state: build identity mismatch')
    for offset, word in WORDS.items():
        if mod.word(mod.base + offset) != word:
            raise ValueError(f'mod state: instruction mismatch at main+{offset:#x}')
    return True


def entry(mod, address):
    """C to run at the entry of the function at address, or None."""
    return ENTRIES.get(address - mod.base)


def after(mod, address):
    """C to run after the instruction at address, or None."""
    return AFTER.get(address - mod.base)


def validate_patches(table):
    """Refuses an instruction patch where it would break a hook. At a patched site the generator emits the patch and no
    after hook, not even while the patch's set is off, so an after site would stop keeping mod rows' reward or
    Collectopedia marks without a word. The claim's store right behind the claim's after site must stay the store that
    hook works for. The entry hooks are emitted ahead of the function's first instruction whether it is patched or not,
    so a patch there is fine."""
    for off in table.sites.get('main', {}):
        if off in AFTER or off == CLAIM_STORE:
            raise ValueError(f'Mod state: patch at the hooked site main+{off:#x}')
