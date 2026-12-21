"""The game's world for the Unreal viewer (docs/xcx-unreal-bridge.md, "The game's world in the viewer").

    python tools/xcx_world.py area --gltf <export>/ma9990.gltf --at X,Z --radius R --out <GameData>/<name>.xwa
        cuts a circle out of xc3_gltf's export of the world map (map/ma9990.wismhd, base levels of detail): the terrain
        triangles reaching into it and the props placed in it, each prop mesh once with its placements, and the
        materials with their base colour textures. The viewer loads the file with -XcxWorld=<file>.
    python tools/xcx_world.py cells --gltf <export>/ma9990.gltf [--cell 500] [--at X,Z --radius R] --out <GameData>/<dir>
        the whole map (or the cells within R of a point) cut into square cells for the viewer to stream
        (-XcxWorldCells=<dir>): each terrain and batch triangle goes to the cell under its centre, each placed prop to
        the cell under its origin, and each prop mesh is stored once for all the cells that place it.
    python tools/xcx_world.py info <file.xwa | dir>
        what an area file or a world folder holds.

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

World folder (cells), little-endian, the records as in the area file:
  world.xww: "XWW1", u32 version (1), f32 cell size, u32 materials, u32 prop meshes, u32 cells, u32 0; the materials;
             per prop mesh u64 offset and u32 size in props.bin, f32 radius (its vertices' furthest distance from its
             origin); per cell i32 i, j (the cell covers x from i * size, z from j * size), u64 offset and u32 size in
             cells.bin, u32 placements
  props.bin: the prop meshes (kind 1), in their own space
  cells.bin: per cell u32 meshes, then its meshes in world coordinates (terrain, then batches, each of at most
             4096 triangles, a section per material); u32 placements, then the placements (u32 prop mesh, 3x4 matrix)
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
WORLD_MAGIC, WORLD_VERSION = b'XWW1', 1
COMPONENT = {5120: np.int8, 5121: np.uint8, 5122: np.int16, 5123: np.uint16, 5125: np.uint32, 5126: np.float32}
WIDTH = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4, 'MAT4': 16}
ALPHA = {'OPAQUE': 0, 'MASK': 1, 'BLEND': 2}
CHUNK = 4096   # triangles: the most in one of a cell's meshes (the viewer builds one in about 10 ms)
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


class MaterialTable:
    """The export's materials as the area and cell files hold them, numbered in the order they are first used."""
    def __init__(self, gl):
        self.gl, self.index, self.rows = gl, {}, []

    def __call__(self, i):
        if i not in self.index:
            g = self.gl.g
            m = g['materials'][i] if i is not None else {}
            pbr = m.get('pbrMetallicRoughness', {})
            tex = ''
            if 'baseColorTexture' in pbr:
                img = g['images'][g['textures'][pbr['baseColorTexture']['index']]['source']]
                tex = str((self.gl.path.parent / img['uri']).resolve())
            self.index[i] = len(self.rows)
            self.rows.append((m.get('name', f'material{i}'), pbr.get('baseColorFactor', [1, 1, 1, 1]), tex,
                              ALPHA.get(m.get('alphaMode', 'OPAQUE'), 0), m.get('alphaCutoff', 0.5),
                              bool(m.get('doubleSided', False))))
        return self.index[i]


def mesh_parts(gl, material, mi, keep=None):
    """A mesh's triangle primitives as one vertex list with sections (material, first index, index count);
    keep(positions, triangles) filters triangles (terrain: those reaching into the circle). None when nothing is left."""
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


def prop_reach(gl, extent, mi, m):
    """How far a placed prop mesh reaches from its origin: its vertices' furthest distance (measured once per mesh,
    as the export's accessor bounds are the shared buffer's) times the placement's largest scale."""
    if mi not in extent:
        pts = [primitive_arrays(gl, p)[0] for p in gl.g['meshes'][mi]['primitives']]
        extent[mi] = float(np.linalg.norm(np.concatenate(pts), axis=1).max()) if pts else 0.0
    return extent[mi] * float(np.linalg.norm(m[:3, :3], axis=0).max())


def cmd_area(a):
    t0 = time.time()
    gl = Gltf(a.gltf)
    cx, cz = (float(v) for v in a.at.split(','))
    r = a.radius
    placed = gl.placements()
    print(f'{len(placed)} placements in {gl.path.name} ({time.time() - t0:.1f} s)')
    meshes, instances = [], []
    material = MaterialTable(gl)
    materials = material.rows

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
            parts = mesh_parts(gl, material, mi, lambda pos, tri: in_circle(to_world(pos, m), tri))
            if parts:
                meshes.append(world_mesh(0, parts, m))
                instances.append((len(meshes) - 1, np.eye(4)))
                terrain_tris += len(parts[3])
        else:
            d = math.hypot(m[0, 3] - cx, m[2, 3] - cz)
            reach = prop_reach(gl, extent, mi, m)
            if d > r + reach:
                continue
            if reach <= BATCH:
                near_props.setdefault(mi, []).append(m)
                continue
            # a batch: one mesh of many rocks or plants spread over kilometres, placed once from a far origin. Its
            # triangles in the circle are kept in world coordinates, as the terrain's.
            parts = mesh_parts(gl, material, mi, lambda pos, tri: in_circle(to_world(pos, m), tri))
            if parts:
                meshes.append(world_mesh(1, parts, m))
                instances.append((len(meshes) - 1, np.eye(4)))
                batch_tris += len(parts[3])
    for mi, ms in near_props.items():
        parts = mesh_parts(gl, material, mi)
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


def text_bytes(s):
    b = s.encode('utf-8')
    return struct.pack('<H', len(b)) + b


def material_bytes(materials):
    out = bytearray()
    for name, factor, tex, alpha, cutoff, two in materials:
        out += text_bytes(name) + struct.pack('<4f', *factor) + text_bytes(tex) + struct.pack('<BfB', alpha, cutoff, two)
    return out


def mesh_bytes(kind, pos, nrm, uv, tri, sections):
    out = bytearray(struct.pack('<BI', kind, len(pos)))
    out += np.hstack([pos, nrm, uv]).astype('<f4').tobytes()
    out += struct.pack('<I', tri.size) + tri.astype('<u4').tobytes()
    out += struct.pack('<I', len(sections))
    for s in sections:
        out += struct.pack('<3I', *s)
    return out


def instance_bytes(mi, m):
    return struct.pack('<I12f', mi, *m[:3, :4].ravel())


def write_xwa(path, area, materials, meshes, instances):
    out = bytearray(MAGIC + struct.pack('<4I3f', VERSION, len(materials), len(meshes), len(instances), *area))
    out += material_bytes(materials)
    for m in meshes:
        out += mesh_bytes(*m)
    for mi, m in instances:
        out += instance_bytes(mi, m)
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
        m, o = read_mesh(b, o)
        meshes.append(m)
    instances, o = read_instances(b, o, ninst)
    return (x, z, r), materials, meshes, instances


def read_mesh(b, o):
    """One mesh as mesh_bytes writes it, at offset o: ((kind, vertices of 8 floats, indices, sections), next offset)."""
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
    return (kind, v, idx, sections), o


def read_instances(b, o, n):
    out = []
    for _ in range(n):
        f = struct.unpack_from('<I12f', b, o)
        o += 52
        out.append((f[0], np.array(f[1:]).reshape(3, 4)))
    return out, o


def cmd_cells(a):
    t0 = time.time()
    gl = Gltf(a.gltf)
    size = a.cell
    region = None
    if a.at:
        cx, cz = (float(v) for v in a.at.split(','))
        region = (cx, cz, a.radius)

    def wanted(ci, cj):
        # a cell is kept when any of it lies within the region's circle
        if region is None:
            return True
        x0, z0 = ci * size, cj * size
        dx = max(x0 - region[0], 0, region[0] - (x0 + size))
        dz = max(z0 - region[1], 0, region[1] - (z0 + size))
        return math.hypot(dx, dz) <= region[2]

    placed = gl.placements()
    print(f'{len(placed)} placements in {gl.path.name} ({time.time() - t0:.1f} s)')
    material = MaterialTable(gl)
    geo = {}     # (ci, cj) -> kind -> material -> [(pos, nrm, uv, tri)], world coordinates
    inst = {}    # (ci, cj) -> [(prop mesh, matrix)]
    lib, lib_meshes, extent = {}, [], {}

    def split(kind, mi, m):
        """A mesh's triangles, moved into world coordinates, each to the cell under its centre."""
        inv = np.linalg.inv(m[:3, :3])
        for p in gl.g['meshes'][mi]['primitives']:
            if p.get('mode', 4) != 4:
                continue
            pos, nrm, uv, tri = primitive_arrays(gl, p)
            if not len(tri):
                continue
            pos = to_world(pos, m)
            nrm = nrm @ inv
            nrm = (nrm / np.maximum(np.linalg.norm(nrm, axis=1, keepdims=True), 1e-9)).astype(np.float32)
            cen = pos[tri].mean(1)
            ci = np.floor(cen[:, 0] / size).astype(np.int64)
            cj = np.floor(cen[:, 2] / size).astype(np.int64)
            keys, which = np.unique((ci << 32) + (cj & 0xffffffff), return_inverse=True)
            mat = material(p.get('material'))
            for k, key in enumerate(keys):
                c = (int(key >> 32), int(np.int32(key & 0xffffffff)))
                if not wanted(*c):
                    continue
                sel = tri[which == k]
                used, remap = np.unique(sel, return_inverse=True)
                geo.setdefault(c, {}).setdefault(kind, {}).setdefault(mat, []).append(
                    (pos[used], nrm[used], uv[used], remap.reshape(-1, 3).astype(np.uint32)))

    for group, mi, m in placed:
        if group == 0:
            split(0, mi, m)
            continue
        if prop_reach(gl, extent, mi, m) > BATCH:
            split(1, mi, m)   # a batch: cut like terrain
            continue
        c = (math.floor(m[0, 3] / size), math.floor(m[2, 3] / size))
        if not wanted(*c):
            continue
        if mi not in lib:
            parts = mesh_parts(gl, material, mi)
            lib[mi] = len(lib_meshes) if parts else None
            if parts:
                lib_meshes.append((1,) + parts)
        if lib[mi] is not None:
            inst.setdefault(c, []).append((lib[mi], m))
    print(f'placements sorted into cells ({time.time() - t0:.1f} s)')

    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    props, prop_table = bytearray(), []
    for kind, pos, nrm, uv, tri, sec in lib_meshes:
        b = mesh_bytes(kind, pos, nrm, uv, tri, sec)
        r = float(np.linalg.norm(pos, axis=1).max()) if len(pos) else 0.0
        prop_table.append((len(props), len(b), r))
        props += b
    (out / 'props.bin').write_bytes(props)
    cells, cell_table = bytearray(), []
    tris = 0
    for c in sorted(set(geo) | set(inst)):
        b = bytearray()
        kinds = geo.get(c, {})
        b += struct.pack('<I', 0)   # the mesh count, filled in below
        meshes = []
        for kind, by_mat in sorted(kinds.items()):
            # meshes of at most CHUNK triangles: the viewer builds one mesh at a time on its game thread, about 2 us a
            # triangle; a cell's whole terrain in one mesh (up to 8 MB) held a frame for 85 ms
            pieces = [(mat, pc) for mat, chunks in sorted(by_mat.items()) for pc in split_chunk(chunks)]
            groups, cur, n = [], [], 0
            for mat, pc in pieces:
                if cur and n + len(pc[3]) > CHUNK:
                    groups.append(cur)
                    cur, n = [], 0
                cur.append((mat, pc))
                n += len(pc[3])
            if cur:
                groups.append(cur)
            for g in groups:
                P, N, U, I, S = [], [], [], [], []
                base = first = 0
                for mat, (pos, nrm, uv, tri) in g:
                    P.append(pos), N.append(nrm), U.append(uv), I.append(tri + base)
                    if S and S[-1][0] == mat:
                        S[-1] = (mat, S[-1][1], S[-1][2] + tri.size)
                    else:
                        S.append((mat, first, tri.size))
                    base += len(pos)
                    first += tri.size
                tri = np.concatenate(I)
                tris += len(tri)
                meshes.append(mesh_bytes(kind, np.concatenate(P), np.concatenate(N), np.concatenate(U), tri, S))
        b[:4] = struct.pack('<I', len(meshes))
        for m in meshes:
            b += m
        placed_here = inst.get(c, [])
        b += struct.pack('<I', len(placed_here))
        for mi, m in placed_here:
            b += instance_bytes(mi, m)
        cell_table.append((c[0], c[1], len(cells), len(b), len(placed_here)))
        cells += b
    (out / 'cells.bin').write_bytes(cells)
    head = bytearray(WORLD_MAGIC + struct.pack('<If4I', WORLD_VERSION, size, len(material.rows), len(prop_table),
                                               len(cell_table), 0))
    head += material_bytes(material.rows)
    for o, n, r in prop_table:
        head += struct.pack('<QIf', o, n, r)
    for ci, cj, o, n, k in cell_table:
        head += struct.pack('<iiQII', ci, cj, o, n, k)
    (out / 'world.xww').write_bytes(head)
    placements = sum(len(v) for v in inst.values())
    total = sum(f.stat().st_size for f in out.iterdir() if f.name in ('world.xww', 'props.bin', 'cells.bin'))
    print(f'{out}: {len(cell_table)} cells of {size:.0f} m, {tris} terrain and batch triangles, {len(lib_meshes)} prop '
          f'meshes placed {placements} times, {len(material.rows)} materials, {total / 1e6:.1f} MB '
          f'({time.time() - t0:.1f} s)')


def split_chunk(chunks):
    """The (pos, nrm, uv, tri) pieces of one material, cut so that none has more than CHUNK triangles."""
    for pos, nrm, uv, tri in chunks:
        for k in range(0, len(tri), CHUNK):
            sel = tri[k:k + CHUNK]
            if k == 0 and len(sel) == len(tri):
                yield pos, nrm, uv, tri
                continue
            used, remap = np.unique(sel, return_inverse=True)
            yield pos[used], nrm[used], uv[used], remap.reshape(-1, 3).astype(np.uint32)


def read_world(folder):
    """(cell size, materials, prop table [(offset, size, radius)], cell table [(i, j, offset, size, placements)])."""
    b = (Path(folder) / 'world.xww').read_bytes()
    if b[:4] != WORLD_MAGIC:
        sys.exit(f'{folder}: not a world folder')
    version, size, nm, nprop, ncell, _ = struct.unpack_from('<If4I', b, 4)
    if version != WORLD_VERSION:
        sys.exit(f'{folder}: version {version}, this tool reads {WORLD_VERSION}')
    o = 28
    materials = []
    for _ in range(nm):
        n, = struct.unpack_from('<H', b, o)
        name = b[o + 2:o + 2 + n].decode('utf-8')
        o += 2 + n
        factor = struct.unpack_from('<4f', b, o)
        n, = struct.unpack_from('<H', b, o + 16)
        tex = b[o + 18:o + 18 + n].decode('utf-8')
        o += 18 + n
        alpha, cutoff, two = struct.unpack_from('<BfB', b, o)
        o += 6
        materials.append((name, factor, tex, alpha, cutoff, two))
    props = [struct.unpack_from('<QIf', b, o + 16 * k) for k in range(nprop)]
    o += 16 * nprop
    cells = [struct.unpack_from('<iiQII', b, o + 24 * k) for k in range(ncell)]
    return size, materials, props, cells


def read_cell(folder, cell):
    """One cell of a world folder, given its row of read_world's cell table: (meshes, placements) as read_xwa gives
    them, the placements naming prop meshes of props.bin."""
    i, j, off, size, n = cell
    with open(Path(folder) / 'cells.bin', 'rb') as f:
        f.seek(off)
        b = f.read(size)
    nmesh, = struct.unpack_from('<I', b, 0)
    o, meshes = 4, []
    for _ in range(nmesh):
        m, o = read_mesh(b, o)
        meshes.append(m)
    ninst, = struct.unpack_from('<I', b, o)
    instances, o = read_instances(b, o + 4, ninst)
    if o != size or ninst != n:
        sys.exit(f'{folder}: cell ({i}, {j}) does not read back as its table says')
    return meshes, instances


def cmd_info(a):
    if Path(a.file).is_dir():
        size, materials, props, cells = read_world(a.file)
        ci = [c[0] for c in cells]
        cj = [c[1] for c in cells]
        print(f'{len(cells)} cells of {size:.0f} m (x {min(ci) * size:.0f} to {(max(ci) + 1) * size:.0f}, z '
              f'{min(cj) * size:.0f} to {(max(cj) + 1) * size:.0f}), {len(props)} prop meshes placed '
              f'{sum(c[4] for c in cells)} times, {len(materials)} materials; largest cell '
              f'{max(c[3] for c in cells) / 1e6:.1f} MB')
        return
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
    p = sub.add_parser('cells')
    p.add_argument('--gltf', required=True)
    p.add_argument('--cell', type=float, default=500, help='cell size in metres')
    p.add_argument('--at', help='x,z in game metres: only the cells within --radius of it (default: the whole map)')
    p.add_argument('--radius', type=float, default=3000)
    p.add_argument('--out', required=True, help='a folder: world.xww, props.bin, cells.bin')
    p = sub.add_parser('info')
    p.add_argument('file', help='an area file or a world folder')
    a = ap.parse_args(argv)
    {'area': cmd_area, 'cells': cmd_cells, 'info': cmd_info}[a.cmd](a)


if __name__ == '__main__':
    main()
