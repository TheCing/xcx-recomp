"""Reads a bridge recording (runtime/xcx_bridge_format.h; docs/xcx-unreal-bridge.md, "The recording"): the camera and
party leader samples the game writes with XCX_BRIDGE_RECORD.

    python tools/xcx_bridge_read.py <file.xbr>                    a summary: samples, scenes, pairing, gaps
    python tools/xcx_bridge_read.py <file.xbr> --dump [N]         each sample (the first N): the camera as the world
                                                                  probe logs it (position, look, yaw, pitch, fovy) and
                                                                  the leader
    python tools/xcx_bridge_read.py <file.xbr> --probe <xcx.log>  compares with the world probe's "cam:" lines
                                                                  (XCX_CAM_LOG): each one's camera found in the
                                                                  recording, and the leader beside it
    python tools/xcx_bridge_read.py <file.xbr> --lag              the updates between a leader's teleport and the first
                                                                  camera drawn there, by camera tag: the pairing offset

The format is fixed-width and little-endian; every sample carries its own magic, version, size and game build, and a
sample that fails those checks stops the read with the offset where it was found (a truncated last sample, from a game
still writing, is reported and left out).
"""
import argparse
import math
import re
import struct
import sys
from dataclasses import dataclass
from pathlib import Path

MAGIC = 0x53524258   # "XBRS"
VERSION = 1
SAMPLE_BYTES = 232

LOADED, LEADER, FACING, ZONE, CAMERA, VIEWPORT, PAIRED, APPROX, SCENE_START, CAM_REPEAT = (1 << i for i in range(10))
FLAG_NAMES = ['loaded', 'leader', 'facing', 'zone', 'camera', 'viewport', 'paired', 'approx', 'scene_start',
              'cam_repeat']

# (name, struct format, offset): the table in runtime/xcx_bridge_format.h
FIELDS = [
    ('magic', '<I', 0), ('version', '<H', 4), ('bytes', '<H', 6), ('build', '8s', 8), ('session', '<Q', 16),
    ('scene', '<I', 24), ('zone', '<I', 28), ('flags', '<I', 32), ('dropped', '<I', 36), ('seq', '<Q', 40),
    ('update', '<Q', 48), ('cam_update', '<Q', 56), ('frame', '<Q', 64), ('time_ns', '<Q', 72),
    ('cam_time_ns', '<Q', 80), ('view', '<12f', 88), ('proj', '<12f', 136), ('viewport', '<4f', 184),
    ('target', '<2I', 200), ('pos', '<3f', 208), ('facing', '<f', 220), ('cam_job', '<Q', 224),
]


class FormatError(ValueError):
    pass


@dataclass
class Sample:
    build: str
    session: int
    scene: int
    zone: int
    flags: int
    dropped: int
    seq: int
    update: int
    cam_update: int
    frame: int
    time_ns: int
    cam_time_ns: int
    view: tuple
    proj: tuple
    viewport: tuple
    target: tuple
    pos: tuple
    facing: float
    cam_job: int

    def has(self, flag):
        return bool(self.flags & flag)

    def flag_names(self):
        return [n for i, n in enumerate(FLAG_NAMES) if self.flags & (1 << i)]

    def camera(self):
        """As world_probe.c cam_read: position (-R^T t), look (-row 2), yaw, pitch, vertical field of view."""
        m = self.view
        pos = tuple(-(m[0 + j] * m[3] + m[4 + j] * m[7] + m[8 + j] * m[11]) for j in range(3))
        lk = [-m[8 + j] for j in range(3)]
        n = math.sqrt(sum(v * v for v in lk)) or 1.0
        lk = tuple(v / n for v in lk)
        yaw = math.degrees(math.atan2(lk[0], lk[2]))
        pitch = math.degrees(math.asin(max(-1.0, min(1.0, lk[1]))))
        p11 = self.proj[5]   # projection row 1, column 1: 1 / tan(fovy / 2)
        fovy = 2.0 * math.degrees(math.atan(1.0 / abs(p11))) if p11 else 0.0
        return pos, lk, yaw, pitch, fovy


def parse_sample(b, offset=0):
    if len(b) < SAMPLE_BYTES:
        raise FormatError(f'offset {offset}: {len(b)} bytes, a sample is {SAMPLE_BYTES}')
    v = {name: struct.unpack_from(fmt, b, off) for name, fmt, off in FIELDS}
    v = {k: (x[0] if len(x) == 1 else x) for k, x in v.items()}
    if v['magic'] != MAGIC:
        raise FormatError(f'offset {offset}: magic {v["magic"]:#010x}, not {MAGIC:#010x}')
    if v['version'] != VERSION:
        raise FormatError(f'offset {offset}: version {v["version"]}, this reader knows {VERSION}')
    if v['bytes'] != SAMPLE_BYTES:
        raise FormatError(f'offset {offset}: sample size {v["bytes"]}, version {VERSION} has {SAMPLE_BYTES}')
    for k in ('magic', 'version', 'bytes'):
        del v[k]
    v['build'] = v['build'].rstrip(b'\0').decode('ascii', 'replace')
    return Sample(**v)


def read(path):
    """The samples of a recording, and a note when its last sample is cut short (the game still writing)."""
    data = Path(path).read_bytes()
    whole = len(data) - len(data) % SAMPLE_BYTES
    out = [parse_sample(data[o:o + SAMPLE_BYTES], o) for o in range(0, whole, SAMPLE_BYTES)]
    note = f'{len(data) - whole} bytes of a cut-off last sample left out' if whole != len(data) else ''
    return out, note


def check(samples):
    """What is wrong with a recording as a whole: one string per problem (an empty list when nothing is)."""
    bad = []
    for a, b in zip(samples, samples[1:]):
        if b.session != a.session:
            bad.append(f'seq {b.seq}: session changes')
        if b.seq != a.seq + 1:
            bad.append(f'seq {a.seq} -> {b.seq}: not consecutive')
        if b.update <= a.update:
            bad.append(f'seq {b.seq}: update {b.update} after {a.update}')
        if b.scene < a.scene:
            bad.append(f'seq {b.seq}: scene goes back {a.scene} -> {b.scene}')
        if b.scene != a.scene and not b.has(SCENE_START):
            bad.append(f'seq {b.seq}: scene {b.scene} without scene_start')
    scene_start = {}
    for s in samples:
        if s.has(SCENE_START):
            scene_start[s.scene] = s.update
        if s.has(CAMERA) and not s.has(LOADED):
            bad.append(f'seq {s.seq}: a camera outside a loaded field')
        if s.has(CAMERA) and s.scene in scene_start and s.cam_update < scene_start[s.scene]:
            bad.append(f'seq {s.seq}: camera of update {s.cam_update} from before scene {s.scene} '
                       f'(began at {scene_start[s.scene]})')
        if s.has(PAIRED) and not s.has(CAMERA):
            bad.append(f'seq {s.seq}: paired without a camera')
        if s.has(LEADER) and not all(math.isfinite(x) for x in s.pos):
            bad.append(f'seq {s.seq}: leader position not finite')
    return bad


def summary(samples, note):
    if not samples:
        print('no samples' + (f' ({note})' if note else ''))
        return
    s0, s1 = samples[0], samples[-1]
    secs = (s1.time_ns - s0.time_ns) / 1e9
    n = len(samples)
    count = {name: sum(1 for s in samples if s.flags & (1 << i)) for i, name in enumerate(FLAG_NAMES)}
    print(f'build {s0.build}, session {s0.session:016x}: {n} samples, seq {s0.seq}-{s1.seq}, updates '
          f'{s0.update}-{s1.update}, {secs:.1f} s ({n / secs if secs else 0:.1f} samples/s)')
    print('  ' + ', '.join(f'{k} {v}' for k, v in count.items()))
    print(f'  dropped {sum(s.dropped for s in samples)}, scenes {sorted({s.scene for s in samples})}')
    lags = [s.update - s.cam_update for s in samples if s.has(CAMERA)]
    if lags:
        hist = {}
        for v in lags:
            hist[v] = hist.get(v, 0) + 1
        print('  leader update - camera update: ' + ', '.join(f'{k}: {v}' for k, v in sorted(hist.items())))
        jobs = {}
        for s in samples:
            if s.has(CAMERA):
                jobs[s.cam_update - s.cam_job] = jobs.get(s.cam_update - s.cam_job, 0) + 1
        print('  camera update - its render job update: ' + ', '.join(f'{k}: {v}' for k, v in sorted(jobs.items())))
    frames = [s.frame for s in samples if s.has(CAMERA) and not s.has(CAM_REPEAT)]
    gaps = sum(1 for a, b in zip(frames, frames[1:]) if b > a + 1)
    print(f'  {len(frames)} camera frames, {gaps} gaps in the render frame IDs')
    for s in samples:
        if s.has(SCENE_START):
            print(f'  scene {s.scene} starts at seq {s.seq}, update {s.update}, zone {s.zone}')
    if note:
        print('  ' + note)
    bad = check(samples)
    for b in bad[:20]:
        print('  BAD ' + b)
    if len(bad) > 20:
        print(f'  ... {len(bad) - 20} more')


def fmt3(v, p=3):
    return ' '.join(f'{x:.{p}f}' for x in v)


def dump(samples, limit):
    for s in samples[:limit] if limit else samples:
        line = f'seq {s.seq} u {s.update} scene {s.scene} zone {s.zone} [{",".join(s.flag_names())}]'
        if s.has(LEADER):
            line += f' leader {fmt3(s.pos)} facing {s.facing:.1f}'
        if s.has(CAMERA):
            pos, lk, yaw, pitch, fovy = s.camera()
            line += (f' | cam u {s.cam_update} job {s.cam_job} f {s.frame} pos {fmt3(pos)} look {fmt3(lk, 4)} yaw {yaw:.2f} '
                     f'pitch {pitch:.2f} fovy {fovy:.1f} vp {fmt3(s.viewport, 0)} target {s.target[0]}x{s.target[1]}')
        print(line)


CAM_LINE = re.compile(r'cam: n=(\d+) w=\S+ pos (\S+) (\S+) (\S+) look (\S+) (\S+) (\S+) yaw (\S+) pitch (\S+) '
                      r'fovy (\S+)(?: player (\S+) (\S+) (\S+))?')


def probe(samples, log):
    """Each world probe "cam:" line's camera, looked up in the recording by position and look (the same published
    camera prints the same numbers), and the leader paired with it beside the probe's own read of the leader."""
    cams = {}
    for s in samples:
        if s.has(CAMERA):
            pos, lk, yaw, pitch, fovy = s.camera()
            cams.setdefault((fmt3(pos), fmt3(lk, 4)), s)
    lines = found = 0
    worst_cam = worst_leader = 0.0
    leader_d = []
    for line in Path(log).read_text(encoding='utf-8', errors='replace').splitlines():
        m = CAM_LINE.search(line)
        if not m:
            continue
        lines += 1
        g = m.groups()
        key = (' '.join(g[1:4]), ' '.join(g[4:7]))
        s = cams.get(key)
        if not s:
            continue
        found += 1
        pos, lk, yaw, pitch, fovy = s.camera()
        worst_cam = max(worst_cam, abs(yaw - float(g[7])), abs(pitch - float(g[8])), abs(fovy - float(g[9])))
        if g[10] and s.has(LEADER):
            d = math.dist(s.pos, tuple(float(x) for x in g[10:13]))
            leader_d.append(d)
            worst_leader = max(worst_leader, d)
    print(f'{lines} probe cam lines, {found} found in the recording (same position and look); yaw/pitch/fovy differ by '
          f'at most {worst_cam:.3f}')
    if leader_d:
        leader_d.sort()
        print(f'  leader: recorded vs probe distance median {leader_d[len(leader_d) // 2]:.3f}, '
              f'max {worst_leader:.3f} over {len(leader_d)} lines')
    return lines, found


def lag(samples, jump=20.0):
    """For each leader teleport (more than `jump` units in one update), the first camera within `jump` of the new
    position: its camera update tag minus the teleport's update. That difference is the pairing offset to use."""
    out = []
    for a, b in zip(samples, samples[1:]):
        if not (a.has(LEADER) and b.has(LEADER)) or b.scene != a.scene or math.dist(a.pos, b.pos) < jump:
            continue
        first = next((s for s in samples if s.update >= b.update and s.has(CAMERA) and s.cam_update >= a.update
                      and math.dist(s.camera()[0], b.pos) < math.dist(s.camera()[0], a.pos)), None)
        if first:
            out.append((b.update, first.cam_update - b.update, math.dist(a.pos, b.pos)))
            print(f'teleport at update {b.update} ({math.dist(a.pos, b.pos):.0f} units): first camera nearer the new '
                  f'place was queued in update {first.cam_update} ({first.cam_update - b.update:+d}), recorded by the '
                  f'render job of update {first.cam_job} ({first.cam_job - b.update:+d}), render frame {first.frame}')
    if not out:
        print('no teleport in the recording')
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('file', type=Path)
    ap.add_argument('--dump', nargs='?', type=int, const=0, metavar='N')
    ap.add_argument('--probe', type=Path, metavar='XCX_LOG')
    ap.add_argument('--lag', action='store_true')
    a = ap.parse_args(argv)
    try:
        samples, note = read(a.file)
    except FormatError as e:
        sys.exit(f'{a.file}: {e}')
    if a.dump is not None:
        dump(samples, a.dump)
    elif a.probe:
        probe(samples, a.probe)
    elif a.lag:
        lag(samples)
    else:
        summary(samples, note)
    return 1 if check(samples) else 0


if __name__ == '__main__':
    sys.exit(main())
