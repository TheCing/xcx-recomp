"""The bridge viewer's shoreline sample (docs/xcx-unreal-bridge.md, "The shoreline sample"): one patch of the game's
collision and its sea, cut out for the Unreal viewer, and measured against the game's own pictures.

    python tools/xcx_shoreline.py export --romfs <install>/romfs --at x,z --radius r --out <file.xsm>
        (.venv-py314: it reads the game's archive) the collision triangles of the region files around (x, z), and the
        sea, as an .xsm file for the viewer's -XcxSample=. Write it outside the repository (the host project on D:,
        or build/): it is made from the game's data.
    python tools/xcx_shoreline.py measure <file.xsm> <recording.xbr> <game shots dir> <viewer shots dir>
        (.venv) each still viewer screenshot against the game's own frame with the same camera: the waterline column
        by column, three rocks by their top and bottom edges, and the leader's foot contact; exit 1 if a still
        picture's waterline, a rock's bottom edge or the feet are off by more than --tolerance pixels (rock tops are
        reported, not checked: the collision shape is a hull around the drawn rock).

What it reads of the game (no game data is in this file):
- The region collision files map/mapcoli/<name>.wihkar (tools/map_pieces.py coli_view and _ColiSrc, the layout of
  docs/map-mods.md, "Collision"): each body's compound of mesh instances (rotation, translation, scale, mesh), and
  the meshes' triangles (tools/havok_mesh.py decode). Bodies named "ground" are the terrain; "lodNoDoll" and
  "lodNoInner" the rocks, cliffs and trees placed on it; "wall" the world's edge (its sections use another layout,
  left out).
- The sea: the sea-wide file ma00a_grd holds two flat "ground" planes over the whole world, at -80 and -130. The
  upper one is the water's surface: a party warped over the sea settles swimming 0.99 m below it (the leader at
  -80.988, docs: "The shoreline sample"), and the shoreline it makes with the beach's collision falls on the game's
  own picture of the water's edge.

The .xsm file (ours; little-endian): "XSM1", u32 version 1, f32 sea height, then u32 part count and per part a u32
kind (0 ground, 1 rock, 2 water), a u32 triangle count and the triangles as 9 f32 each (XCX metres, x y z per
corner). The water part is one square at the sea height, 2 x radius a side.
"""
import argparse
import json
import math
import os
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
sys.path.insert(0, str(ROOT))

MAGIC, VERSION = b'XSM1', 1
GROUND, ROCK, WATER = 0, 1, 2
KIND_OF_BODY = {b'ground': GROUND, b'lodNoDoll': ROCK, b'lodNoInner': ROCK}
SEA_FILE = 'ma00a_grd'
WORLD_PLANE = 5000.0     # a flat mesh wider than this (metres, x and z) is one of the sea file's world-wide planes
REGIONS = ('ma00a_grd', 'ma01a_grd', 'ma02a_grd')


# ------------------------------------------------------------------ export (the game's archive)
def placed_meshes(raw):
    """(body name, mesh offset, rotation, translation, scale, box lo, box hi, data) of every mesh instance of a
    collision file's compound bodies."""
    import map_pieces as mp
    v = mp.coli_view(raw)
    src = mp._ColiSrc(v, mp._type_table(v))
    d = src.d
    for sb in src.bodies:
        if sb is None:
            continue
        for i in range(sb['cnt']):
            e = sb['ia'] + mp._INST * i
            q = struct.unpack_from('<4f', d, e)
            t = struct.unpack_from('<3f', d, e + 16)
            sc = struct.unpack_from('<3f', d, e + 32)
            mo = e + 48 + struct.unpack_from('<q', d, e + 48)[0]
            m = src.mesh(mo)
            if not m['ok']:
                continue
            lo, hi = mp._placed_box(m, q, sc, t)
            yield sb['name'] or b'', mo, q, t, sc, lo, hi, d


def world_triangles(d, mo, q, t, sc):
    import havok_mesh
    import map_pieces as mp
    for tri in havok_mesh.decode(d, mo)[0]:
        yield tuple(tuple(a + b for a, b in zip(mp._qturn(q, [p[k] * sc[k] for k in range(3)]), t)) for p in tri)


def sea_height(raw):
    """The upper of the sea file's world-wide flat planes."""
    planes = [lo[1] for name, _, _, _, _, lo, hi, _ in placed_meshes(raw)
              if name == b'ground' and hi[1] - lo[1] < 1e-3 and hi[0] - lo[0] > WORLD_PLANE and hi[2] - lo[2] > WORLD_PLANE]
    if not planes:
        raise SystemExit('%s: no world-wide flat plane, so no sea height' % SEA_FILE)
    return max(planes)


def cmd_export(a):
    import beard_mod
    cx, cz = (float(v) for v in a.at.split(','))
    r = a.radius
    arc = beard_mod.Archive(a.romfs)
    parts = {GROUND: [], ROCK: []}
    sea = None
    for name in a.regions:
        raw = arc.get('/map/mapcoli/%s.wihkar' % name)
        if name == SEA_FILE:
            sea = sea_height(raw)
        n = 0
        for body, mo, q, t, sc, lo, hi, d in placed_meshes(raw):
            kind = KIND_OF_BODY.get(body)
            if kind is None:
                continue
            if hi[1] - lo[1] < 1e-3 and hi[0] - lo[0] > WORLD_PLANE:
                continue      # the sea file's planes: the water is drawn as its own part
            if math.hypot(max(lo[0] - cx, 0, cx - hi[0]), max(lo[2] - cz, 0, cz - hi[2])) > r:
                continue
            for tri in world_triangles(d, mo, q, t, sc):
                xs, zs = [p[0] for p in tri], [p[2] for p in tri]   # large terrain triangles: their box reaches in
                if math.hypot(max(min(xs) - cx, 0, cx - max(xs)), max(min(zs) - cz, 0, cz - max(zs))) <= r:
                    parts[kind].append(tri)
                    n += 1
        print('%s: %d triangles' % (name, n))
    if sea is None:
        with_sea = arc.get('/map/mapcoli/%s.wihkar' % SEA_FILE)
        sea = sea_height(with_sea)
    w = [(cx - r, sea, cz - r), (cx + r, sea, cz - r), (cx + r, sea, cz + r), (cx - r, sea, cz + r)]
    water = [(w[0], w[2], w[1]), (w[0], w[3], w[2])]
    write_xsm(a.out, sea, {GROUND: parts[GROUND], ROCK: parts[ROCK], WATER: water})
    print('sea at %.3f; %d ground and %d rock triangles within %g m of (%g, %g) -> %s' %
          (sea, len(parts[GROUND]), len(parts[ROCK]), r, cx, cz, a.out))


def write_xsm(path, sea, parts):
    """parts: {kind: [triangle, ...]}, a triangle three (x, y, z) corners."""
    out = bytearray(MAGIC + struct.pack('<IfI', VERSION, sea, len(parts)))
    for kind, tris in parts.items():
        out += struct.pack('<II', kind, len(tris))
        for tri in tris:
            out += struct.pack('<9f', *(c for p in tri for c in p))
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_bytes(out)


def read_xsm(path):
    b = Path(path).read_bytes()
    if b[:4] != MAGIC:
        raise SystemExit('%s: not an .xsm file' % path)
    version, sea, nparts = struct.unpack_from('<IfI', b, 4)
    if version != VERSION:
        raise SystemExit('%s: version %d, this tool reads %d' % (path, version, VERSION))
    o, parts = 16, {}
    for _ in range(nparts):
        kind, n = struct.unpack_from('<II', b, o)
        o += 8
        f = struct.unpack_from('<%df' % (9 * n), b, o)
        o += 36 * n
        parts[kind] = [tuple(tuple(f[9 * i + 3 * k:9 * i + 3 * k + 3]) for k in range(3)) for i in range(n)]
    return sea, parts


# ------------------------------------------------------------------ measure (numpy)
# The viewer's flat colours (XcxViewerActor.cpp, SampleColors), as they come out in its unlit screenshots (sRGB).
VIEW_GROUND, VIEW_ROCK, VIEW_WATER = (226, 208, 162), (140, 140, 140), (41, 122, 162)


def ground_below(tris, x, z):
    """The highest ground or rock triangle under (x, z), or None."""
    best = None
    for a, b, c in tris:
        d = (b[2] - c[2]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[2] - c[2])
        if abs(d) < 1e-12:
            continue
        u = ((b[2] - c[2]) * (x - c[0]) + (c[0] - b[0]) * (z - c[2])) / d
        v = ((c[2] - a[2]) * (x - c[0]) + (a[0] - c[0]) * (z - c[2])) / d
        w = 1 - u - v
        if min(u, v, w) >= -1e-9:
            y = u * a[1] + v * b[1] + w * c[1]
            best = y if best is None else max(best, y)
    return best


def classify_viewer(img):
    """Per pixel of a viewer screenshot: 0 ground, 1 rock, 2 water, -1 other (sky, capsule, text)."""
    import numpy as np
    px = img.astype(int)
    pal = np.array([VIEW_GROUND, VIEW_ROCK, VIEW_WATER])
    dist = ((px[:, :, None, :] - pal[None, None]) ** 2).sum(-1)
    k = dist.argmin(-1)
    return np.where(dist.min(-1) < 30 ** 2, k, -1)


def game_masks(img):
    """The game's own picture: sand (warm and light) and water (cool), by colour."""
    r, g, b = (img[:, :, i].astype(int) for i in range(3))
    lum = (r + g + b) / 3
    return (lum > 150) & (r > b + 15), (b > r + 5) & (lum < 170)


def waterline(sand, water, cols, top=0):
    """Per column: the first row from `top` down of four sand rows with water within 12 rows above, or None."""
    out = {}
    h = sand.shape[0]
    for x in cols:
        for y in range(top + 12, h - 4):
            if sand[y:y + 4, x].all() and water[y - 12:y, x].any():
                out[x] = y
                break
    return out


def cmd_measure(a):
    import numpy as np
    from PIL import Image
    import xcx_bridge_read as xbr
    import xcx_viewer as xv
    _, parts = read_xsm(a.xsm)
    solid = parts.get(GROUND, []) + parts.get(ROCK, [])
    samples, _ = xbr.read(a.recording)
    by_frame = {}
    for s in samples:
        if s.has(xbr.CAMERA) and s.frame:
            by_frame.setdefault(s.frame, s)
    game_shots = {}
    for p in sorted(Path(a.game_shots).glob('f*.png')):
        s = by_frame.get(int(p.stem[1:]))
        if s:
            game_shots[p] = s
    rows = [json.loads(line) for line in (Path(a.viewer_shots) / 'shots.jsonl').read_text().splitlines() if line]
    still = xv.still_seqs(a.recording)
    report, worst, done = [], 0.0, set()
    for row in rows:
        vs = xbr.read(row['sample'])[0][0]
        if vs.seq not in still or not vs.has(xbr.LEADER):
            continue
        match = [(p, s) for p, s in game_shots.items() if s.view == vs.view and s.proj == vs.proj and s.scene == vs.scene]
        if not match:
            continue
        gp, gs = match[0]
        if gp in done:              # one viewer picture for each of the game's: the others show the same view
            continue
        done.add(gp)
        gimg = np.asarray(Image.open(gp).convert('RGB'))
        vimg = np.asarray(Image.open(row['png']).convert('RGB').resize((gimg.shape[1], gimg.shape[0]), Image.NEAREST))
        H, W = gimg.shape[:2]
        cls = classify_viewer(vimg)
        sand, water = game_masks(gimg)
        line = {'viewer': Path(row['png']).name, 'game': gp.name, 'seq': vs.seq}
        # the waterline: the viewer's water/ground edge against the game's, in the columns where both show one, and
        # where the game's edge is near the viewer's (a character or the Skell in front of the beach is skipped)
        ve = waterline(cls == GROUND, cls == WATER, range(W))
        ge = waterline(sand, water, range(W))
        d = [ge[x] - ve[x] for x in ve if x in ge and abs(ge[x] - ve[x]) <= a.window]
        if len(d) >= a.min_columns:
            line['waterline'] = {'columns': len(d), 'median_px': float(np.median(d)),
                                 'median_abs_px': float(np.median(np.abs(d)))}
            worst = max(worst, abs(float(np.median(d))))
        # rocks: the three largest patches of rock in the viewer's picture. Their outline is crisp there; in the
        # game's picture the rock's texture, the sand's and the water's colours change with the light, so the
        # game's outline is taken as the strongest change of colour down each column near the viewer's top edge
        # (rock against water or sand behind it) and bottom edge (rock against the sand in front). The offset is the
        # median over the columns, for each edge; a column with a character or the Skell near the edge is skipped.
        comps = components(cls == ROCK)
        found = []
        grad = column_gradient(gimg)
        for comp in sorted(comps, key=len, reverse=True):
            if len(comp) < a.min_rock_px:
                break
            edges = rock_edges(comp, grad, gimg, a.edge_window)
            if not edges:
                continue
            found.append(edges)
            # The bottom edge, where the rock meets the sand, is checked; the top is reported only: a collision
            # shape is a hull around the drawn rock, a little above it in places (up to 7 px in the docs' runs).
            if edges.get('bottom_px') is not None:
                worst = max(worst, abs(edges['bottom_px']))
            if len(found) == 3:
                break
        line['rocks'] = found
        # the leader's feet: its height against the collision under it, in metres and in pixels on screen
        gy = ground_below(solid, vs.pos[0], vs.pos[2])
        if gy is not None:
            a2 = xv.project(gs, vs.pos, W, H)
            b2 = xv.project(gs, (vs.pos[0], gy, vs.pos[2]), W, H)
            line['feet'] = {'leader_y': round(vs.pos[1], 3), 'ground_y': round(gy, 3), 'gap_m': round(vs.pos[1] - gy, 3),
                            'gap_px': round(math.hypot(a2[0] - b2[0], a2[1] - b2[1]), 2) if a2 and b2 else None}
            if line['feet']['gap_px'] is not None:
                worst = max(worst, line['feet']['gap_px'])
        report.append(line)
        print(json.dumps(line))
    if not report:
        raise SystemExit('no still viewer screenshot has a game frame with the same camera')
    ok = worst <= a.tolerance
    print('%d pictures; worst waterline, rock bottom or feet offset %.2f px (tolerance %.1f): %s' %
          (len(report), worst, a.tolerance, 'ok' if ok else 'FAILED'))
    return 0 if ok else 1


def column_gradient(img):
    """How much the colour changes into each row from the one above, per pixel (summed over red, green and blue)."""
    import numpy as np
    f = img.astype(np.int32)
    g = np.zeros(f.shape[:2], np.int32)
    g[1:] = np.abs(f[1:] - f[:-1]).sum(-1)
    return g


def rock_edges(comp, grad, gimg, window):
    """A viewer rock's top and bottom edges against the game's strongest colour change near them, column by column:
    the median offset in pixels (positive: the game's edge is lower on screen) and the number of columns."""
    import numpy as np
    h, w = grad.shape
    ys, xs = comp[:, 0], comp[:, 1]
    lum = gimg.astype(int).sum(-1) / 3
    out = {'box': [int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())], 'px': int(len(comp))}
    tops, bottoms = [], []
    for x in range(xs.min(), xs.max() + 1, 2):
        col = ys[xs == x]
        if len(col) < 6:
            continue
        # the change into the rock's first row, and into the first row below it
        for y, acc in ((col.min(), tops), (col.max() + 1, bottoms)):
            lo, hi = y - window, y + window + 1
            if lo < 1 or hi > h - 1:
                continue
            if (lum[lo:hi, x] < 45).any():       # a character, the Skell or a shadow across the edge
                continue
            g = grad[lo:hi, x]
            if g.max() < 40:                     # no clear edge in the game's picture
                continue
            acc.append(int(g.argmax()) + lo - y)
    for k, v in (('top', tops), ('bottom', bottoms)):
        out[k + '_columns'] = len(v)
        out[k + '_px'] = float(np.median(v)) if len(v) >= 8 else None
    return out if out['top_px'] is not None or out['bottom_px'] is not None else None


def components(mask):
    """The 4-connected components of a boolean picture, as arrays of (row, column)."""
    import numpy as np
    seen = np.zeros(mask.shape, bool)
    out = []
    ys, xs = np.nonzero(mask)
    for y, x in zip(ys, xs):
        if seen[y, x]:
            continue
        stack, pix = [(y, x)], []
        seen[y, x] = True
        while stack:
            cy, cx = stack.pop()
            pix.append((cy, cx))
            for ny, nx in ((cy + 1, cx), (cy - 1, cx), (cy, cx + 1), (cy, cx - 1)):
                if 0 <= ny < mask.shape[0] and 0 <= nx < mask.shape[1] and mask[ny, nx] and not seen[ny, nx]:
                    seen[ny, nx] = True
                    stack.append((ny, nx))
        out.append(np.array(pix))
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    e = sub.add_parser('export')
    e.add_argument('--romfs', required=True)
    e.add_argument('--at', required=True, help='x,z: the sample centre (XCX metres)')
    e.add_argument('--radius', type=float, default=150.0)
    e.add_argument('--regions', nargs='+', default=list(REGIONS))
    e.add_argument('--out', required=True)
    m = sub.add_parser('measure')
    m.add_argument('xsm')
    m.add_argument('recording')
    m.add_argument('game_shots')
    m.add_argument('viewer_shots')
    m.add_argument('--tolerance', type=float, default=4.0)
    m.add_argument('--window', type=int, default=40, help='a waterline column counts when the two edges are this close')
    m.add_argument('--min-columns', type=int, default=30)
    m.add_argument('--min-rock-px', type=int, default=400)
    m.add_argument('--edge-window', type=int, default=12, help='rock edges: search this many rows either side')
    a = ap.parse_args(argv)
    return {'export': cmd_export, 'measure': cmd_measure}[a.cmd](a) or 0


if __name__ == '__main__':
    sys.exit(main())
