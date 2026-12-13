"""runtime/region_order.c: where mod regions go in the panels' lists when their mod.json names a neighbor.

Drives tests/region_order_check.c (the order code alone) with regions in Mod priority order and a panel's game entries.
Needs clang (XCX_CLANG, else clang on PATH, else MSYS2 UCRT64 on Windows). Run: python tests/region_order_test.py -v
"""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
INTEL = ['primordia', 'noctilum', 'oblivia', 'sylvalum', 'cauldros', 'industrial-district', 'commercial-district',
         'residential-district', 'undeveloped-area', 'administrative-district', 'blade-barracks']
SHORTCUTS = ['blade-barracks', 'armory-alley', 'primordia', 'noctilum', 'oblivia', 'sylvalum', 'cauldros', '-']
FN = ['primordia', 'noctilum', 'oblivia', 'sylvalum', 'cauldros']
# Region Intel's Map tab has the districts in another order, BLADE Barracks first (runtime/regions.c MI_KEYS)
MAP_TAB = ['primordia', 'noctilum', 'oblivia', 'sylvalum', 'cauldros', 'blade-barracks', 'administrative-district',
           'industrial-district', 'commercial-district', 'residential-district', 'undeveloped-area']


def clang():
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


@unittest.skipUnless(clang(), 'needs clang (MSYS2 UCRT64)')
class RegionOrder(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory()
        rt = ROOT / 'runtime'
        cls.exe = Path(cls.build.name) / ('region_order_check' + ('.exe' if os.name == 'nt' else ''))
        subprocess.run([clang(), '-O1', '-Wall', '-Wextra', '-Werror', f'-I{rt}', str(ROOT / 'tests/region_order_check.c'),
                        str(rt / 'region_order.c'), '-o', str(cls.exe)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.build.cleanup()

    def order(self, regions, panel=INTEL):
        """regions: (mod, name, 'after'|'before'|'-', spot or '-') in Mod priority order -> (rows, why)."""
        text = ''.join(f'{m} {n} {side} {spot}\n' for m, n, side, spot in regions) + 'panel ' + ' '.join(panel) + '\n'
        out = subprocess.run([str(self.exe)], input=text, capture_output=True, text=True, check=True).stdout.split('\n')
        rows = [ln.split(' ', 1)[1] for ln in out if ln.startswith(('game ', 'mod '))]
        why = {ln.split()[1]: int(ln.split()[2]) for ln in out if ln.startswith('why ')}
        return rows, why

    def test_no_place_goes_at_the_end_in_priority_order(self):
        rows, why = self.order([('b', 'isle', '-', '-'), ('a', 'reef', '-', '-')])
        self.assertEqual(rows, INTEL + ['b/isle', 'a/reef'])
        self.assertEqual(why, {})

    def test_after_and_before_a_game_region(self):
        rows, _ = self.order([('a', 'reef', 'after', 'cauldros'), ('b', 'isle', 'before', 'primordia')])
        self.assertEqual(rows, ['b/isle'] + INTEL[:5] + ['a/reef'] + INTEL[5:])

    def test_same_spot_goes_by_priority_then_mod_json_order(self):
        rows, _ = self.order([('hi', 'one', 'after', 'cauldros'), ('hi', 'two', 'after', 'cauldros'),
                              ('lo', 'three', 'after', 'cauldros'), ('hi', 'b1', 'before', 'oblivia'),
                              ('lo', 'b2', 'before', 'oblivia')])
        self.assertEqual(rows, INTEL[:2] + ['hi/b1', 'lo/b2', 'oblivia', 'sylvalum', 'cauldros',
                                            'hi/one', 'hi/two', 'lo/three'] + INTEL[5:])

    def test_next_to_another_mods_region(self):
        # lo's region names hi's: it goes right after it, ahead of the others hanging off Cauldros after hi's region
        rows, _ = self.order([('hi', 'reef', 'after', 'cauldros'), ('mid', 'isle', 'after', 'cauldros'),
                              ('lo', 'shoal', 'after', 'hi/reef'), ('lo', 'cape', 'before', 'hi/reef')])
        self.assertEqual(rows, INTEL[:5] + ['lo/cape', 'hi/reef', 'lo/shoal', 'mid/isle'] + INTEL[5:])

    def test_next_to_own_region_by_name(self):
        rows, _ = self.order([('a', 'east', 'after', 'west'), ('a', 'west', 'after', 'sylvalum')])
        self.assertEqual(rows, INTEL[:4] + ['a/west', 'a/east'] + INTEL[4:])

    def test_unknown_spot_and_circle(self):
        rows, why = self.order([('a', 'lost', 'after', 'atlantis'), ('a', 'p', 'after', 'q'), ('a', 'q', 'after', 'p'),
                                ('a', 'self', 'after', 'self'), ('b', 'x', 'after', 'zz/none')])
        self.assertEqual(rows, INTEL + ['a/lost', 'a/self', 'b/x', 'a/p', 'a/q'])
        self.assertEqual(why, {'a/lost': 1, 'a/p': 2, 'a/q': 2, 'a/self': 2, 'b/x': 1})

    def test_next_to_a_circle(self):
        # a region placed next to a region of a circle is never reached either: last, with its own reason
        rows, why = self.order([('a', 'p', 'after', 'q'), ('a', 'q', 'after', 'p'), ('b', 'tail', 'after', 'a/p'),
                                ('b', 'ok', 'after', 'oblivia')])
        self.assertEqual(rows, INTEL[:3] + ['b/ok'] + INTEL[3:] + ['a/p', 'a/q', 'b/tail'])
        self.assertEqual(why, {'a/p': 2, 'a/q': 2, 'b/tail': 3})

    def test_a_panel_in_its_own_order(self):
        # the Map tab lists BLADE Barracks and the Administrative District before the other districts: a region goes
        # beside its neighbor wherever the panel has it
        regions = [('a', 'ind', 'after', 'industrial-district'), ('a', 'bb', 'after', 'blade-barracks'),
                   ('a', 'und', 'before', 'undeveloped-area')]
        rows, _ = self.order(regions, MAP_TAB)
        self.assertEqual(rows, MAP_TAB[:6] + ['a/bb', 'administrative-district', 'industrial-district', 'a/ind',
                                              'commercial-district', 'residential-district', 'a/und',
                                              'undeveloped-area'])

    def test_follows_a_region_at_the_end(self):
        rows, why = self.order([('a', 'base', '-', '-'), ('b', 'next', 'after', 'a/base')])
        self.assertEqual(rows, INTEL + ['a/base', 'b/next'])
        self.assertEqual(why, {})

    def test_panel_without_the_spot(self):
        # the FN tab shows the continents only: after a district = after the nearest continent before it (Cauldros)
        regions = [('a', 'dist', 'after', 'industrial-district'), ('a', 'top', 'before', 'primordia'),
                   ('a', 'bb', 'before', 'blade-barracks')]
        rows, _ = self.order(regions, FN)
        self.assertEqual(rows, ['a/top'] + FN + ['a/dist', 'a/bb'])

    def test_map_shortcuts_own_order(self):
        # Map Shortcuts lists BLADE Barracks and Armory Alley first and Skell last: places follow its own entries
        regions = [('a', 'bb', 'before', 'blade-barracks'), ('a', 'aa', 'after', 'armory-alley'),
                   ('a', 'c', 'after', 'cauldros'), ('a', 'dist', 'after', 'commercial-district'), ('a', 'end', '-', '-')]
        rows, _ = self.order(regions, SHORTCUTS)
        self.assertEqual(rows, ['a/bb', 'blade-barracks', 'armory-alley', 'a/aa', 'primordia', 'noctilum', 'oblivia',
                                'sylvalum', 'cauldros', 'a/c', 'a/dist', '-', 'a/end'])

    def test_every_region_shown_once(self):
        regions = [(f'm{i % 7}', f'r{i}', 'after' if i % 3 else 'before',
                    INTEL[i % 11] if i % 4 else f'm{(i + 1) % 7}/r{i + 1}') for i in range(60)]
        rows, _ = self.order(regions)
        mods = [r for r in rows if '/' in r]
        self.assertEqual(sorted(mods), sorted(f'{m}/{n}' for m, n, _, _ in regions))
        self.assertEqual([r for r in rows if '/' not in r], INTEL)


if __name__ == '__main__':
    unittest.main()
