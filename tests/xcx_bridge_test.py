"""The bridge recording's format (runtime/xcx_bridge_format.h) through tests/xcx_bridge_check.c, read back with
tools/xcx_bridge_read.py: field offsets and byte order, the camera the reader derives (as world_probe.c cam_read), scene
starts, a cut-off last sample, and the refusals (wrong magic, version, size). No game files.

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
        self.assertIn('132 bytes', note)
        for off, val, what in ((0, b'XBRT', 'magic'), (4, struct.pack('<H', 2), 'version'),
                               (6, struct.pack('<H', 200), 'sample size')):
            bad = bytearray(data)
            bad[xbr.SAMPLE_BYTES * 3 + off:xbr.SAMPLE_BYTES * 3 + off + len(val)] = val
            p = self.work / 'bad.xbr'
            p.write_bytes(bytes(bad))
            with self.assertRaisesRegex(xbr.FormatError, f'offset {xbr.SAMPLE_BYTES * 3}: {what}'):
                xbr.read(p)

    def test_cli(self):
        with redirect_stdout(io.StringIO()) as o:
            self.assertEqual(xbr.main([str(self.rec)]), 0)
        self.assertIn('40 samples', o.getvalue())
        self.assertIn('scene 2 starts at seq 25', o.getvalue())


if __name__ == '__main__':
    unittest.main()
