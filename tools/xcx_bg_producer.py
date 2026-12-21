"""A test producer for the bridge's background block (runtime/xcx_bridge_bg.h): draws the bridge's test pattern
(runtime/shaders/bg_pattern.frag, the same picture as XCX_BRIDGE_BACKGROUND=pattern) in this process and hands it to a
game running with XCX_BRIDGE_BACKGROUND=share, which draws it in place of its 3D scene, under its interface. The
pattern's white column and its bits along the bottom carry the stamp, the game's render frame the picture was drawn
for, so tools/xcx_background_check.py finds it in the game's screenshots.

    python tools/xcx_bg_producer.py [--pid <game pid>] [--size 1920x1080] [--seconds 10] [--lag 0] [--stall-after S]

It waits for the game's block (the newest xcx process's, or --pid's), then publishes one picture each time the game
moves on a frame, stamped with that frame. Ways to misbehave, for the game's fallback to its own scene:
    --lag N           stamp each picture N frames behind the game (a late producer)
    --stall-after S   stop publishing after S seconds, and keep the block open (a stalled producer)
    --size WxH        draw at another size (the game stretches it; one over 3840x2160 is refused here)
A producer that is killed leaves its last picture, which grows old: the game falls back as for a stall. One line a
second: pictures published, the game's frame, the time to draw and publish one.
"""
import argparse
import ctypes
import math
import os
import struct
import subprocess
import sys
import time
from pathlib import Path

import numpy as np

MAGIC, VERSION, HEADER = 0x47524258, 1, 128
SLOT_HEADER, SLOTS, MAX_W, MAX_H = 64, 2, 3840, 2160
SLOT_BYTES = SLOT_HEADER + 4 * MAX_W * MAX_H
BYTES = HEADER + SLOTS * SLOT_BYTES
OPEN, CLOSED, RGBA8 = 1, 2, 1
COLORS = np.array([(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0), (255, 0, 255), (0, 255, 255)], np.uint8)


def name(pid):
    return f'Local\\xcx-bridge-bg-{pid}' if os.name == 'nt' else f'/xcx-bridge-bg-{pid}'


def game_pids():
    """The running xcx processes, newest last (Windows: tasklist keeps start order)."""
    if os.name != 'nt':
        out = subprocess.run(['pgrep', '-x', 'xcx'], capture_output=True, text=True).stdout
        return [int(x) for x in out.split()]
    out = subprocess.run(['tasklist', '/fi', 'imagename eq xcx.exe', '/fo', 'csv', '/nh'], capture_output=True,
                         text=True).stdout
    return [int(line.split('","')[1]) for line in out.splitlines() if line.startswith('"xcx.exe"')]


def alive(pid):
    if os.name != 'nt':
        try:
            os.kill(pid, 0)
            return True
        except OSError:
            return False
    k = ctypes.windll.kernel32
    h = k.OpenProcess(0x1000, False, pid)   # PROCESS_QUERY_LIMITED_INFORMATION
    if not h:
        return False
    code = ctypes.c_ulong()
    k.GetExitCodeProcess(h, ctypes.byref(code))
    k.CloseHandle(h)
    return code.value == 259   # STILL_ACTIVE


class Block:
    """The game's block, opened (never made: None when the game has not made it)."""

    def __init__(self, pid):
        self.pid = pid
        if os.name == 'nt':
            import mmap
            k = ctypes.windll.kernel32
            k.OpenFileMappingW.restype = ctypes.c_void_p
            h = k.OpenFileMappingW(0xF001F, False, name(pid))   # FILE_MAP_ALL_ACCESS: there, or not made yet
            if not h:
                raise FileNotFoundError(name(pid))
            k.CloseHandle(ctypes.c_void_p(h))
            self.mm = mmap.mmap(-1, BYTES, tagname=name(pid))
        else:
            import mmap
            fd = os.open('/dev/shm' + name(pid), os.O_RDWR)
            self.mm = mmap.mmap(fd, BYTES)
            os.close(fd)
        if self.u32(0) != MAGIC or struct.unpack_from('<H', self.mm, 4)[0] != VERSION:
            raise ValueError(f'{name(pid)}: not a version {VERSION} background block')

    def u32(self, off):
        return struct.unpack_from('<I', self.mm, off)[0]

    def u64(self, off):
        return struct.unpack_from('<Q', self.mm, off)[0]

    def now(self):
        return self.u64(32)

    def state(self):
        return self.u32(20)

    def publish(self, rgba, stamp):
        """One picture (h x w x 4 bytes) into the slot with the older one, as xcx_bridge_bg.h xbg_publish."""
        h, w = rgba.shape[:2]
        if not (0 < w <= MAX_W and 0 < h <= MAX_H):
            return False
        a, c = self.u64(HEADER), self.u64(HEADER + SLOT_BYTES)
        k = 0 if a <= c else 1
        top = (max(a, c) + 1) & ~1
        s = HEADER + k * SLOT_BYTES
        # one aligned 8-byte store each (x86 keeps stores in program order; the game's reads check the counter)
        struct.pack_into('<Q', self.mm, s, top + 1)
        struct.pack_into('<IIQQII', self.mm, s + 8, w, h, stamp, time.perf_counter_ns(), os.getpid(), RGBA8)
        self.mm[s + SLOT_HEADER:s + SLOT_HEADER + 4 * w * h] = rgba.tobytes()
        struct.pack_into('<Q', self.mm, s, top + 2)
        return True


class Pattern:
    """bg_pattern.frag for one size, with the frame number as the stamp."""

    def __init__(self, w, h):
        self.w, self.h = w, h
        self.cell = math.floor(h / 9)
        ys, xs = np.mgrid[0:h, 0:w]
        i, j = (xs + 0.5) // self.cell, (ys + 0.5) // self.cell
        self.col = i.astype(int)[0]
        self.base = np.dstack([COLORS[((i + 2 * j) % 6).astype(int)], np.full((h, w, 1), 255, np.uint8)])
        self.band = h - math.floor(self.cell / 2)
        self.columns = math.ceil(w / self.cell)
        self.bit = 31 - np.minimum(((np.arange(w) + 0.5) * 32 // w).astype(int), 31)

    def draw(self, frame):
        img = self.base.copy()
        img[:self.band, self.col == frame % self.columns, :3] = 255
        img[self.band:, :, :3] = (((frame & 0xffffffff) >> self.bit) & 1).astype(np.uint8)[None, :, None] * 255
        return img


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--pid', type=int)
    ap.add_argument('--size', default='1920x1080')
    ap.add_argument('--seconds', type=float, default=10)
    ap.add_argument('--lag', type=int, default=0)
    ap.add_argument('--stall-after', type=float)
    ap.add_argument('--wait', type=float, default=120, help='seconds to wait for the game and its block')
    a = ap.parse_args(argv)
    w, h = (int(v) for v in a.size.lower().split('x'))
    deadline = time.monotonic() + a.wait
    blk = None
    while blk is None:
        pids = [a.pid] if a.pid else game_pids()[-1:]
        for pid in pids:
            try:
                blk = Block(pid)
            except (OSError, ValueError):
                pass
        if blk is None:
            if time.monotonic() > deadline:
                print('producer: no game block found', flush=True)
                return 1
            time.sleep(0.25)
    print(f'producer {os.getpid()}: block {name(blk.pid)}, {w}x{h}, lag {a.lag}'
          + (f', stalls after {a.stall_after} s' if a.stall_after is not None else ''), flush=True)
    pat = Pattern(w, h)
    start = time.monotonic()
    last = None
    n = refused = 0
    cost = 0.0
    tick = start + 1
    while time.monotonic() - start < a.seconds:
        if blk.state() == CLOSED or not alive(blk.pid):
            print('producer: the game has left', flush=True)
            return 0
        now = blk.now()
        stalled = a.stall_after is not None and time.monotonic() - start >= a.stall_after
        if now != last and not stalled:
            last = now
            t = time.perf_counter()
            stamp = max(now - a.lag, 0)
            if blk.publish(pat.draw(stamp), stamp):
                n += 1
            else:
                refused += 1
            cost += time.perf_counter() - t
        else:
            time.sleep(0.0005)
        if time.monotonic() >= tick:
            tick += 1
            print(f'producer: {n} published{f", {refused} refused" if refused else ""}{" (stalled)" if stalled else ""}, '
                  f'game frame {now}, {1000 * cost / max(n + refused, 1):.1f} ms each', flush=True)
    return 0


if __name__ == '__main__':
    sys.exit(main())
