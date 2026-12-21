"""The bridge's shared-memory block (runtime/xcx_bridge_share.h, .c) through tests/xcx_bridge_share_check.c and the
console reader tools/xcx_bridge_live.py, without the game: no torn copy is ever kept (a fast writer against slow
readers, in C and in Python, with a control that tears without the counter), a reader killed and started again,
a writer that exits and another that starts, and the refusal of a wrong version or sample size. No game files.

    python tests/xcx_bridge_share_test.py   (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>; it skips without
                                             one, unless XCX_REQUIRE_CLANG=1, as on CI, makes that a failure)
"""
import os
import shutil
import subprocess
import sys
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import xcx_bridge_live as live  # noqa: E402
import xcx_bridge_read as xbr  # noqa: E402

EXE_NAME = 'xcx_bridge_share_check' + ('.exe' if os.name == 'nt' else '')


def clang():
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


def whole(s):
    """The sample is synthetic sample k (xcx_bridge_share_check.c synthetic) for its own seq k: one whole sample."""
    k = s.seq
    f = float(k % 100000)
    return (s.update == k and s.cam_update == k and s.cam_job == k and s.frame == k + 1000 and s.time_ns == k * 1000
            and s.cam_time_ns == k * 1000 + 1 and s.zone == k % 5000 and s.scene == k // 1000
            and s.target == (k & 0xffffffff, k >> 32) and s.view == tuple(f + i for i in range(12))
            and s.proj == tuple(f - i for i in range(12)) and s.viewport == tuple(f * 2 + i for i in range(4))
            and s.pos == (f, f + 0.5, f + 1.0) and s.facing == f and s.enemy.track == k & 0xffffffff
            and s.enemy.seen == k and s.enemy.hp == k % 100000 and s.enemy.pos == (f, f - 0.5, f - 1.0))


class SharedBlock(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                raise AssertionError('no clang (XCX_CLANG)')
            raise unittest.SkipTest('no clang')
        work = ROOT / 'build' / 'test' / 'xcx_bridge_share'
        work.mkdir(parents=True, exist_ok=True)
        cls.exe = work / EXE_NAME
        cls.env = dict(os.environ)
        if os.name == 'nt':
            cls.env['PATH'] = str(Path(cc).parent) + os.pathsep + cls.env.get('PATH', '')
        libs = [] if os.name == 'nt' else ['-lrt']
        subprocess.run([cc, '-O2', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-pthread', '-I', str(ROOT / 'runtime'),
                        str(ROOT / 'tests' / 'xcx_bridge_share_check.c'), str(ROOT / 'runtime' / 'xcx_bridge_share.c'),
                        '-o', str(cls.exe), *libs], check=True, env=cls.env)

    def serve(self, *args):
        """Starts a writer; returns the process and its pid once its block is made."""
        p = subprocess.Popen([str(self.exe), 'serve', *map(str, args)], stdout=subprocess.PIPE, text=True,
                             env=self.env)
        first = p.stdout.readline()
        self.assertTrue(first.startswith('serving pid '), first)
        self.addCleanup(lambda: (p.kill(), p.wait(), p.stdout.close()))
        return p, int(first.split()[2])

    def reader(self, *args):
        return subprocess.Popen([sys.executable, str(ROOT / 'tools' / 'xcx_bridge_live.py'), '--exe', EXE_NAME,
                                 *map(str, args)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)

    def test_c_writer_against_slow_reader(self):
        r = subprocess.run([str(self.exe), 'selftest', '20000'], capture_output=True, text=True, env=self.env)
        print(r.stdout.strip())
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_python_slow_reader(self):
        # 500 a second (the game publishes about 60): a copy with a pause in it meets a write about half the time. A
        # writer much faster than the copy would turn every copy down, which is right but tests nothing.
        _, pid = self.serve(4, 'rate', 500)
        b = live.Block(pid)
        try:
            f = live.Follower(b, check=True)
            kept = torn = 0
            end = time.monotonic() + 2.5
            while time.monotonic() < end and kept < 300:
                s = f.poll(pause=0.0005)
                if s:
                    kept += 1
                    torn += not whole(s)
            # the control: the same slow copy without the counter tears
            control = 0
            for _ in range(200):
                raw = b._bytes(live.OFF_SAMPLE, 116)
                time.sleep(0.0005)
                raw += b._bytes(live.OFF_SAMPLE + 116, xbr.SAMPLE_BYTES - 116)
                control += not whole(xbr.parse_sample(raw))
                if control:
                    break
        finally:
            b.close()
        print(f'python slow reader: kept {kept}, turned down {f.turned_down}, torn {torn}; control torn {control}')
        self.assertGreater(kept, 20)
        self.assertEqual(torn, 0)
        self.assertEqual(f.bad, [])
        self.assertGreater(f.turned_down, 0)
        self.assertGreater(control, 0)

    def test_reader_killed_and_started_again(self):
        _, pid = self.serve(8, 'rate', 120)
        r1 = self.reader('--pid', pid, '--every', 0, '--seconds', 10)
        time.sleep(1.5)
        r1.kill()
        r1.wait()
        r2 = self.reader('--pid', pid, '--every', 0, '--seconds', 2, '--check')
        out, _ = r2.communicate(timeout=30)
        self.assertEqual(r2.returncode, 0, out)
        self.assertIn(f'attached to pid {pid}', out)
        kept = int(out.split('kept ')[1].split(',')[0])
        self.assertGreater(kept, 100, out)   # 120 a second for 2 s, read 240 times a second

    def test_writer_exits_and_another_starts(self):
        r = self.reader('--every', 0, '--seconds', 7, '--check')
        _, pid1 = self.serve(1.5, 'rate', 120)
        time.sleep(2.5)
        _, pid2 = self.serve(1.5, 'rate', 120)
        out, _ = r.communicate(timeout=30)
        self.assertEqual(r.returncode, 0, out)
        for pid in (pid1, pid2):
            self.assertIn(f'attached to pid {pid}', out)
            self.assertIn(f'pid {pid} has gone', out)

    def test_refusals(self):
        for args, what in ((('version', 2), 'version 2'), (('size', 200), 'sample 200')):
            _, pid = self.serve(3, 'rate', 60, *args)
            with self.assertRaisesRegex(live.BlockError, what):
                live.Block(pid)
            r = self.reader('--pid', pid, '--seconds', 1)
            out, _ = r.communicate(timeout=30)
            self.assertEqual(r.returncode, 1, out)
            self.assertIn('refused', out)

    def test_no_block(self):
        with self.assertRaises(FileNotFoundError):
            live.Block(os.getpid())


if __name__ == '__main__':
    unittest.main()
