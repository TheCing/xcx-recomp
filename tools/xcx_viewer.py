"""The Unreal bridge viewer (unreal/XcxBridgeViewer; docs/xcx-unreal-bridge.md, "The viewer"): makes its host project,
builds it, runs it, and measures its screenshots against the game's own camera.

    python tools/xcx_viewer.py setup                  make or update the host project (outside the repo) and copy the
                                                      plugin's source into it
    python tools/xcx_viewer.py build                  setup, then build it with Unreal's build tool
    python tools/xcx_viewer.py run [args...]          the viewer in a 1920x1080 window, live (the first xcx.exe with
                                                      XCX_BRIDGE_SHARE=1), or with --replay <file.xbr>; extra args go
                                                      to the viewer (-XcxPid=, -XcxShots=, ...; XcxViewerActor.h)
    python tools/xcx_viewer.py synth <file.xbr>       write the synthetic axis test recording
    python tools/xcx_viewer.py measure <shots dir>    each screenshot's landmarks against where the game's matrices put
                                                      them; exit 1 if one is off by more than --tolerance pixels
    python tools/xcx_viewer.py axis                   synth, replay it with screenshots, measure: the axis test
    python tools/xcx_viewer.py lag <frames.csv> <recording.xbr>
                                                      live: how far behind the game's newest sample each viewer frame
                                                      was, in samples, milliseconds and landmark pixels
    python tools/xcx_viewer.py overlay <xcx.png> <viewer.png> <out.png>
                                                      the viewer's markers over a game screenshot

Where Unreal and the host project are: --engine and --project, or XCX_UE_ENGINE and XCX_UE_PROJECT, or the defaults
below. Nothing Unreal writes (Binaries, Intermediate, Saved, DerivedDataCache) goes into the repository: the plugin's
source is copied into the host project and built there.
"""
import argparse
import json
import math
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import xcx_bridge_read as xbr  # noqa: E402

PLUGIN = ROOT / 'unreal' / 'XcxBridgeViewer'
DEFAULT_ENGINE = os.environ.get('XCX_UE_ENGINE', r'D:\UnrealEngine\UE_5.9')
DEFAULT_PROJECT = os.environ.get('XCX_UE_PROJECT', r'D:\UnrealProjects\XcxViewer')
NAME = 'XcxViewer'

# The viewer's markers (XcxViewerActor.cpp): landmark offsets from the anchor in XCX metres, and colours.
LANDMARKS = [('red +x', (3.0, 0.0, 0.0), 'red'), ('green -x', (-3.0, 0.0, 0.0), 'green'),
             ('blue +y', (0.0, 2.5, 0.0), 'blue'), ('yellow +z', (0.0, 0.0, 3.0), 'yellow')]
NOSE_AHEAD, NOSE_HEIGHT = 0.6, 1.2   # the cyan nose: in front of the leader along its facing, above its feet
ENEMY_HEAD = 2.0   # the orange sphere of the followed enemy's proxy: this far above the enemy's feet


# ------------------------------------------------------------------ the game's camera, as the player's image shows it
def camera_point(view, p):
    """World point p in the game's camera space (x right, y up, looking down -z)."""
    return tuple(view[4 * i] * p[0] + view[4 * i + 1] * p[1] + view[4 * i + 2] * p[2] + view[4 * i + 3]
                 for i in range(3))


def project(s, p, width, height):
    """Where the game's camera puts world point p in a width x height picture of the frame, in pixels from the
    top-left corner (pixel centres at .5); None behind the camera. The picture has camera up at the top and camera
    right on the right whatever the signs of the projection's scale terms (XcxViewerActor.cpp SetCamera)."""
    c = camera_point(s.view, p)
    d = -c[2]
    if d <= 1e-6:
        return None
    sx, cx, sy, cy = s.proj[0], s.proj[2], s.proj[5], s.proj[6]
    nx = abs(sx) * c[0] / d - math.copysign(1, sx) * cx
    ny = abs(sy) * c[1] / d - math.copysign(1, sy) * cy
    vx, vy, vw, vh = s.viewport
    tw, th = s.target
    if not (tw and th and vw and vh):
        vx, vy, vw, vh, tw, th = 0, 0, width, height, width, height
    px = vx + (nx + 1) / 2 * vw
    py = vy + (1 - ny) / 2 * vh
    return px * width / tw, py * height / th


def enemy_lit(e):
    """Whether the viewer draws the followed enemy's sphere in full orange: a track, observed in this sample, not
    depleted and not its last sample (XcxViewerActor.cpp ShowEnemy, which dims the other cases)."""
    return bool(e and e.track and e.flags & xbr.E_SEEN and not e.flags & (xbr.E_GONE | xbr.E_DEPLETED))


def markers(s, anchor):
    """(name, colour, world point) of what the viewer draws for sample s: the landmarks around the anchor, the
    leader's nose and, while it is observed and alive, the followed enemy's sphere."""
    out = [(name, colour, tuple(a + o for a, o in zip(anchor, off))) for name, off, colour in LANDMARKS]
    f = math.radians(s.facing)
    out.append(('cyan nose', 'cyan', (s.pos[0] + NOSE_AHEAD * math.sin(f), s.pos[1] + NOSE_HEIGHT,
                                      s.pos[2] + NOSE_AHEAD * math.cos(f))))
    e = getattr(s, 'enemy', None)
    if enemy_lit(e):
        out.append(('orange enemy', 'orange', (e.pos[0], e.pos[1] + ENEMY_HEAD, e.pos[2])))
    return out


# ------------------------------------------------------------------ synthetic recording
def look_at(eye, target, up):
    """A world-to-view matrix (rows 0-2 of 3x4, row-major) for a camera at eye looking at target, as OpenGL's."""
    f = np.subtract(target, eye).astype(float)
    f /= np.linalg.norm(f)
    s = np.cross(f, up)
    s /= np.linalg.norm(s)
    u = np.cross(s, f)
    r = np.array([s, u, -f])
    t = -r @ np.asarray(eye, float)
    return tuple(float(v) for row in np.hstack([r, t[:, None]]) for v in row)


def perspective(fovy, aspect, near=0.1, far=5000.0, cx=0.0, cy=0.0):
    sy = 1 / math.tan(math.radians(fovy) / 2)
    return (sy / aspect, 0.0, cx, 0.0, 0.0, sy, cy, 0.0,
            0.0, 0.0, (far + near) / (near - far), 2 * far * near / (near - far))


def encode(enemy=None, **v):
    """One sample (runtime/xcx_bridge_format.h) from field values, the enemy's from a dict of its own; the rest zero."""
    b = bytearray(xbr.SAMPLE_BYTES)
    v = dict(magic=xbr.MAGIC, version=xbr.VERSION, bytes=xbr.SAMPLE_BYTES, **v)
    for fields, values in ((xbr.FIELDS, v), (xbr.ENEMY_FIELDS, enemy or {})):
        for name, fmt, off in fields:
            if name in values:
                x = values[name]
                struct.pack_into(fmt, b, off, *(x if isinstance(x, (tuple, list)) else (x,)))
    return bytes(b)


SYNTH_ANCHOR = (120.0, 15.0, -340.0)
# Four views of the same place: plain; from the left with a rolled camera; from above at a wide angle; an off-centre
# projection. The leader stands on the anchor facing a different way each time (never away from the camera, so the
# capsule does not hide its nose). An enemy stands near the anchor in three of them: observed, observed, depleted (drawn
# grey, so not measured); the fourth has none.
SYNTH_VIEWS = [
    dict(eye=(2, 3.5, 9), target=(0, 1, 0), up=(0, 1, 0), fovy=45, facing=0, enemy=((-1.5, -0.5, -2), 0)),
    dict(eye=(-6, 2, 7), target=(1, 0.5, -1), up=(0.2, 1, 0), fovy=50, facing=90, enemy=((2, 0, -2.5), 0)),
    dict(eye=(5, 6, 6), target=(0, 0.5, 0), up=(0, 1, 0), fovy=60, facing=45, enemy=((-2, 0, 1.5), 1)),
    dict(eye=(1, 2.5, 8), target=(0, 1, 0), up=(0, 1, 0), fovy=40, facing=300, cx=0.08, cy=-0.05),
]


def synth_samples(width=1920, height=1080):
    out = []
    flags = xbr.LOADED | xbr.LEADER | xbr.FACING | xbr.ZONE | xbr.CAMERA | xbr.VIEWPORT
    a = SYNTH_ANCHOR
    for i, v in enumerate(SYNTH_VIEWS, 1):
        eye = tuple(x + y for x, y in zip(a, v['eye']))
        target = tuple(x + y for x, y in zip(a, v['target']))
        enemy = None
        if 'enemy' in v:
            off, depleted = v['enemy']
            enemy = dict(track=1, flags=xbr.E_SEEN | (xbr.E_START if i == 1 else 0) | (xbr.E_DEPLETED if depleted else 0),
                         handle=0x8e8001d1, data_id=1986, level=10, hp=0 if depleted else 8606, max_hp=8606,
                         pos=tuple(x + y for x, y in zip(a, off)), seen=i)
        raw = encode(enemy=enemy, build=b'synth', session=0x5eed, scene=1, zone=1, flags=flags | (xbr.SCENE_START if i == 1 else 0),
                     seq=i, update=i, cam_update=i, frame=i, time_ns=i * 1_000_000_000, cam_time_ns=i * 1_000_000_000,
                     view=look_at(eye, target, v['up']),
                     proj=perspective(v['fovy'], width / height, cx=v.get('cx', 0.0), cy=v.get('cy', 0.0)),
                     viewport=(0.0, 0.0, float(width), float(height)), target=(width, height), pos=a,
                     facing=float(v['facing']))
        s = xbr.parse_sample(raw)
        for name, _, p in markers(s, a):   # every marker well inside the picture
            q = project(s, p, width, height)
            if not q or not (40 < q[0] < width - 40 and 40 < q[1] < height - 40):
                raise AssertionError(f'synthetic view {i}: {name} at {q}, not well inside the picture')
        out.append(raw)
    return out


# ------------------------------------------------------------------ screenshots
def load_rgb(path):
    from PIL import Image
    with Image.open(path) as im:
        return np.asarray(im.convert('RGB')).astype(np.int16)


COLOURS = {   # (channel needs high, channels need low)
    'red': ((0,), (1, 2)), 'green': ((1,), (0, 2)), 'blue': ((2,), (0, 1)),
    'yellow': ((0, 1), (2,)), 'magenta': ((0, 2), (1,)), 'cyan': ((1, 2), (0,)),
}
# Orange, the enemy's sphere (linear 1, 0.2, 0: about 255, 124, 0 on screen), is told from red by hue, green over
# red, which holds at every shade: the sphere's darker rim (some 170, 84, 25) has red's low green but the same ratio,
# about 0.49, while the red landmark's rim stays near 0.16. So red needs a ratio below RED_GREEN and orange one inside
# ORANGE_GREEN.
RED_GREEN = 0.3
ORANGE_GREEN = (0.35, 0.65)


def colour_mask(img, colour, hi=150, lo=90):
    r, g = img[:, :, 0], img[:, :, 1]
    if colour == 'orange':
        return (r > hi) & (g > ORANGE_GREEN[0] * r) & (g < ORANGE_GREEN[1] * r) & (img[:, :, 2] < lo)
    high, low = COLOURS[colour]
    m = np.ones(img.shape[:2], bool)
    for c in high:
        m &= img[:, :, c] > hi
    for c in low:
        m &= img[:, :, c] < lo
    if colour == 'red':
        m &= g < RED_GREEN * r
    return m


def touches(a, b, gap=2):
    """Whether any pixel of mask a lies within gap pixels of mask b."""
    g = b.copy()
    for _ in range(gap):
        g = g | np.roll(g, 1, 0) | np.roll(g, -1, 0) | np.roll(g, 1, 1) | np.roll(g, -1, 1)
    return bool((a & g).any())


def find_colour(img, colour, hi=150, lo=90):
    """Centroid (x, y; pixel centres at .5) and pixel count of the pixels of a pure colour; None when there are none."""
    m = colour_mask(img, colour, hi, lo)
    n = int(m.sum())
    if not n:
        return None
    ys, xs = np.nonzero(m)
    return float(xs.mean()) + 0.5, float(ys.mean()) + 0.5, n


def read_shots(folder):
    folder = Path(folder)
    lines = (folder / 'shots.jsonl').read_text(encoding='utf-8-sig').splitlines()
    return [json.loads(x) for x in lines if x.strip()]


def still_seqs(recording, span=10):
    """Sequence numbers at which the camera and the leader had not moved for the last span samples (from the game's
    own recording of the run)."""
    samples, _ = xbr.read(recording)
    out = set()
    for i in range(span, len(samples)):
        a, b = samples[i - span], samples[i]
        if a.scene == b.scene and a.view == b.view and a.pos == b.pos and all(
                samples[j].view == b.view for j in range(i - span, i)):
            out.add(b.seq)
    return out


def measure(folder, tolerance=2.0, quiet=False, recording=None):
    """Per screenshot and marker: expected pixel, found pixel, error. A marker the capsule overlaps (its centroid
    would move) is left out. With the game's recording, shots are split into still (camera and leader unmoved for 10
    samples) and moving, and only still ones are held to the tolerance. Returns (rows, worst error, problems)."""
    rows, problems, worst = [], [], 0.0
    still = still_seqs(recording) if recording else None
    skipped = {'behind the capsule': 0, 'touching the capsule': 0}
    for shot in read_shots(folder):
        png = Path(shot['png'])
        if not png.exists():
            problems.append(f'{png.name}: missing')
            continue
        s = xbr.parse_sample(Path(shot['sample']).read_bytes())
        img = load_rgb(png)
        h, w = img.shape[:2]
        if not shot.get('has_anchor', True):
            problems.append(f'{png.name}: the viewer had no anchor')
            continue
        capsule = colour_mask(img, 'magenta')
        moving = still is not None and s.seq not in still
        for name, colour, p in markers(s, shot['anchor']):
            want = project(s, p, w, h)
            got = find_colour(img, colour)
            if want is None or not (0 <= want[0] < w and 0 <= want[1] < h):
                continue   # off the picture: not drawn there either
            if got is None:
                if capsule[int(want[1]), int(want[0])]:
                    skipped['behind the capsule'] += 1
                    continue
                problems.append(f'{png.name}: {name} expected at {want[0]:.1f} {want[1]:.1f}, not found')
                continue
            if colour != 'magenta' and touches(colour_mask(img, colour), capsule):
                skipped['touching the capsule'] += 1
                continue
            err = math.hypot(got[0] - want[0], got[1] - want[1])
            rows.append((png.name, s.seq, name + (' (moving)' if moving else ''), want, got, err))
            if moving:
                continue
            worst = max(worst, err)
            if err > tolerance:
                problems.append(f'{png.name}: {name} at {got[0]:.1f} {got[1]:.1f}, expected {want[0]:.1f} '
                                f'{want[1]:.1f}: {err:.2f} px')
    if not quiet:
        for name, seq, mark, want, got, err in rows:
            print(f'{name:>18} seq {seq:>6} {mark:>10}: expected {want[0]:8.2f} {want[1]:8.2f}  found '
                  f'{got[0]:8.2f} {got[1]:8.2f} ({got[2]:5d} px)  error {err:5.2f}')
        still_rows = [r for r in rows if not r[2].endswith('(moving)')]
        moving_rows = [r for r in rows if r[2].endswith('(moving)')]
        print(f'{len(still_rows)} markers in {len({r[0] for r in still_rows})} '
              f'{"still " if still is not None else ""}screenshots, worst error {worst:.2f} px (tolerance {tolerance})')
        if moving_rows:
            e = np.array([r[5] for r in moving_rows])
            print(f'{len(moving_rows)} markers in {len({r[0] for r in moving_rows})} moving screenshots: median '
                  f'{np.median(e):.2f} px, max {e.max():.2f} px (not held to the tolerance)')
        if any(skipped.values()):
            print('left out: ' + ', '.join(f'{n} {k}' for k, n in skipped.items() if n))
        for p in problems:
            print('PROBLEM ' + p)
    return rows, worst, problems


def lag(frames_csv, recording):
    """Live: per viewer frame, the camera it drew against the one the game had on screen at that moment (the newest
    sample whose camera the game had finished drawing by then, by the game's own recording of the same run, which
    shares the viewer's clock): updates behind, the age of the drawn camera, and how far the landmarks and the nose
    sat from where the game's camera put them. The game's own display latency is not included: both are taken at
    the time the frame is finished, not when it reaches the screen."""
    samples, _ = xbr.read(recording)
    samples = [s for s in samples if s.has(xbr.CAMERA)]
    by_seq = {s.seq: s for s in samples}
    order = sorted(samples, key=lambda s: s.cam_time_ns)
    times = np.array([s.cam_time_ns for s in order], dtype=np.int64)
    behind, ages, px = [], [], []
    anchors = {}
    for s in samples:
        if s.has(xbr.LOADED | xbr.LEADER):
            anchors.setdefault((s.session, s.scene), s.pos)
    for line in Path(frames_csv).read_text().splitlines()[1:]:
        tick, seq, _, _, _ = (int(x) for x in line.split(','))
        drawn = by_seq.get(seq)
        i = int(np.searchsorted(times, tick, side='right')) - 1
        if drawn is None or i < 0:
            continue
        shown = order[i]
        if shown.scene != drawn.scene or (drawn.session, drawn.scene) not in anchors:
            continue
        behind.append(shown.update - drawn.update)
        ages.append((tick - drawn.cam_time_ns) / 1e6)
        for (_, _, p), (_, _, q) in zip(markers(drawn, anchors[(drawn.session, drawn.scene)]),
                                        markers(shown, anchors[(drawn.session, drawn.scene)])):
            if -camera_point(drawn.view, p)[2] < 1 or -camera_point(shown.view, q)[2] < 1:
                continue   # within a metre of the camera
            a, b = project(drawn, p, 1920, 1080), project(shown, q, 1920, 1080)
            if a and b and 0 <= a[0] < 1920 and 0 <= a[1] < 1080:
                px.append(math.hypot(a[0] - b[0], a[1] - b[1]))

    def stats(v, unit):
        if not v:
            return 'none'
        v = np.sort(np.asarray(v, float))
        return (f'median {np.median(v):.2f}{unit}, p95 {v[int(0.95 * (len(v) - 1))]:.2f}{unit}, '
                f'max {v[-1]:.2f}{unit}')
    print(f'{len(behind)} viewer frames')
    print(f'  game updates behind the game: {stats(behind, "")}')
    print(f'  age of the drawn camera:      {stats(ages, " ms")}')
    print(f'  marker shift (1080p):         {stats(px, " px")}')
    moving = [x for x in px if x > 0.01]
    print(f'  ... in frames where it moved: {stats(moving, " px")} ({len(moving)} marker frames)')
    # The scale of it: how far the markers move from one game update to the next while the camera moves, that is
    # the error one update of lag would make.
    step = []
    for a, b in zip(samples, samples[1:]):
        key = (a.session, a.scene)
        if b.scene != a.scene or key not in anchors or a.view == b.view:
            continue
        for (_, _, p), (_, _, q) in zip(markers(a, anchors[key]), markers(b, anchors[key])):
            if -camera_point(a.view, p)[2] < 1 or -camera_point(b.view, q)[2] < 1:
                continue
            u, v = project(a, p, 1920, 1080), project(b, q, 1920, 1080)
            if u and v and 0 <= u[0] < 1920 and 0 <= u[1] < 1080:
                step.append(math.hypot(u[0] - v[0], u[1] - v[1]))
    print(f'  one update of camera motion:  {stats(step, " px")} ({len(step)} marker updates)')
    return behind, ages, px


def overlay(game_png, viewer_png, out_png):
    """The viewer's coloured pixels painted over the game's picture (scaled to it), for a look at whether the capsule
    stands where the character does."""
    from PIL import Image
    g = Image.open(game_png).convert('RGB')
    v = Image.open(viewer_png).convert('RGB').resize(g.size, Image.NEAREST)
    gv, vv = np.asarray(g).copy(), np.asarray(v).astype(np.int16)
    mask = np.zeros(gv.shape[:2], bool)
    for colour in COLOURS:
        high, low = COLOURS[colour]
        m = np.ones(mask.shape, bool)
        for c in high:
            m &= vv[:, :, c] > 150
        for c in low:
            m &= vv[:, :, c] < 90
        mask |= m
    gv[mask] = (gv[mask] // 2 + vv[mask].astype(np.uint8) // 2)
    Image.fromarray(gv).save(out_png)
    print(f'{out_png}: {int(mask.sum())} viewer pixels over {game_png}')


# ------------------------------------------------------------------ host project
def project_files(engine_version):
    target = '''using UnrealBuildTool;

public class {cls} : TargetRules
{{
	public {cls}(TargetInfo Target) : base(Target)
	{{
		Type = TargetType.{type};
		DefaultBuildSettings = BuildSettingsVersion.Latest;
		IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
		ExtraModuleNames.Add("{name}");
	}}
}}
'''
    return {
        f'{NAME}.uproject': json.dumps({
            'FileVersion': 3, 'EngineAssociation': engine_version, 'Category': '',
            'Description': 'Host project for the XCX bridge viewer plugin (tools/xcx_viewer.py makes it).',
            'Modules': [{'Name': NAME, 'Type': 'Runtime', 'LoadingPhase': 'Default'}],
            'Plugins': [{'Name': 'XcxBridgeViewer', 'Enabled': True}]}, indent='\t') + '\n',
        f'Source/{NAME}.Target.cs': target.format(cls=f'{NAME}Target', type='Game', name=NAME),
        f'Source/{NAME}Editor.Target.cs': target.format(cls=f'{NAME}EditorTarget', type='Editor', name=NAME),
        f'Source/{NAME}/{NAME}.Build.cs': f'''using UnrealBuildTool;

public class {NAME} : ModuleRules
{{
	public {NAME}(ReadOnlyTargetRules Target) : base(Target)
	{{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] {{ "Core", "CoreUObject", "Engine" }});
	}}
}}
''',
        f'Source/{NAME}/{NAME}.cpp': f'''#include "Modules/ModuleManager.h"

IMPLEMENT_PRIMARY_GAME_MODULE(FDefaultGameModuleImpl, {NAME}, "{NAME}");
''',
        # The engine's empty map; the viewer's local player (the game's projection matrix as is); no motion blur,
        # exposure or temporal anti-aliasing to move an edge.
        'Config/DefaultEngine.ini': '''[/Script/EngineSettings.GameMapsSettings]
GameDefaultMap=/Engine/Maps/Entry
EditorStartupMap=/Engine/Maps/Entry
GlobalDefaultGameMode=/Script/Engine.GameModeBase

[/Script/Engine.Engine]
LocalPlayerClassName=/Script/XcxBridgeViewer.XcxViewerLocalPlayer

[/Script/Engine.RendererSettings]
r.DefaultFeature.MotionBlur=False
r.DefaultFeature.AutoExposure=False
r.AntiAliasingMethod=0
''',
        'Config/DefaultGame.ini': '''[/Script/EngineSettings.GeneralProjectSettings]
ProjectName=XCX Bridge Viewer
''',
    }


def setup(engine, project):
    engine, project = Path(engine), Path(project)
    if not (engine / 'Engine' / 'Binaries' / 'Win64' / 'UnrealEditor.exe').exists():
        sys.exit(f'no Unreal editor under {engine} (--engine, XCX_UE_ENGINE)')
    version = '.'.join(engine.name.split('_')[-1].split('.')[:2]) if '_' in engine.name else '5.9'
    for rel, text in project_files(version).items():
        p = project / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        if not p.exists() or p.read_text(encoding='utf-8') != text:
            p.write_text(text, encoding='utf-8', newline='\n')
    # The plugin's source, copied: building it in place would put Unreal's output into the repository.
    dst = project / 'Plugins' / 'XcxBridgeViewer'
    want = {p.relative_to(PLUGIN) for p in PLUGIN.rglob('*') if p.is_file()}
    if (dst / 'Source').exists():
        for p in list((dst / 'Source').rglob('*')):
            if p.is_file() and p.relative_to(dst) not in want:
                p.unlink()
    for rel in want:
        src, out = PLUGIN / rel, dst / rel
        out.parent.mkdir(parents=True, exist_ok=True)
        if not out.exists() or out.read_bytes() != src.read_bytes():
            shutil.copyfile(src, out)
    print(f'{project}: host project ready, plugin source copied ({len(want)} files)')
    return project / f'{NAME}.uproject'


def build(engine, project):
    uproject = setup(engine, project)
    bat = Path(engine) / 'Engine' / 'Build' / 'BatchFiles' / 'Build.bat'
    cmd = [str(bat), f'{NAME}Editor', 'Win64', 'Development', f'-Project={uproject}', '-WaitMutex', '-NoHotReload']
    print(' '.join(cmd), flush=True)
    return subprocess.run(cmd).returncode


def run(engine, project, extra, replay=None, timeout=None, window=(1920, 1080)):
    uproject = Path(project) / f'{NAME}.uproject'
    exe = Path(engine) / 'Engine' / 'Binaries' / 'Win64' / 'UnrealEditor.exe'
    cmd = [str(exe), str(uproject), '-game', '-windowed', f'-ResX={window[0]}', f'-ResY={window[1]}', '-WinX=40',
           '-WinY=40', '-NoSplash', '-unattended', '-nosound', '-log', '-ForceRes']
    if replay:
        cmd.append(f'-XcxReplay={Path(replay).resolve()}')
    cmd += extra
    print(' '.join(cmd), flush=True)
    return subprocess.run(cmd, timeout=timeout).returncode


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--engine', default=DEFAULT_ENGINE)
    ap.add_argument('--project', default=DEFAULT_PROJECT)
    sub = ap.add_subparsers(dest='cmd', required=True)
    sub.add_parser('setup')
    sub.add_parser('build')
    r = sub.add_parser('run')
    r.add_argument('--replay')
    r.add_argument('extra', nargs=argparse.REMAINDER)
    s = sub.add_parser('synth')
    s.add_argument('out')
    m = sub.add_parser('measure')
    m.add_argument('folder')
    m.add_argument('--tolerance', type=float, default=2.0)
    m.add_argument('--recording', help="the game's .xbr of the same run: report still and moving shots apart")
    x = sub.add_parser('axis')
    x.add_argument('--out', default=str(ROOT / 'build' / 'xcx-viewer' / 'axis'))
    x.add_argument('--tolerance', type=float, default=2.0)
    g = sub.add_parser('lag')
    g.add_argument('frames')
    g.add_argument('recording')
    o = sub.add_parser('overlay')
    o.add_argument('game')
    o.add_argument('viewer')
    o.add_argument('out')
    a, unknown = ap.parse_known_args(argv)
    if unknown and a.cmd != 'run':
        ap.error(f'unrecognized arguments: {" ".join(unknown)}')

    if a.cmd == 'setup':
        setup(a.engine, a.project)
    elif a.cmd == 'build':
        return build(a.engine, a.project)
    elif a.cmd == 'run':
        extra = [e for e in a.extra + unknown if e != '--']
        return run(a.engine, a.project, extra, a.replay)
    elif a.cmd == 'synth':
        Path(a.out).parent.mkdir(parents=True, exist_ok=True)
        Path(a.out).write_bytes(b''.join(synth_samples()))
        print(f'{a.out}: {len(SYNTH_VIEWS)} synthetic samples')
    elif a.cmd == 'measure':
        _, _, problems = measure(a.folder, a.tolerance, recording=a.recording)
        return 1 if problems else 0
    elif a.cmd == 'axis':
        out = Path(a.out)
        if out.exists():
            shutil.rmtree(out)
        shots = out / 'shots'
        shots.mkdir(parents=True)
        rec = out / 'axis.xbr'
        rec.write_bytes(b''.join(synth_samples()))
        seqs = ','.join(str(i) for i in range(1, len(SYNTH_VIEWS) + 1))
        rc = run(a.engine, a.project, [f'-XcxShots={shots}', f'-XcxShotSeqs={seqs}', '-XcxNoText', '-XcxSeconds=1500'],
                 replay=rec, timeout=1800)
        if not (shots / 'done.txt').exists():
            print(f'the viewer stopped before its last screenshot (exit {rc})')
            return 1
        _, worst, problems = measure(shots, a.tolerance)
        print('axis test: ' + ('FAIL' if problems else 'ok'))
        return 1 if problems else 0
    elif a.cmd == 'lag':
        lag(a.frames, a.recording)
    elif a.cmd == 'overlay':
        overlay(a.game, a.viewer, a.out)
    return 0


if __name__ == '__main__':
    sys.exit(main())
