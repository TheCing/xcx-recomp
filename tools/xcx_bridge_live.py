"""Follows the bridge's shared-memory block live (runtime/xcx_bridge_share.h; docs/xcx-unreal-bridge.md, "The
transport"): the newest camera and party leader sample of a game started with XCX_BRIDGE_SHARE=1.

    python tools/xcx_bridge_live.py                  the first running game with a block (and the next one after it
                                                     exits: the reader waits for another)
    python tools/xcx_bridge_live.py --pid 1234       that process only
    python tools/xcx_bridge_live.py --list           the processes with a block, and their state
    options: --every N (print every Nth new sample, default 30; 0 prints none), --seconds S (stop after S seconds),
             --hz H (look H times a second, default 240), --check (exit 1 if a sample goes backwards or is malformed)

The reader never writes to the block and never makes the game wait. It keeps a copy only if the block's sequence
counter was even and unchanged across the copy, and it refuses a block whose magic, version, header size, block size
or sample size it does not know, and samples that fail tools/xcx_bridge_read.py's checks. At the end (or Ctrl+C) it
prints what it saw: samples kept, samples the game published that it never saw (it looked too rarely), copies turned
down because the game was writing, and blocks refused.
"""
import argparse
import ctypes
import os
import struct
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import xcx_bridge_read as xbr  # noqa: E402

MAGIC = 0x4D524258   # "XBRM"
VERSION = 1
HEADER_BYTES = 64
BLOCK_BYTES = HEADER_BYTES + xbr.SAMPLE_BYTES
OFF_SEQ, OFF_TIME, OFF_SAMPLE = 32, 40, 64
OPEN, CLOSED = 1, 2
WIN = os.name == 'nt'


class BlockError(ValueError):
    pass


def block_name(pid):
    return f'Local\\xcx-bridge-{pid}' if WIN else f'/xcx-bridge-{pid}'


if WIN:
    from ctypes import wintypes
    _k32 = ctypes.WinDLL('kernel32', use_last_error=True)
    _k32.OpenFileMappingW.restype = wintypes.HANDLE
    _k32.OpenFileMappingW.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.LPCWSTR]
    _k32.MapViewOfFile.restype = ctypes.c_void_p
    _k32.MapViewOfFile.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.DWORD, wintypes.DWORD, ctypes.c_size_t]
    _k32.UnmapViewOfFile.argtypes = [ctypes.c_void_p]
    _k32.CloseHandle.argtypes = [wintypes.HANDLE]
    _k32.OpenProcess.restype = wintypes.HANDLE
    _k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    _k32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    FILE_MAP_READ, SYNCHRONIZE, WAIT_TIMEOUT = 4, 0x00100000, 0x102


def pid_alive(pid):
    if WIN:
        h = _k32.OpenProcess(SYNCHRONIZE, False, pid)
        if not h:
            return False
        try:
            return _k32.WaitForSingleObject(h, 0) == WAIT_TIMEOUT
        finally:
            _k32.CloseHandle(h)
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


def candidate_pids(exe='xcx.exe'):
    """Processes that may have a block: on Windows the running <exe> processes (the names of mappings cannot be
    listed), elsewhere the blocks in /dev/shm whose process still runs."""
    if WIN:
        r = subprocess.run(['tasklist', '/FI', f'IMAGENAME eq {exe}', '/FO', 'CSV', '/NH'], capture_output=True,
                           text=True)
        out = []
        for line in r.stdout.splitlines():
            parts = [p.strip('"') for p in line.split('","')]
            if len(parts) > 1 and parts[1].isdigit():
                out.append(int(parts[1]))
        return sorted(out)
    shm = Path('/dev/shm')
    pids = [int(p.name.rsplit('-', 1)[1]) for p in shm.glob('xcx-bridge-*') if p.name.rsplit('-', 1)[1].isdigit()]
    return sorted(p for p in pids if pid_alive(p))


class Block:
    """One process's block, mapped read-only (POSIX: read-write, which ctypes needs for an address; never written)."""

    def __init__(self, pid):
        self.pid, self.addr, self._h, self._mm, self._f = pid, None, None, None, None
        if WIN:
            h = _k32.OpenFileMappingW(FILE_MAP_READ, False, block_name(pid))
            if not h:
                raise FileNotFoundError(f'no block {block_name(pid)}')
            a = _k32.MapViewOfFile(h, FILE_MAP_READ, 0, 0, 0)
            if not a:
                _k32.CloseHandle(h)
                raise OSError(f'{block_name(pid)}: cannot map it')
            self._h, self.addr = h, a
        else:
            import mmap
            path = '/dev/shm' + block_name(pid)
            self._f = open(path, 'r+b')
            size = os.fstat(self._f.fileno()).st_size
            if size < HEADER_BYTES:
                self.close()
                raise BlockError(f'{path}: {size} bytes, smaller than the header')
            self._mm = mmap.mmap(self._f.fileno(), size)
            self._buf = (ctypes.c_char * size).from_buffer(self._mm)
            self.addr = ctypes.addressof(self._buf)
        try:
            self.header = self._check_header()
        except BlockError:
            self.close()
            raise

    def _bytes(self, off, n):
        return ctypes.string_at(self.addr + off, n)

    def _check_header(self):
        magic, version, header, size, pid, sample, state, session = struct.unpack('<IHHIIIIQ', self._bytes(0, 32))
        name = block_name(self.pid)
        if magic != MAGIC:
            raise BlockError(f'{name}: magic {magic:#010x}, not {MAGIC:#010x}')
        if version != VERSION:
            raise BlockError(f'{name}: version {version}, this reader knows {VERSION}')
        if header != HEADER_BYTES or size != BLOCK_BYTES or sample != xbr.SAMPLE_BYTES:
            raise BlockError(f'{name}: header {header}, block {size}, sample {sample} bytes; version {VERSION} has '
                             f'{HEADER_BYTES}, {BLOCK_BYTES}, {xbr.SAMPLE_BYTES}')
        if pid != self.pid:
            raise BlockError(f'{name}: written by pid {pid}')
        return {'pid': pid, 'session': session}

    def seq(self):
        return ctypes.c_uint64.from_address(self.addr + OFF_SEQ).value

    def state(self):
        return struct.unpack('<I', self._bytes(20, 4))[0]

    def read(self, pause=0.0):
        """(counter, Sample) when a whole sample was copied, None while the game is writing or before its first.
        pause: seconds to wait in the middle of the copy (tests: a slow reader)."""
        s1 = self.seq()
        if not s1 or s1 & 1:
            return None
        if pause:
            half = xbr.SAMPLE_BYTES // 2
            a = self._bytes(OFF_SAMPLE, half)
            time.sleep(pause)
            raw = a + self._bytes(OFF_SAMPLE + half, xbr.SAMPLE_BYTES - half)
        else:
            raw = self._bytes(OFF_SAMPLE, xbr.SAMPLE_BYTES)
        if self.seq() != s1:
            return None
        return s1, raw

    def alive(self):
        return self.state() != CLOSED and pid_alive(self.pid)

    def close(self):
        if WIN:
            if self.addr:
                _k32.UnmapViewOfFile(self.addr)
            if self._h:
                _k32.CloseHandle(self._h)
        else:
            self._buf = None
            if self._mm:
                self._mm.close()
            if self._f:
                self._f.close()
        self.addr = self._h = self._mm = self._f = None


class Follower:
    """Reads one block until its game goes, counting what it sees."""

    def __init__(self, block, check=False):
        self.b, self.check = block, check
        self.kept = self.missed = self.turned_down = 0
        self.last = None   # (counter, Sample)
        self.bad = []

    def poll(self, pause=0.0):
        """The new sample, if one was published since the last look and copied whole; else None."""
        r = self.b.read(pause)
        if r is None:
            if self.b.seq() & 1 or (self.last and self.b.seq() != self.last[0]):
                self.turned_down += 1
            return None
        counter, raw = r
        if self.last and counter == self.last[0]:
            return None
        try:
            s = xbr.parse_sample(raw)
        except xbr.FormatError as e:
            self.bad.append(str(e))
            return None
        if self.last:
            prev = self.last[1]
            self.missed += (counter - self.last[0]) // 2 - 1
            if self.check:
                if s.session != prev.session:
                    self.bad.append(f'counter {counter}: the session changed')
                if s.seq <= prev.seq or s.update <= prev.update:
                    self.bad.append(f'counter {counter}: seq {prev.seq} -> {s.seq}, update {prev.update} -> {s.update}')
        self.kept += 1
        self.last = (counter, s)
        return s

    def summary(self):
        return (f'pid {self.b.pid}: kept {self.kept}, missed {self.missed}, turned down {self.turned_down}'
                + (f', {len(self.bad)} bad' if self.bad else ''))


def line(s):
    out = f'seq {s.seq} u {s.update} scene {s.scene} zone {s.zone} [{",".join(s.flag_names())}]'
    if s.has(xbr.LEADER):
        out += f' leader {xbr.fmt3(s.pos)} facing {s.facing:.1f}'
    if s.has(xbr.CAMERA):
        pos, look, yaw, pitch, fovy = s.camera()
        out += f' | cam f {s.frame} pos {xbr.fmt3(pos)} yaw {yaw:.1f} pitch {pitch:.1f} fovy {fovy:.1f}'
    return out


def attach(pid, exe):
    """A Block for pid, or for the first candidate process with a valid block; refusals are printed."""
    for p in [pid] if pid else candidate_pids(exe):
        try:
            return Block(p)
        except FileNotFoundError:
            continue
        except (BlockError, OSError) as e:
            print(f'refused: {e}', flush=True)
            if pid:
                raise
    return None


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--pid', type=int)
    ap.add_argument('--exe', default='xcx.exe', help='the process name to look for on Windows (default xcx.exe)')
    ap.add_argument('--list', action='store_true')
    ap.add_argument('--every', type=int, default=30)
    ap.add_argument('--seconds', type=float)
    ap.add_argument('--hz', type=float, default=240)
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args(argv)
    if a.list:
        for p in [a.pid] if a.pid else candidate_pids(a.exe):
            try:
                b = Block(p)
                print(f'pid {p}: {block_name(p)}, session {b.header["session"]:016x}, {b.seq() // 2} samples, '
                      f'{"closed" if b.state() == CLOSED else "open"}')
                b.close()
            except FileNotFoundError:
                print(f'pid {p}: no block (XCX_BRIDGE_SHARE not set, or not the 2.0.0 game)')
            except (BlockError, OSError) as e:
                print(f'pid {p}: refused: {e}')
        return 0
    end = time.monotonic() + a.seconds if a.seconds else None
    period = 1.0 / a.hz if a.hz > 0 else 0
    failed = False
    f = None
    waiting_said = False
    try:
        while end is None or time.monotonic() < end:
            if f is None:
                try:
                    b = attach(a.pid, a.exe)
                except (BlockError, OSError):
                    return 1
                if not b:
                    if not waiting_said:
                        print('waiting for a game with XCX_BRIDGE_SHARE=1 ...', flush=True)
                        waiting_said = True
                    time.sleep(0.5)
                    continue
                waiting_said = False
                f = Follower(b, a.check)
                print(f'attached to pid {b.pid} ({block_name(b.pid)}, session {b.header["session"]:016x})', flush=True)
            s = f.poll()
            if s and a.every and f.kept % a.every == 1 % a.every:
                print(line(s), flush=True)
            if not f.b.alive():
                print(f'pid {f.b.pid} has gone: ' + f.summary(), flush=True)
                failed |= bool(f.bad)
                f.b.close()
                f = None
                if a.pid:
                    break
                continue
            if period:
                time.sleep(period)
    except KeyboardInterrupt:
        pass
    if f:
        print(f.summary(), flush=True)
        failed |= bool(f.bad)
        for b in f.bad[:10]:
            print('  BAD ' + b)
        f.b.close()
    return 1 if failed and a.check else 0


if __name__ == '__main__':
    sys.exit(main())
