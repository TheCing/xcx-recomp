"""runtime/online_route.c through tests/online_route_check.c: the Online options' routing table and the co-op add-on
registration (online_addon_register): accepted, late, one at a time, size handling, and each mode's routing with a fake
add-on. No game files.

    python tests/online_route_test.py       (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>; it skips without
                                            one, unless XCX_REQUIRE_CLANG=1, as on CI, makes that a failure)
"""
import os
import shutil
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def clang():
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


class OnlineRoute(unittest.TestCase):
    def test_check(self):
        cc = clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')
        work = ROOT / 'build' / 'test' / 'online_route'
        work.mkdir(parents=True, exist_ok=True)
        exe = work / ('online_route_check.exe' if os.name == 'nt' else 'online_route_check')
        env = dict(os.environ)
        if os.name == 'nt':
            env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')
        for opt in ('-O0', '-O2'):
            subprocess.run([cc, opt, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-c23-extensions',
                            '-I', str(ROOT / 'runtime'), str(ROOT / 'tests' / 'online_route_check.c'),
                            '-o', str(exe)], check=True, env=env)
            r = subprocess.run([str(exe)], capture_output=True, text=True, env=env)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            print(opt, r.stdout.splitlines()[-1])


if __name__ == '__main__':
    unittest.main()
