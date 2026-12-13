"""tools/cheats.py: a code cave that adds a constant to a stored float each run gets the frame rate's step.

Moon Jump's cave adds 3.0 to the leader's height each time the code it hooks runs, a fixed number of times a frame:
written for the console's 30 fps, it would push faster at a higher frame rate. convert() multiplies such a constant by
the patch page's 30 / frame rate. The caves here are hand-assembled; a small stand-in for main holds the
hooked instruction, so no game files are read.
"""
import struct
import sys
import types
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
try:
    import lz4.block  # noqa: F401  (recomp/nso.py reads NSOs with it; these tests never do)
except ImportError:
    lz4 = types.ModuleType('lz4')
    lz4.block = types.ModuleType('lz4.block')
    sys.modules['lz4'], sys.modules['lz4.block'] = lz4, lz4.block
import cheats  # noqa: E402
from lifter import Lifter  # noqa: E402

SITE = 0x1000          # the hooked instruction
CAVE = 0x2000          # past the stand-in's image: read as zeros, so a cave
HOOKED = 0xBD40942A    # ldr s10, [x1, #0x94]
THREE = 0x40400000     # 3.0f
PACE = ['str q16, [sp, #-32]!', 'str x9, [sp, #16]', '@page:x9', 'ldr s16, [x9, #0x4c]']


def stand_in():
    m = cheats.Main.__new__(cheats.Main)
    image = bytearray(CAVE)
    struct.pack_into('<I', image, SITE, HOOKED)
    m.image, m.text, m.code_end = bytes(image), (0, CAVE), CAVE
    m.lifter = Lifter(cheats.BASE, 'c')
    return m


def bl(frm, to):
    return 0x94000000 | ((to - frm) >> 2) & 0x3FFFFFF


def ldr_lit(rt, frm, to):   # ldr s<rt>, <label>
    return 0x1C000000 | ((to - frm) >> 2 & 0x7FFFF) << 5 | rt


def cave(words):
    """The writes of a cheat whose hook at SITE calls a cave of these words; a word 'lit' is the literal load of the
    3.0 that follows the cave's ret."""
    n = len(words)
    w = {SITE: bl(SITE, CAVE)}
    for i, x in enumerate(words):
        w[CAVE + 4 * i] = ldr_lit(3, CAVE + 4 * i, CAVE + 4 * n) if x == 'lit' else x
    w[CAVE + 4 * n] = THREE
    return w


class Pace(unittest.TestCase):
    def site(self, words):
        return cheats.convert(stand_in(), cave(words))[SITE]

    def text(self, repl):
        import capstone
        md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
        out = []
        for w in repl:
            if isinstance(w, str):
                out.append(w)
                continue
            d = next(md.disasm(struct.pack('<I', w if isinstance(w, int) else w[1]), cheats.BASE + SITE))
            out.append(f'{d.mnemonic} {d.op_str}'.replace('#-0x20', '#-32').replace('#0x20', '#32').replace('#0x10', '#16'))
        return out

    def test_moon_jump_is_scaled(self):
        # Moon Jump (on foot): ldr s10, [x1, #0x94]; ldr s3, =3.0; fadd s10, s10, s3; str s10, [x1, #0x94]; ret
        repl = self.site([HOOKED, 'lit', 0x1E23294A, 0xBD00942A, cheats.RET])
        self.assertEqual(repl, [HOOKED, 0x1E211003] + cheats.pace_words(3, 10) + [0x1E23294A, 0xBD00942A])
        self.assertIn('@page:x9', repl)

    def test_the_scale_words(self):
        try:
            import capstone  # noqa: F401
        except ImportError:
            self.skipTest('capstone is not installed')
        self.assertEqual(self.text(cheats.pace_words(3, 10)), PACE + [
            'fmul s3, s3, s16', 'ldr x9, [sp, #16]', 'ldr q16, [sp], #32'])
        # a temporary that is neither the step nor the stored value
        self.assertEqual(self.text(cheats.pace_words(16, 17))[4], 'fmul s16, s16, s18')

    def test_operands_either_way(self):
        # fadd s10, s3, s10 adds the same step
        self.assertIn('@page:x9', self.site([HOOKED, 'lit', 0x1E2A286A, 0xBD00942A, cheats.RET]))

    def test_a_multiplier_is_not_scaled(self):
        # ldr s3, =3.0; fmul s10, s10, s3; str: a factor, the same at any frame rate
        self.assertNotIn('@page:x9', self.site([HOOKED, 'lit', 0x1E23094A, 0xBD00942A, cheats.RET]))

    def test_a_store_elsewhere_is_not_scaled(self):
        # the sum goes to another field than the one loaded: a set value, not a step
        self.assertNotIn('@page:x9', self.site([HOOKED, 'lit', 0x1E23294A, 0xBD00982A, cheats.RET]))

    def test_a_sum_that_is_not_stored_is_not_scaled(self):
        self.assertNotIn('@page:x9', self.site([HOOKED, 'lit', 0x1E23294A, cheats.RET]))

    def test_a_value_loaded_again_is_not_scaled(self):
        # sA loaded from the field, then from another one: the sum stored is not the field plus a step
        self.assertNotIn('@page:x9', self.site([HOOKED, 0xBD40982A, 'lit', 0x1E23294A, 0xBD00942A, cheats.RET]))

    def test_a_step_written_again_is_not_scaled(self):
        # fmov s3, #1.0 between the literal load and the add: the step added is not the literal
        self.assertNotIn('@page:x9', self.site([HOOKED, 'lit', 0x1E2E1003, 0x1E23294A, 0xBD00942A, cheats.RET]))

    def test_a_step_added_to_itself_is_not_scaled(self):
        # fadd s3, s3, s3 doubles the constant; nothing stored is a field plus a step
        self.assertNotIn('@page:x9', self.site([HOOKED, 'lit', 0x1E232863, 0xBD00942A, cheats.RET]))

    def test_a_branch_over_the_step_lands_after_it(self):
        # the Skell Moon Jump's shape: cmp w5, #4; b.ne <ret>; then the step. The b.ne goes past every inserted word.
        b_ne_end = 0x54000081   # b.ne +0x10 (to the ret, 4 words on)
        repl = self.site([HOOKED, 0x710010BF, b_ne_end, 'lit', 0x1E23294A, 0xBD00942A, cheats.RET])
        pace = cheats.pace_words(3, 10)
        self.assertEqual(repl, [HOOKED, 0x710010BF, ('to', b_ne_end, 4 + len(pace) + 2), 0x1E211003] + pace +
                         [0x1E23294A, 0xBD00942A])

    def test_site_line_keeps_the_page_word(self):
        line = cheats.site_line('cheat_x', stand_in(), SITE, [HOOKED, '@page:x9', ('to', 0x14000000, 3)])
        self.assertEqual(line, f'site cheat_x main {SITE:x} {HOOKED:08x} {HOOKED:08x} @page:x9 14000000@3')


if __name__ == '__main__':
    unittest.main()
