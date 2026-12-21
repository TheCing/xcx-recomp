"""Reads a bridge recording (runtime/xcx_bridge_format.h; docs/xcx-unreal-bridge.md, "The recording"): the camera,
party leader and enemy samples the game writes with XCX_BRIDGE_RECORD.

    python tools/xcx_bridge_read.py <file.xbr>                    a summary: samples, scenes, pairing, gaps, and each
                                                                  enemy track: its handle, kind, spawn key and end
    python tools/xcx_bridge_read.py <file.xbr> --dump [N]         each sample (the first N): the camera as the world
                                                                  probe logs it (position, look, yaw, pitch, fovy) and
                                                                  the leader
    python tools/xcx_bridge_read.py <file.xbr> --probe <xcx.log>  compares with the world probe's "cam:" lines
                                                                  (XCX_CAM_LOG): each one's camera found in the
                                                                  recording, and the leader beside it
    python tools/xcx_bridge_read.py <file.xbr> --lag              the updates between a leader's teleport and the first
                                                                  camera drawn there, by camera tag: the pairing offset
    python tools/xcx_bridge_read.py <file.xbr> --mark-enemy <game shots dir> <out dir> [--every N]
                                                                  the game's own frames (XCX_SHOTS, f<frame>.png) with
                                                                  the followed enemy's recorded position drawn through
                                                                  the recorded camera: a ring on its feet, one 2 m up

The format is fixed-width and little-endian; every sample carries its own magic, version, size and game build, and a
sample that fails those checks stops the read with the offset where it was found (a truncated last sample, from a game
still writing, is reported and left out). Version 1 recordings (232 bytes, before the enemy) are read too: their
samples have no enemy (Sample.enemy is None).
"""
import argparse
import math
import re
import struct
import sys
from dataclasses import dataclass
from pathlib import Path

MAGIC = 0x53524258   # "XBRS"
VERSION = 2
SAMPLE_BYTES = 288
SIZES = {1: 232, 2: 288}   # bytes of a sample, by version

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
# version 2: the followed enemy (runtime/xcx_bridge_enemy.h)
ENEMY_FIELDS = [
    ('track', '<I', 232), ('flags', '<I', 236), ('handle', '<I', 240), ('data_id', '<H', 244), ('level', '<H', 246),
    ('hp', '<i', 248), ('max_hp', '<i', 252), ('pos', '<3f', 256), ('bank', '<I', 268), ('ordinal', '<I', 272),
    ('group', '<I', 276), ('seen', '<Q', 280),
]
E_SEEN, E_START, E_GONE, E_DEPLETED, E_KEY, E_TARGETED = (1 << i for i in range(6))
ENEMY_FLAG_NAMES = ['seen', 'start', 'gone', 'depleted', 'key', 'targeted']


class FormatError(ValueError):
    pass


@dataclass
class Enemy:
    track: int
    flags: int
    handle: int
    data_id: int
    level: int
    hp: int
    max_hp: int
    pos: tuple
    bank: int
    ordinal: int
    group: int
    seen: int

    def has(self, flag):
        return bool(self.flags & flag)

    def flag_names(self):
        return [n for i, n in enumerate(ENEMY_FLAG_NAMES) if self.flags & (1 << i)]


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
    enemy: Enemy = None   # None in a version 1 sample; track 0 when no enemy is followed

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


def unpack(b, fields):
    v = {name: struct.unpack_from(fmt, b, off) for name, fmt, off in fields}
    return {k: (x[0] if len(x) == 1 else x) for k, x in v.items()}


def sample_bytes(b, offset=0):
    """The size of the sample at the start of b, from its own header (magic, version, size), checked."""
    if len(b) < 8:
        raise FormatError(f'offset {offset}: {len(b)} bytes, too short for a sample header')
    magic, version, size = struct.unpack_from('<IHH', b, 0)
    if magic != MAGIC:
        raise FormatError(f'offset {offset}: magic {magic:#010x}, not {MAGIC:#010x}')
    if version not in SIZES:
        raise FormatError(f'offset {offset}: version {version}, this reader knows {sorted(SIZES)}')
    if size != SIZES[version]:
        raise FormatError(f'offset {offset}: sample size {size}, version {version} has {SIZES[version]}')
    return size


def parse_sample(b, offset=0):
    size = sample_bytes(b, offset)
    if len(b) < size:
        raise FormatError(f'offset {offset}: {len(b)} bytes, a sample is {size}')
    v = unpack(b, FIELDS)
    version = v['version']
    for k in ('magic', 'version', 'bytes'):
        del v[k]
    v['build'] = v['build'].rstrip(b'\0').decode('ascii', 'replace')
    if version >= 2:
        v['enemy'] = Enemy(**unpack(b, ENEMY_FIELDS))
    return Sample(**v)


def read(path):
    """The samples of a recording, and a note when its last sample is cut short (the game still writing). Every sample
    of one recording has the size of its first."""
    data = Path(path).read_bytes()
    if not data:
        return [], ''
    size = sample_bytes(data)
    whole = len(data) - len(data) % size
    out = [parse_sample(data[o:o + size], o) for o in range(0, whole, size)]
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
    return bad + check_enemies(samples)


def tracks(samples):
    """The enemy tracks of a recording, in order: {track: [samples that carry it]}."""
    out = {}
    for s in samples:
        if s.enemy and s.enemy.track:
            out.setdefault(s.enemy.track, []).append(s)
    return out


def check_enemies(samples):
    """The enemy tracks' rules (runtime/xcx_bridge_enemy.h): a track begins once, with a sample that saw its enemy,
    keeps one handle and one spawn key, ends at most once and never comes back; tracks are numbered in the order they
    begin; a track whose sample is not loaded has ended."""
    bad = []
    order = []
    for t, ss in tracks(samples).items():
        order.append(t)
        first = ss[0].enemy
        if not (first.has(E_START) and first.has(E_SEEN)):
            bad.append(f'seq {ss[0].seq}: enemy track {t} begins without start and seen')
        if any(s.enemy.has(E_START) for s in ss[1:]):
            bad.append(f'enemy track {t} begins twice')
        if len({s.enemy.handle for s in ss}) != 1:
            bad.append(f'enemy track {t} changes handle')
        keys = {(s.enemy.bank, s.enemy.ordinal, s.enemy.group) for s in ss if s.enemy.has(E_KEY)}
        if len(keys) > 1:
            bad.append(f'enemy track {t} changes spawn key: {sorted(keys)}')
        gone = [i for i, s in enumerate(ss) if s.enemy.has(E_GONE)]
        if gone and gone[0] != len(ss) - 1:
            bad.append(f'seq {ss[gone[0] + 1].seq}: enemy track {t} after it ended')
        if any(a.seq + 1 != b.seq for a, b in zip(ss, ss[1:])):
            bad.append(f'enemy track {t} has a gap: it left and came back')
        for s in ss:
            e = s.enemy
            if e.has(E_SEEN) and e.seen != s.update:
                bad.append(f'seq {s.seq}: enemy seen, but its observation is of update {e.seen}')
            if e.has(E_SEEN) and e.has(E_GONE):
                bad.append(f'seq {s.seq}: enemy both seen and gone')
            if not all(math.isfinite(x) for x in e.pos):
                bad.append(f'seq {s.seq}: enemy position not finite')
            if not s.has(LOADED) and not e.has(E_GONE):
                bad.append(f'seq {s.seq}: enemy track {t} outside a loaded field')
    if order != sorted(order) or len(order) != len(set(order)):
        bad.append(f'enemy tracks out of order: {order}')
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
    for t, ss in tracks(samples).items():
        e0, e1 = ss[0].enemy, ss[-1].enemy
        key = f'spawn key {e1.bank}:{e1.ordinal} (group {e1.group})' if e1.has(E_KEY) else 'no spawn key'
        seen = sum(1 for s in ss if s.enemy.has(E_SEEN))
        end = (f'ends at seq {ss[-1].seq}, update {ss[-1].update}' if e1.has(E_GONE) else 'still followed at the end')
        print(f'  enemy track {t}: handle {e0.handle:08x}, data ID {e0.data_id}, level {e0.level}, {key}; seq '
              f'{ss[0].seq}-{ss[-1].seq}, seen in {seen} of {len(ss)}, HP {e0.hp}/{e0.max_hp} -> {e1.hp}/{e1.max_hp}'
              f'{", depleted" if e1.has(E_DEPLETED) else ""}; {end}')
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
        if s.enemy and s.enemy.track:
            e = s.enemy
            line += (f' | enemy {e.track} [{",".join(e.flag_names())}] h {e.handle:08x} id {e.data_id} hp {e.hp}/'
                     f'{e.max_hp} at {fmt3(e.pos)} seen u {e.seen}')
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


def mark_enemy(samples, shots, out, every=1):
    """Each game frame whose sample saw the enemy, as a half-size picture with the enemy's recorded position projected
    by the recorded camera (tools/xcx_viewer.py project): yellow at its feet, orange 2 m above, the track number and
    flags written beside. A ring off the enemy in the game's own picture is a wrong position, camera or pairing.
    Returns (frames drawn, frames whose rings fall inside the picture)."""
    from PIL import Image, ImageDraw
    import xcx_viewer as xv
    by_frame = {}
    for s in samples:
        if s.has(CAMERA) and s.frame and s.enemy and s.enemy.has(E_SEEN):
            by_frame.setdefault(s.frame, s)
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    drawn = inside = 0
    for n, p in enumerate(sorted(Path(shots).glob('f*.png'))):
        s = by_frame.get(int(p.stem[1:]))
        if not s or n % every:
            continue
        img = Image.open(p).convert('RGB')
        w, h = img.size
        d = ImageDraw.Draw(img)
        e = s.enemy
        pts = [xv.project(s, e.pos, w, h), xv.project(s, (e.pos[0], e.pos[1] + 2, e.pos[2]), w, h)]
        for pt, colour in zip(pts, ('yellow', 'orange')):
            if pt:
                d.ellipse((pt[0] - 14, pt[1] - 14, pt[0] + 14, pt[1] + 14), outline=colour, width=4)
        if pts[0] and 0 <= pts[0][0] < w and 0 <= pts[0][1] < h:
            inside += 1
        d.text((20, h - 40), f'seq {s.seq} frame {s.frame} track {e.track} [{",".join(e.flag_names())}] '
               f'HP {e.hp}/{e.max_hp} at {fmt3(e.pos, 1)}', fill='yellow')
        img.resize((w // 2, h // 2)).save(out / p.name)
        drawn += 1
    print(f'{drawn} game frames marked with the enemy, {inside} with its feet inside the picture -> {out}')
    return drawn, inside


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('file', type=Path)
    ap.add_argument('--dump', nargs='?', type=int, const=0, metavar='N')
    ap.add_argument('--probe', type=Path, metavar='XCX_LOG')
    ap.add_argument('--lag', action='store_true')
    ap.add_argument('--mark-enemy', nargs=2, type=Path, metavar=('SHOTS', 'OUT'))
    ap.add_argument('--every', type=int, default=1, help='with --mark-enemy: every Nth game frame')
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
    elif a.mark_enemy:
        mark_enemy(samples, *a.mark_enemy, every=a.every)
    else:
        summary(samples, note)
    return 1 if check(samples) else 0


if __name__ == '__main__':
    sys.exit(main())
