"""The bridge's background block (runtime/xcx_bridge_bg.h, .c) through tests/xcx_bridge_bg_check.c and the test
producer tools/xcx_bg_producer.py, without the game: no torn picture is ever kept (a fast producer against a slow
reader, with a control that tears without the counter), the slots' order and the refusals, and a picture handed from
the Python producer to the block's maker in another process. No game files.

    python tests/xcx_bridge_bg_test.py   (needs clang, as tests/xcx_bridge_share_test.py)
"""
import os
import subprocess
import sys
import unittest
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
sys.path.insert(0, str(ROOT / 'tests'))
import xcx_bg_producer as prod  # noqa: E402
from xcx_bridge_share_test import clang  # noqa: E402


class BackgroundBlock(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                raise AssertionError('no clang (XCX_CLANG)')
            raise unittest.SkipTest('no clang')
        work = ROOT / 'build' / 'test' / 'xcx_bridge_bg'
        work.mkdir(parents=True, exist_ok=True)
        cls.exe = work / ('xcx_bridge_bg_check' + ('.exe' if os.name == 'nt' else ''))
        cls.env = dict(os.environ)
        if os.name == 'nt':
            cls.env['PATH'] = str(Path(cc).parent) + os.pathsep + cls.env.get('PATH', '')
        libs = [] if os.name == 'nt' else ['-lrt']
        subprocess.run([cc, '-O2', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-pthread', '-I', str(ROOT / 'runtime'),
                        str(ROOT / 'tests' / 'xcx_bridge_bg_check.c'), str(ROOT / 'runtime' / 'xcx_bridge_bg.c'),
                        '-o', str(cls.exe), *libs], check=True, env=cls.env)

    def run_check(self, *args):
        r = subprocess.run([str(self.exe), *args], capture_output=True, text=True, env=self.env, timeout=120)
        return r.returncode, r.stdout

    def test_no_torn_picture_is_kept(self):
        rc, out = self.run_check('race')
        self.assertEqual(rc, 0, out)
        self.assertIn(' 0 broken kept, 0 backwards', out)

    def test_slots_and_refusals(self):
        rc, out = self.run_check('cases')
        self.assertEqual(rc, 0, out)

    def test_the_python_producer_to_the_game_side(self):
        pid = 3_000_000_000 + os.getpid() % 1_000_000   # a name no game has
        with self.assertRaises(OSError):
            prod.Block(pid)
        p = subprocess.Popen([str(self.exe), 'serve', str(pid)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                             text=True, env=self.env)
        try:
            self.assertTrue(p.stdout.readline().startswith('ready '))
            blk = prod.Block(pid)
            self.assertEqual((blk.u32(16), blk.state(), blk.u32(24), blk.u32(28)), (pid, prod.OPEN, 3840, 2160))
            pat = prod.Pattern(960, 540)
            stamp = blk.now()
            img = pat.draw(stamp)
            self.assertTrue(blk.publish(img, stamp))
            self.assertFalse(blk.publish(np.zeros((1, 3841, 4), np.uint8), stamp))
            p.stdin.write('\n')
            p.stdin.flush()
            line = p.stdout.readline().split()
            self.assertEqual(line[1:3], ['1', '960x540'], line)
            self.assertEqual(int(line[4]), stamp)
            self.assertLess(int(line[6]), 1000, 'a millisecond a frame: the picture is under a second old')
            self.assertEqual(int(line[8]), os.getpid())
            self.assertEqual(int(line[10], 16), int.from_bytes(img[0, 0].tobytes(), 'little'))
            # the pattern: the white column at the stamp, the stamp's bits along the bottom
            cell = 540 // 9
            col = stamp % -(-960 // cell)
            self.assertTrue((img[:pat.band, col * cell:min(col * cell + cell, 960), :3] == 255).all())
            bits = ''.join('1' if img[-1, int((k + 0.5) * 960 / 32), 0] else '0' for k in range(32))
            self.assertEqual(int(bits, 2), stamp)
        finally:
            p.stdin.close()
            out = p.stdout.read()
            p.stdout.close()
            p.wait(timeout=30)
        self.assertIn('served: 1 read', out)
        if os.name == 'nt':   # the mapping lives on while this process holds it: the game marked it closed
            self.assertEqual(blk.state(), prod.CLOSED)


if __name__ == '__main__':
    unittest.main()
