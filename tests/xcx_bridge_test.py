"""The bridge recording's format (runtime/xcx_bridge_format.h) through tests/xcx_bridge_check.c, read back with
tools/xcx_bridge_read.py: field offsets and byte order, the camera the reader derives (as world_probe.c cam_read), scene
starts, the followed enemy's tracks (runtime/xcx_bridge_enemy.h: a reused handle starts a new track, a failed
observation is not a despawn), a version 1 recording, a cut-off last sample, and the refusals (wrong magic, version,
size). No game files.

    python tests/xcx_bridge_test.py        (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>; it skips without
                                            one, unless XCX_REQUIRE_CLANG=1, as on CI, makes that a failure)
"""
import io
import math
import os
import shutil
import struct
import subprocess
import sys
import unittest
from contextlib import redirect_stdout
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import xcx_bridge_read as xbr  # noqa: E402


def clang():
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


class BridgeRecording(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                raise AssertionError('no clang (XCX_CLANG)')
            raise unittest.SkipTest('no clang')
        cls.work = ROOT / 'build' / 'test' / 'xcx_bridge'
        cls.work.mkdir(parents=True, exist_ok=True)
        exe = cls.work / ('xcx_bridge_check.exe' if os.name == 'nt' else 'xcx_bridge_check')
        env = dict(os.environ)
        if os.name == 'nt':
            env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')
        subprocess.run([cc, '-O2', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'runtime'),
                        str(ROOT / 'tests' / 'xcx_bridge_check.c'), '-o', str(exe), '-lm'], check=True, env=env)
        cls.rec = cls.work / 'synthetic.xbr'
        r = subprocess.run([str(exe), str(cls.rec)], capture_output=True, text=True, env=env)
        if r.returncode:
            raise AssertionError(r.stdout + r.stderr)

    def test_read(self):
        samples, note = xbr.read(self.rec)
        self.assertEqual(len(samples), 40)
        self.assertEqual(note, '')
        self.assertEqual(xbr.check(samples), [])
        s = samples[5]
        self.assertEqual((s.build, s.session, s.scene, s.zone, s.seq, s.update), ('2.0.0', 42, 1, 1101, 6, 6))
        self.assertTrue(s.has(xbr.PAIRED) and s.has(xbr.APPROX) and s.has(xbr.LOADED))
        self.assertEqual(s.pos, (5.0, 0.0, 0.0))
        self.assertEqual((s.viewport, s.target), ((0.0, 0.0, 1920.0, 1080.0), (1920, 1080)))
        pos, look, yaw, pitch, fovy = s.camera()
        for a, b in zip(pos, (0.0, 10.0, 0.0)):
            self.assertAlmostEqual(a, b, places=4)
        self.assertAlmostEqual(yaw, 15.0, places=3)
        self.assertAlmostEqual(pitch, 0.0, places=3)
        self.assertAlmostEqual(fovy, 60.0, places=3)
        self.assertAlmostEqual(math.hypot(*look), 1.0, places=5)

    def test_scenes_and_load(self):
        samples, _ = xbr.read(self.rec)
        starts = [s.seq for s in samples if s.has(xbr.SCENE_START)]
        self.assertEqual(starts, [1, 25])
        loading = [s for s in samples if not s.has(xbr.LOADED)]
        self.assertEqual(len(loading), 4)
        self.assertFalse(any(s.has(xbr.CAMERA) or s.has(xbr.LEADER) for s in loading))

    def test_lag(self):
        samples, _ = xbr.read(self.rec)
        with redirect_stdout(io.StringIO()):
            out = xbr.lag(samples)
        self.assertEqual([(u, d) for u, d, _ in out], [(33, 0)])

    def test_check_finds_stale_camera(self):
        samples, _ = xbr.read(self.rec)
        samples[30].cam_update = 10   # a camera from scene 1 in scene 2
        self.assertTrue(any('before scene 2' in b for b in xbr.check(samples)))

    def test_cut_off_and_refusals(self):
        data = self.rec.read_bytes()
        cut = self.work / 'cut.xbr'
        cut.write_bytes(data[:-100])
        samples, note = xbr.read(cut)
        self.assertEqual(len(samples), 39)
        self.assertIn(f'{xbr.SAMPLE_BYTES - 100} bytes', note)
        for off, val, what in ((0, b'XBRT', 'magic'), (4, struct.pack('<H', 3), 'version'),
                               (6, struct.pack('<H', 200), 'sample size')):
            bad = bytearray(data)
            bad[xbr.SAMPLE_BYTES * 3 + off:xbr.SAMPLE_BYTES * 3 + off + len(val)] = val
            p = self.work / 'bad.xbr'
            p.write_bytes(bytes(bad))
            with self.assertRaisesRegex(xbr.FormatError, f'offset {xbr.SAMPLE_BYTES * 3}: {what}'):
                xbr.read(p)

    def test_enemy_tracks(self):
        samples, _ = xbr.read(self.rec)
        tr = xbr.tracks(samples)
        self.assertEqual(sorted(tr), [1, 2, 3])
        one, two, three = (tr[t] for t in (1, 2, 3))
        # track 1: enemy A from update 5 (index 4) until its handle stopped naming it (index 12)
        self.assertEqual([s.seq for s in one], list(range(5, 14)))
        flags = [s.enemy.flag_names() for s in one]
        self.assertEqual(flags[0], ['seen', 'start', 'targeted'])
        self.assertEqual(flags[3], ['seen'])            # the leader now targets B; A is still followed
        self.assertEqual(flags[6], [])                  # a failed observation: not seen, not gone
        self.assertEqual(flags[-1], ['gone'])
        self.assertEqual(one[6].enemy.seen, 10)         # the values are those of the last observation
        self.assertEqual(one[6].enemy.pos[0], 9.0)
        # track 2: enemy B, spawn key from its lookup on, depleted at 0 HP, ended by the load
        self.assertEqual((two[0].enemy.handle, two[0].seq, two[-1].seq), (0x00100002, 14, 21))
        self.assertFalse(two[0].enemy.has(xbr.E_KEY))
        self.assertEqual((two[-1].enemy.bank, two[-1].enemy.ordinal, two[-1].enemy.group), (3, 77, 9))
        self.assertTrue(two[-1].enemy.has(xbr.E_GONE) and two[-1].enemy.has(xbr.E_DEPLETED))
        self.assertFalse(two[-1].has(xbr.LOADED))
        # track 3: A's handle again, after the load: a new track, never track 1 back
        self.assertEqual((three[0].enemy.handle, three[0].seq), (one[0].enemy.handle, 27))
        self.assertTrue(three[0].enemy.has(xbr.E_START))
        self.assertFalse(three[-1].enemy.has(xbr.E_GONE))
        # no track before the first target, nor from the load until the next target
        self.assertEqual([s.seq for s in samples if not s.enemy.track], [1, 2, 3, 4, 22, 23, 24, 25, 26])

    def test_check_finds_a_track_brought_back(self):
        samples, _ = xbr.read(self.rec)
        self.assertEqual(xbr.check_enemies(samples), [])
        late = samples[30]
        late.enemy.track, late.enemy.flags = 1, xbr.E_SEEN   # the old proxy revived by the reused handle
        bad = xbr.check_enemies(samples)
        self.assertIn('seq 31: enemy track 1 after it ended', bad)
        self.assertIn('enemy track 1 has a gap: it left and came back', bad)

    def test_version_1(self):
        # the same samples as version 1 wrote them: 232 bytes, no enemy
        data = self.rec.read_bytes()
        old = bytearray()
        for o in range(0, len(data), xbr.SAMPLE_BYTES):
            one = bytearray(data[o:o + xbr.SAMPLE_BYTES][:xbr.SIZES[1]])
            struct.pack_into('<HH', one, 4, 1, xbr.SIZES[1])
            old += one
        p = self.work / 'version1.xbr'
        p.write_bytes(bytes(old))
        samples, note = xbr.read(p)
        self.assertEqual((len(samples), note), (40, ''))
        self.assertIsNone(samples[5].enemy)
        self.assertEqual(samples[5].pos, (5.0, 0.0, 0.0))
        self.assertEqual(xbr.check(samples), [])

    def test_cli(self):
        with redirect_stdout(io.StringIO()) as o:
            self.assertEqual(xbr.main([str(self.rec)]), 0)
        self.assertIn('40 samples', o.getvalue())
        self.assertIn('scene 2 starts at seq 25', o.getvalue())
        self.assertIn('enemy track 2: handle 00100002, data ID 1234, level 7, spawn key 3:77 (group 9)', o.getvalue())


if __name__ == '__main__':
    unittest.main()
