"""runtime/collect_sheets.c's core (tests/collect_sheets_check.c): a picture sheet made in the test, grown with a mod
pictures and an empty new cell; the header, the old cells' blocks and the new cells' blocks are checked.

    python tests/collect_sheets_test.py        (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>)
"""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def clang():
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


class CollectSheetsTest(unittest.TestCase):
    @unittest.skipUnless(clang(), 'needs clang (MSYS2 UCRT64, or XCX_CLANG)')
    def test_grow(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'collect_sheets_check.exe'
            rt = ROOT / 'runtime'
            subprocess.run([clang(), '-std=gnu11', '-O1', '-Wall', '-DCOLLECT_SHEETS_CORE_ONLY', f'-I{rt}',
                            str(ROOT / 'tests/collect_sheets_check.c'), str(rt / 'collect_sheets.c'),
                            str(rt / 'nvn_tex.c'), '-lm', '-o', str(exe)], check=True)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertTrue(run.stdout.startswith('ok'), run.stdout)


if __name__ == '__main__':
    unittest.main()
