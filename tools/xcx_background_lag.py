"""How far the picture under the game's interface trails the game's camera, from a run of the game with
XCX_BRIDGE_BACKGROUND=share beside the Unreal viewer (docs/xcx-unreal-bridge.md, "The background's lag").

Inputs, all from one run:
  --recording  the game's bridge recording (XCX_BRIDGE_RECORD): the camera of each render frame
  --frames     the game's per-frame log (XCX_BRIDGE_BACKGROUND_LOG): each frame, what it showed and the picture's stamp
  --viewer-log the viewer's log (Saved/Logs/XcxViewer.log): the anchor its landmarks stand around
  --stages     optional, the viewer's per-frame log (-XcxToGameLog): the game's frame at each stage of a picture
  --shots      optional, the game's screenshots (XCX_SHOTS, f<frame>.png): the markers found in them

The log gives how late the pictures were shown (the frame shown in minus the frame of the camera they were drawn
from), how far the viewer moved its camera ahead, and with --stages where the frames went. With --shots the landmarks
are found in the game's screenshots and compared with where the game's camera of that frame puts them: what the
player saw, in pixels of a 1920x1080 picture, split by whether the camera moved into that frame.

--simulate replays the recording instead, as if each frame's picture were shown some frames later, and scores the
ways of making up for it on the landmarks, split into turning in place and running: the picture as drawn; turned by
the camera's turn (a rotation-only warp in the game, as VR timewarp); warped through a plane at the leader's distance;
drawn from a camera moved ahead along its motion (the viewer's prediction, XcxViewerActor.cpp SetCamera); and drawn a
frame younger.
"""
import argparse
import csv
import math
import re
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import xcx_bridge_read as xbr   # noqa: E402
import xcx_viewer as xv          # noqa: E402

W, H = 1920, 1080


def k_matrix(proj):
    sx, cx, sy, cy = proj[0], proj[2], proj[5], proj[6]
    return np.array([[abs(sx), 0, math.copysign(1, sx) * cx], [0, abs(sy), math.copysign(1, sy) * cy], [0, 0, -1.0]])


def warp(now, pic):
    """xbg_warp: M's screen (ndc, 1) to N's picture, homogeneous."""
    rn = np.array(now.view).reshape(3, 4)[:, :3]
    rp = np.array(pic.view).reshape(3, 4)[:, :3]
    return k_matrix(pic.proj) @ rp @ np.linalg.inv(rn) @ np.linalg.inv(k_matrix(now.proj))


def to_ndc(s, px):   # a pixel of the picture to normalized device coordinates, the viewport filling it
    return 2 * px[0] / W - 1, 1 - 2 * px[1] / H


def from_ndc(n):
    return (n[0] + 1) / 2 * W, (1 - n[1]) / 2 * H


def full_view(s):   # the sample with its viewport set to the whole picture: the background fills the window
    return s.__class__(**{**s.__dict__, 'viewport': (0, 0, 0, 0), 'target': (0, 0)})


def stats(v, unit=' px'):
    if not len(v):
        return 'none'
    v = np.sort(np.asarray(v, float))
    return (f'median {np.median(v):.2f}{unit}, p95 {v[int(0.95 * (len(v) - 1))]:.2f}{unit}, max {v[-1]:.2f}{unit} '
            f'({len(v)})')


def find_near(img, colour, want, radius=320, spread=60):
    """The centroid of a landmark's colour within radius pixels of where it should be, or None. The game's interface
    has colours of its own (yellow objective markers among them), so the search keeps to that window, and a match
    scattered wider than a landmark's sphere (spread, the pixels' standard deviation) is not taken for one."""
    x0, y0 = int(max(0, want[0] - radius)), int(max(0, want[1] - radius))
    x1, y1 = int(min(img.shape[1], want[0] + radius)), int(min(img.shape[0], want[1] + radius))
    m = xv.colour_mask(img[y0:y1, x0:x1], colour)
    ys, xs = np.nonzero(m)
    if len(xs) < 20 or max(xs.std(), ys.std()) > spread:
        return None
    return x0 + float(xs.mean()) + 0.5, y0 + float(ys.mean()) + 0.5


def anchor_of(log):
    m = None
    for line in Path(log).read_text(encoding='utf-8', errors='replace').splitlines():
        a = re.search(r'xcx viewer: scene \d+ anchor (-?[\d.]+) (-?[\d.]+) (-?[\d.]+)', line)
        if a:
            m = tuple(float(x) for x in a.groups())
    if m is None:
        sys.exit(f'{log}: no anchor line')
    return m


def pose(s):
    """(R, C): world-to-view rotation and camera centre."""
    m = np.array(s.view).reshape(3, 4)
    return m[:, :3], -m[:, :3].T @ m[:, 3]


def with_pose(s, r, c):
    t = -r @ c
    return s.__class__(**{**s.__dict__, 'view': tuple(float(v) for v in np.hstack([r, t[:, None]]).ravel())})


def predicted(prev, cur, k):
    """The camera k frames past cur, continuing the motion from prev to cur (rotation and centre)."""
    (r0, c0), (r1, c1) = pose(prev), pose(cur)
    step = r1 @ r0.T
    return with_pose(cur, np.linalg.matrix_power(step, k) @ r1, c1 + k * (c1 - c0))


def plane_point(now, pic, q_ndc, depth):
    """Where M's screen point q (ndc) lies in N's picture if what it shows is depth metres in front of camera M."""
    k = k_matrix(now.proj)
    d = np.linalg.inv(k) @ np.array([*q_ndc, 1.0])   # a camera-space direction, z negative ahead
    x = d * (depth / -d[2])
    r, c = pose(now)
    w = r.T @ x + c
    return xv.project(pic, tuple(w), W, H)


def simulate(cam, samples, anchor, ages):
    """Each model's error for pictures drawn for frame N and shown at N + age, over the recording's camera frames."""
    lead = {}
    for s in samples:
        if s.has(xbr.CAMERA) and not s.has(xbr.CAM_REPEAT) and s.has(xbr.LEADER):
            lead.setdefault(s.frame, s.pos)
    frames = sorted(cam)
    for age in ages:
        res = {}
        for n in frames:
            m = n + age
            cn, cm, cp = cam.get(n), cam.get(m), cam.get(n - 1)
            if cm is None or cp is None or cm.view == cn.view or n not in lead or m not in lead:
                continue
            kind = 'running' if math.dist(lead[n], lead[m]) > 0.05 else 'turning'
            pr = predicted(cp, cn, age)
            younger = cam.get(n + 1)
            hinv = np.linalg.inv(warp(cm, cn))
            depth = -xv.camera_point(cm.view, lead[m])[2]
            for name, off, _ in xv.LANDMARKS:
                p = tuple(a + o for a, o in zip(anchor, off))
                if min(-xv.camera_point(c.view, p)[2] for c in (cn, cm)) < 1:
                    continue
                want, drawn = xv.project(cm, p, W, H), xv.project(cn, p, W, H)
                if not (want and drawn and 0 <= want[0] < W and 0 <= want[1] < H):
                    continue
                e = lambda q: math.hypot(q[0] - want[0], q[1] - want[1]) if q else float('nan')   # noqa: E731
                q = hinv @ np.array([*to_ndc(cn, drawn), 1.0])
                # the plane warp: the screen point whose plane point Unreal drew where the marker is; found by a
                # fixed-point step from the marker's place (one step is exact for a homography's small motion)
                g = np.array(want, float)
                for _ in range(4):
                    pp = plane_point(cm, cn, to_ndc(cm, g), depth)
                    if not pp:
                        break
                    g = g + (np.array(drawn) - np.array(pp))
                row = res.setdefault(kind, {k: [] for k in ('as drawn', 'turned', 'plane at the leader', 'predicted',
                                                             'a frame younger')})
                row['as drawn'].append(e(drawn))
                row['turned'].append(e(from_ndc(q[:2] / q[2])))
                row['plane at the leader'].append(e(tuple(g)))
                row['predicted'].append(e(xv.project(pr, p, W, H)))
                if younger is not None:
                    yd = xv.project(younger, p, W, H)
                    row['a frame younger'].append(e(yd) if age > 1 else 0.0)
        for kind, row in sorted(res.items()):
            print(f'shown {age} frames late, {kind}:')
            for name, v in row.items():
                print(f'  {name:>20}: {stats([x for x in v if x == x])}')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--recording', required=True)
    ap.add_argument('--frames', help='without it, --simulate only')
    ap.add_argument('--simulate', help='ages to replay the recording at, as 1,2,3: each model\'s error')
    ap.add_argument('--viewer-log', required=True)
    ap.add_argument('--stages')
    ap.add_argument('--shots')
    # f<N> is named after the present's count, which has moved on by one when the shot is taken: the picture in it is
    # the one logged for frame N - 1, and its landmarks fall within a pixel of that picture's camera
    ap.add_argument('--shot-offset', type=int, default=-1, help='the frame a screenshot f<N> shows is N plus this')
    a = ap.parse_args()
    samples, _ = xbr.read(a.recording)
    cam = {}
    for s in samples:
        if s.has(xbr.CAMERA) and not s.has(xbr.CAM_REPEAT):
            cam.setdefault(s.frame, full_view(s))
    anchor = anchor_of(a.viewer_log)
    if a.simulate:
        simulate(cam, samples, anchor, [int(x) for x in a.simulate.split(',')])
    if not a.frames:
        return
    rows = list(csv.DictReader(open(a.frames, encoding='utf-8')))
    shown = [r for r in rows if r['outcome'] == 'shown']
    ages = [int(r['frame']) - int(r['stamp']) for r in shown]
    print(f'{len(rows)} frames, {len(shown)} showed the picture')
    print(f'  age: {stats(ages, " frames")}')
    print(f'  camera moved ahead: {stats([float(r["ahead"]) for r in shown], " frames")}')
    if a.stages:
        st = list(csv.DictReader(open(a.stages, encoding='utf-8')))
        for name, col in (('render thread took the stamp', 'at_stamp'), ('back buffer copied', 'at_copy'),
                          ('written to the block', 'at_write')):
            print(f'  {name}: {stats([int(r[col]) - int(r["stamp"]) for r in st], " frames after the stamp")}')
    if a.shots:
        by = {int(r['frame']): r for r in rows}
        lead = {}
        for x in samples:
            if x.has(xbr.CAMERA) and not x.has(xbr.CAM_REPEAT) and x.has(xbr.LEADER):
                lead.setdefault(x.frame, x.pos)
        found = {'still': [], 'turning': [], 'running': []}
        unclear = 0
        for png in sorted(Path(a.shots).glob('f*.png')):
            f = int(png.stem[1:]) + a.shot_offset
            r, c = by.get(f), cam.get(f)
            if r is None or r['outcome'] != 'shown' or c is None:
                continue
            img = xv.load_rgb(png)
            if img.shape[1] != W:
                continue
            prev = cam.get(f - 1)
            if prev is None:
                continue
            # the camera moved into this frame: running when the leader moved too (more than 5 cm a frame)
            kind = 'still' if prev.view == c.view else 'running' if f in lead and f - 1 in lead and math.dist(
                lead[f], lead[f - 1]) > 0.05 else 'turning'
            for name, off, colour in xv.LANDMARKS:
                p = tuple(x + o for x, o in zip(anchor, off))
                want = xv.project(c, p, W, H)
                if not (want and 0 <= want[0] < W and 0 <= want[1] < H):
                    continue
                got = find_near(img, colour, want)
                if got is None:
                    unclear += 1
                else:
                    found[kind].append(math.hypot(got[0] - want[0], got[1] - want[1]))
        print(f'  screenshots: {unclear} landmarks not found clearly near their place (hidden, cut off or among the '
              f'interface\'s colours), left out')
        for kind, v in found.items():
            print(f'  screenshots, {kind}: markers against the game\'s camera of the frame: {stats(v)}')


if __name__ == '__main__':
    main()
