"""The game's world for the Unreal viewer (docs/xcx-unreal-bridge.md, "The game's world in the viewer").

    python tools/xcx_world.py area --gltf <export>/ma9990.gltf --at X,Z --radius R --out <GameData>/<name>.xwa
        cuts a circle out of xc3_gltf's export of the world map (map/ma9990.wismhd, base levels of detail): the terrain
        triangles reaching into it and the props placed in it, each prop mesh once with its placements, and the
        materials with their base colour textures. The viewer loads the file with -XcxWorld=<file>.
    python tools/xcx_world.py info <file.xwa>
        what an area file holds.

The export comes from the user's own game files and so does what this writes: keep both out of the repository (the
host project's GameData folder, or build/). This file holds no game data.

The export (xc3_model's XCX map loader, xc3_model/src/map/legacy.rs, built with tools/xc3_lib/placements.patch so that
the props placed through placement chunks are in it, see the doc): the scene's one root has two groups. group0 is
the terrain and fixed map models, in world coordinates, a node per mesh. group1 is the props, a node per placement with
its transform, the same mesh placed many times. A prop mesh's accessor bounds are its whole vertex buffer's, which
other meshes share, so each mesh's own extent is measured from the vertices its indices use.

Area file (.xwa), little-endian:
  "XWA1", u32 version (1), u32 materials, u32 meshes, u32 instances, f32 x, z, radius (game metres)
  material: u16 length + UTF-8 name; f32 r, g, b, a base colour factor; u16 length + UTF-8 base colour texture path
            (absolute, empty for none); u8 alpha mode (0 opaque, 1 mask, 2 blend); f32 alpha cutoff; u8 double-sided
  mesh:     u8 kind (0 terrain, 1 prop); u32 vertices; per vertex f32 position x, y, z, normal x, y, z, uv u, v (game
            space, metres); u32 indices, u32 each; u32 sections; per section u32 material, first index, index count
  instance: u32 mesh; 12 f32, the 3x4 world matrix row by row (game space); terrain meshes have one, the identity
"""
import argparse
import json
import math
import struct
import sys
import time
from pathlib import Path

import numpy as np

MAGIC, VERSION = b'XWA1', 1
COMPONENT = {5120: np.int8, 5121: np.uint8, 5122: np.int16, 5123: np.uint16, 5125: np.uint32, 5126: np.float32}
WIDTH = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4, 'MAT4': 16}
ALPHA = {'OPAQUE': 0, 'MASK': 1, 'BLEND': 2}
BATCH = 100.0   # metres: a prop mesh placed reaching further than this from its origin is a batch, cut as terrain


class Gltf:
    def __init__(self, path):
        self.path = Path(path)
        self.g = json.loads(self.path.read_text(encoding='utf-8'))
        uri = self.g['buffers'][0]['uri']
        self.buf = np.memmap(self.path.parent / uri, dtype=np.uint8, mode='r')

    def accessor(self, i):
        a = self.g['accessors'][i]
        v = self.g['bufferViews'][a['bufferView']]
        dt, w = np.dtype(COMPONENT[a['componentType']]), WIDTH[a['type']]
        start = v.get('byteOffset', 0) + a.get('byteOffset', 0)
        stride = v.get('byteStride', 0) or dt.itemsize * w
        n = a['count']
        raw = np.ndarray((n, w), dtype=dt, buffer=self.buf, offset=start, strides=(stride, dt.itemsize))
        out = raw.astype(np.float32 if dt == np.float32 or a.get('normalized') else np.int64)
        if a.get('normalized') and dt != np.float32:
            out = out / float(np.iinfo(dt).max)
        return out if w > 1 else out[:, 0]

    def placements(self):
        """(group index, mesh, 4x4 world matrix) for every node with a mesh, walking from the scene's root."""
        nodes = self.g['nodes']
        out = []
        stack = [(r, np.eye(4), None) for r in self.g['scenes'][self.g.get('scene', 0)]['nodes']]
        while stack:
            i, parent, group = stack.pop()
            n = nodes[i]
            m = parent @ node_matrix(n)
            name = n.get('name', '')
            if group is None and name.startswith('group'):
                group = int(name[5:])
            if 'mesh' in n:
                out.append((group, n['mesh'], m))
            stack.extend((c, m, group) for c in n.get('children', ()))
        return out


def node_matrix(n):
    if 'matrix' in n:
        return np.array(n['matrix'], float).reshape(4, 4).T
    x, y, z, w = n.get('rotation', (0, 0, 0, 1))
    r = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                  [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                  [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
    m = np.eye(4)
    m[:3, :3] = r * np.array(n.get('scale', (1, 1, 1)), float)
    m[:3, 3] = n.get('translation', (0, 0, 0))
    return m


def primitive_arrays(gl, p):
    """Positions, normals, uv0 and triangle indices of one primitive, compacted to the vertices its indices use."""
    at = p['attributes']
    idx = gl.accessor(p['indices']).astype(np.int64) if 'indices' in p else None
    pos = gl.accessor(at['POSITION'])
    if idx is None:
        idx = np.arange(len(pos))
    used, remap = np.unique(idx, return_inverse=True)
    pos = pos[used].astype(np.float32)
    nrm = gl.accessor(at['NORMAL'])[used, :3].astype(np.float32) if 'NORMAL' in at else np.zeros_like(pos)
    uv = gl.accessor(at['TEXCOORD_0'])[used, :2].astype(np.float32) if 'TEXCOORD_0' in at else np.zeros((len(pos), 2), np.float32)
    return pos, nrm, uv, remap.astype(np.uint32).reshape(-1, 3)


def to_world(pos, m):
    return (pos @ m[:3, :3].T + m[:3, 3]).astype(np.float32)


def world_mesh(kind, parts, m):
    """A mesh moved into world coordinates by its node's matrix m (normals by m's inverse transpose), to be written
    with the identity as its one instance."""
    pos, nrm, uv, tri, sec = parts
    nm = nrm @ np.linalg.inv(m[:3, :3])
    nm /= np.maximum(np.linalg.norm(nm, axis=1, keepdims=True), 1e-9)
    return kind, to_world(pos, m), nm.astype(np.float32), uv, tri, sec


def cmd_area(a):
    t0 = time.time()
    gl = Gltf(a.gltf)
    cx, cz = (float(v) for v in a.at.split(','))
    r = a.radius
    placed = gl.placements()
    print(f'{len(placed)} placements in {gl.path.name} ({time.time() - t0:.1f} s)')
    meshes, instances, mat_index, materials = [], [], {}, []

    def material(i):
        if i not in mat_index:
            m = gl.g['materials'][i] if i is not None else {}
            pbr = m.get('pbrMetallicRoughness', {})
            tex = ''
            if 'baseColorTexture' in pbr:
                img = gl.g['images'][gl.g['textures'][pbr['baseColorTexture']['index']]['source']]
                tex = str((gl.path.parent / img['uri']).resolve())
            mat_index[i] = len(materials)
            materials.append((m.get('name', f'material{i}'), pbr.get('baseColorFactor', [1, 1, 1, 1]), tex,
                              ALPHA.get(m.get('alphaMode', 'OPAQUE'), 0), m.get('alphaCutoff', 0.5),
                              bool(m.get('doubleSided', False))))
        return mat_index[i]

    def mesh_parts(mi, keep=None):
        """A mesh's primitives as one vertex list with sections; keep(world positions of a triangle) filters
        triangles (terrain: those reaching into the circle)."""
        P, N, U, I, S = [], [], [], [], []
        base = 0
        for p in gl.g['meshes'][mi]['primitives']:
            if p.get('mode', 4) != 4:
                continue
            pos, nrm, uv, tri = primitive_arrays(gl, p)
            if keep is not None:
                tri = tri[keep(pos, tri)]
                if not len(tri):
                    continue
                used, remap = np.unique(tri, return_inverse=True)
                pos, nrm, uv, tri = pos[used], nrm[used], uv[used], remap.reshape(-1, 3).astype(np.uint32)
            S.append((material(p.get('material')), sum(len(x) for x in I) * 3, len(tri) * 3))
            P.append(pos), N.append(nrm), U.append(uv), I.append(tri + base)
            base += len(pos)
        if not P:
            return None
        return np.concatenate(P), np.concatenate(N), np.concatenate(U), np.concatenate(I), S

    def in_circle(pos, tri):
        # a triangle counts when its box reaches into the circle: the terrain's triangles are tens of metres
        xs, zs = pos[tri][:, :, 0], pos[tri][:, :, 2]
        dx = np.maximum.reduce([xs.min(1) - cx, np.zeros(len(tri)), cx - xs.max(1)])
        dz = np.maximum.reduce([zs.min(1) - cz, np.zeros(len(tri)), cz - zs.max(1)])
        return np.hypot(dx, dz) <= r

    terrain_tris = prop_count = batch_tris = 0
    near_props = {}
    extent = {}
    for group, mi, m in placed:
        if group == 0:
            acc = gl.g['accessors'][gl.g['meshes'][mi]['primitives'][0]['attributes']['POSITION']]
            lo, hi = acc.get('min'), acc.get('max')
            if lo and (lo[0] > cx + r or hi[0] < cx - r or lo[2] > cz + r or hi[2] < cz - r):
                continue
            parts = mesh_parts(mi, lambda pos, tri: in_circle(to_world(pos, m), tri))
            if parts:
                meshes.append(world_mesh(0, parts, m))
                instances.append((len(meshes) - 1, np.eye(4)))
                terrain_tris += len(parts[3])
        else:
            d = math.hypot(m[0, 3] - cx, m[2, 3] - cz)
            if mi not in extent:
                pts = [primitive_arrays(gl, p)[0] for p in gl.g['meshes'][mi]['primitives']]
                extent[mi] = float(np.linalg.norm(np.concatenate(pts), axis=1).max()) if pts else 0.0
            reach = extent[mi] * float(np.linalg.norm(m[:3, :3], axis=0).max())
            if d > r + reach:
                continue
            if reach <= BATCH:
                near_props.setdefault(mi, []).append(m)
                continue
            # a batch: one mesh of many rocks or plants spread over kilometres, placed once from a far origin. Its
            # triangles in the circle are kept in world coordinates, as the terrain's.
            parts = mesh_parts(mi, lambda pos, tri: in_circle(to_world(pos, m), tri))
            if parts:
                meshes.append(world_mesh(1, parts, m))
                instances.append((len(meshes) - 1, np.eye(4)))
                batch_tris += len(parts[3])
    for mi, ms in near_props.items():
        parts = mesh_parts(mi)
        if not parts:
            continue
        meshes.append((1,) + parts)
        for m in ms:
            instances.append((len(meshes) - 1, m))
            prop_count += 1
    write_xwa(a.out, (cx, cz, r), materials, meshes, instances)
    size = Path(a.out).stat().st_size
    print(f'{a.out}: {terrain_tris} terrain triangles in {sum(1 for x in meshes if x[0] == 0)} meshes, '
          f'{prop_count} props of {len(near_props)} meshes, {batch_tris} triangles of batched props, {len(materials)} materials, {size / 1e6:.1f} MB '
          f'({time.time() - t0:.1f} s)')


def write_xwa(path, area, materials, meshes, instances):
    def text(s):
        b = s.encode('utf-8')
        return struct.pack('<H', len(b)) + b
    out = bytearray(MAGIC + struct.pack('<4I3f', VERSION, len(materials), len(meshes), len(instances), *area))
    for name, factor, tex, alpha, cutoff, two in materials:
        out += text(name) + struct.pack('<4f', *factor) + text(tex) + struct.pack('<BfB', alpha, cutoff, two)
    for kind, pos, nrm, uv, tri, sections in meshes:
        out += struct.pack('<BI', kind, len(pos))
        out += np.hstack([pos, nrm, uv]).astype('<f4').tobytes()
        out += struct.pack('<I', tri.size) + tri.astype('<u4').tobytes()
        out += struct.pack('<I', len(sections))
        for s in sections:
            out += struct.pack('<3I', *s)
    for mi, m in instances:
        out += struct.pack('<I12f', mi, *m[:3, :4].ravel())
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_bytes(out)


def read_xwa(path):
    b = Path(path).read_bytes()
    if b[:4] != MAGIC:
        sys.exit(f'{path}: not an area file')
    version, nm, nmesh, ninst, x, z, r = struct.unpack_from('<4I3f', b, 4)
    if version != VERSION:
        sys.exit(f'{path}: version {version}, this tool reads {VERSION}')
    o = 32

    def text():
        nonlocal o
        n, = struct.unpack_from('<H', b, o)
        o += 2 + n
        return b[o - n:o].decode('utf-8')
    materials = []
    for _ in range(nm):
        name = text()
        factor = struct.unpack_from('<4f', b, o)
        o += 16
        tex = text()
        alpha, cutoff, two = struct.unpack_from('<BfB', b, o)
        o += 6
        materials.append((name, factor, tex, alpha, cutoff, two))
    meshes = []
    for _ in range(nmesh):
        kind, nv = struct.unpack_from('<BI', b, o)
        o += 5
        v = np.frombuffer(b, '<f4', nv * 8, o).reshape(nv, 8)
        o += nv * 32
        ni, = struct.unpack_from('<I', b, o)
        o += 4
        idx = np.frombuffer(b, '<u4', ni, o)
        o += ni * 4
        ns, = struct.unpack_from('<I', b, o)
        o += 4
        sections = [struct.unpack_from('<3I', b, o + 12 * k) for k in range(ns)]
        o += 12 * ns
        meshes.append((kind, v, idx, sections))
    instances = []
    for _ in range(ninst):
        f = struct.unpack_from('<I12f', b, o)
        o += 52
        instances.append((f[0], np.array(f[1:]).reshape(3, 4)))
    return (x, z, r), materials, meshes, instances


def cmd_info(a):
    area, materials, meshes, instances = read_xwa(a.file)
    kinds = [m[0] for m in meshes]
    print(f'area at {area[0]:.1f}, {area[1]:.1f}, radius {area[2]:.0f} m: {len(materials)} materials, '
          f'{kinds.count(0)} terrain and {kinds.count(1)} prop meshes, {len(instances)} instances, '
          f'{sum(len(m[2]) // 3 for m in meshes)} triangles')
    for name, factor, tex, alpha, cutoff, two in materials:
        print(f'  {name}: factor {", ".join(f"{c:.2f}" for c in factor)}, alpha {alpha}, '
              f'{"two-sided, " if two else ""}{Path(tex).name if tex else "no texture"}')


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('area')
    p.add_argument('--gltf', required=True)
    p.add_argument('--at', required=True, help='x,z in game metres')
    p.add_argument('--radius', type=float, default=300)
    p.add_argument('--out', required=True)
    p = sub.add_parser('info')
    p.add_argument('file')
    a = ap.parse_args(argv)
    {'area': cmd_area, 'info': cmd_info}[a.cmd](a)


if __name__ == '__main__':
    main()
