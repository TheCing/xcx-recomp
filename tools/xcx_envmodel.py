"""The world map's environment model (docs/xcx-unreal-bridge.md, "How the game draws the sea"): the sky and the sea, one
model the map header's env_models list points at in the map's streaming file.

Read with .venv-py314 (tools/beard_mod.py Archive). No game data is in this file. The layout is our reading of the
Definitive Edition files, checked against the MIT-licensed xc3_lib (xc3_lib/src/msmd/legacy.rs EnvModel,
xc3_lib/src/map/legacy.rs SkyModelData, xc3_lib/src/mxmd/legacy.rs Models, Materials, VertexData, PackedTextures,
xc3_lib/src/mxmd.rs MaterialAnimations); no code is copied from it. All offsets are little-endian u32 unless said:

- map/ma9990.wismhd (one xbc1 block): env_models count at 0x30 and offset at 0x34; an entry is a bounding box
  (9 f32), 4 f32, then the stream entry: the offset of an xbc1 block in map/ma9990.wismda and its unpacked size.
- The block (SkyModelData): offsets of the models, materials, material animations, vertex data and packed textures.
- Models: 6 f32 bounds, then the models' offset and count; a model starts with its meshes' offset and count; a mesh
  is 64 bytes: flags, render flags, vertex buffer, index buffer, 1, material index, ...
- Materials: the materials' offset and count, 8 bytes, the work values' offset and count. A material is 0x88 bytes:
  name offset, flags, colour (4 f32), 6 f32, 2 f32, alpha test, textures (offset, count; 4 bytes each: texture
  index u16, sampler flags u16), state flags (8 bytes), four animation group indexes, the first work value.
- Vertex data: vertex buffers (offset, count; 24 bytes each: data offset, vertex count, stride, attributes offset
  and count, 0) and index buffers (offset, count; 12 bytes each: data offset, index count, two u16). Offsets in it
  count from its own start; attributes are u16 type (0 position, f32 x 3) and u16 size.
- Material animations: count and offset (in that order) of the groups (u16 first entry, u16 count), the entries
  (12 bytes: u16 0, u16 first track, u16 track count, u16 work value, u32), the tracks (16 bytes: u32 first key in
  the low 29 bits, u32 key count, u16 type (2 translate u, 3 translate v), u16, u16 first frame, u16 last frame) and
  the keys (16 bytes: out tangent, in tangent and value as f32, u16 frame, u16 flags). An entry's work value counts
  from its material's first work value.
- Packed textures: count, offset, 0, the names' offset; a texture is 16 bytes: usage, the Mibl's size and offset,
  its name's offset (all from the packed textures' start).
"""
import struct
import zlib

HEADER, BLOCK = '/map/ma9990.wismhd', '/map/ma9990.wismda'
TRANSLATE_U, TRANSLATE_V = 2, 3


def _u32s(b, o, n):
    return struct.unpack_from('<%dI' % n, b, o)


def _cstr(b, o):
    return b[o:b.index(b'\0', o)].decode('ascii')


def member_raw(arc, path):
    """An archive member's bytes as stored (beard_mod.Archive.get unpacks single-block members only)."""
    from installer.game_paths import xxh64
    entry = arc.table.get(xxh64(path.encode()))
    if not entry:
        raise SystemExit('%s is not in the archive' % path)
    off, size, _ = entry
    arc.rom.seek(arc.files['sts.ard']['offset'] + off)
    return arc.rom.read(size)


def block(arc):
    """The environment model's block of the map's streaming file, unpacked."""
    hdr = arc.get(HEADER)
    count, at = _u32s(hdr, 0x30, 2)
    if count != 1:
        raise SystemExit('%s lists %d environment models; one was expected' % (HEADER, count))
    offset, size = _u32s(hdr, at + 52, 2)
    raw = member_raw(arc, BLOCK)
    if raw[offset:offset + 4] != b'xbc1':
        raise SystemExit('%s: no xbc1 block at %d' % (BLOCK, offset))
    method, unpacked, packed = _u32s(raw, offset + 4, 3)
    body = raw[offset + 48:offset + 48 + packed]
    if method == 1:
        data = zlib.decompress(body)
    else:
        from compression import zstd
        data = zstd.decompress(body)
    if len(data) != unpacked or unpacked != size:
        raise SystemExit('%s: the environment model block unpacks to %d bytes, not %d' % (BLOCK, len(data), size))
    return data


class EnvModel:
    def __init__(self, d):
        self.d = d
        models, materials, anims, vertex, textures = _u32s(d, 0, 5)
        self.anims_at, self.vertex_at, self.textures_at, self.materials_at = anims, vertex, textures, materials
        mo, mc = _u32s(d, models + 24, 2)
        if mc != 1:
            raise SystemExit('the environment model holds %d models; one was expected' % mc)
        so, sc = _u32s(d, models + mo, 2)
        self.meshes = [dict(zip(('vb', 'ib', 'one', 'material'), _u32s(d, models + so + 64 * i + 8, 4)))
                       for i in range(sc)]
        mo, mc = _u32s(d, materials, 2)
        wo, wc = _u32s(d, materials + 16, 2)
        self.work_values = struct.unpack_from('<%df' % wc, d, materials + wo)
        self.materials = []
        for i in range(mc):
            m = materials + mo + 0x88 * i
            to, tc = _u32s(d, m + 60, 2)
            self.materials.append({
                'name': _cstr(d, materials + _u32s(d, m, 1)[0]),
                'textures': [struct.unpack_from('<H', d, materials + to + 4 * k)[0] for k in range(tc)],
                'anim_group': _u32s(d, m + 76, 1)[0],
                'work_value_start': _u32s(d, m + 92, 1)[0]})
        tc, to, _, names = _u32s(d, textures, 4)
        self.textures = []
        for i in range(tc):
            usage, size, off, name = _u32s(d, textures + to + 16 * i, 4)
            self.textures.append({'name': _cstr(d, textures + name), 'usage': usage,
                                  'mibl': d[textures + off:textures + off + size]})

    def material(self, name):
        for i, m in enumerate(self.materials):
            if m['name'] == name:
                return i, m
        raise SystemExit('the environment model has no material %s' % name)

    def mesh_of(self, material_index):
        found = [m for m in self.meshes if m['material'] == material_index]
        if len(found) != 1:
            raise SystemExit('material %d is on %d meshes; one was expected' % (material_index, len(found)))
        return found[0]

    def attribute(self, mesh, kind, fmt):
        """Every vertex's attribute of type kind (0 position, 5 first UV), unpacked with the struct format fmt."""
        d, v = self.d, self.vertex_at
        vbo, _ = _u32s(d, v, 2)
        data, count, stride, ao, ac = _u32s(d, v + vbo + 24 * mesh['vb'], 5)
        at = 0
        for k in range(ac):
            t, size = struct.unpack_from('<HH', d, v + ao + 4 * k)
            if t == kind:
                if size != struct.calcsize('<' + fmt):
                    raise SystemExit('vertex buffer %d: attribute %d is %d bytes' % (mesh['vb'], kind, size))
                return [struct.unpack_from('<' + fmt, d, v + data + stride * i + at) for i in range(count)]
            at += size
        raise SystemExit('vertex buffer %d has no attribute %d' % (mesh['vb'], kind))

    def triangles(self, mesh):
        """The mesh's triangles, three (x, y, z) corners each, from its position attribute."""
        d, v = self.d, self.vertex_at
        ibo, _ = _u32s(d, v + 8, 2)
        pos = self.attribute(mesh, 0, '3f')
        io, n = _u32s(d, v + ibo + 12 * mesh['ib'], 2)
        idx = struct.unpack_from('<%dH' % n, d, v + io)
        return [tuple(pos[idx[k + j]] for j in range(3)) for k in range(0, n - n % 3, 3)]

    def uv_layers(self, material):
        """The material's scrolling UV layers: for each animation entry of its group, the 2 x 4 matrix it writes
        (work values from the entry's index) and, per axis, the track's value per frame and its period in frames:
        the game sets the matrix's translation to the track's value, which runs linearly from its first key to its
        last over [first frame, last frame] and starts again."""
        d, a = self.d, self.anims_at
        (gc, go, ec, eo, tc, to, kc, ko) = _u32s(d, a, 8)
        first, count = struct.unpack_from('<HH', d, a + go + 4 * material['anim_group'])
        layers = []
        for e in range(first, first + count):
            _, t0, tn, wv = struct.unpack_from('<4H', d, a + eo + 12 * e)
            w = material['work_value_start'] + wv
            layer = {'matrix': list(self.work_values[w:w + 8]), 'u': None, 'v': None}
            for t in range(t0, t0 + tn):
                kf, nk, kind, _, f0, f1 = struct.unpack_from('<IIHHHH', d, a + to + 16 * t)
                k0 = kf & 0x1fffffff
                keys = [struct.unpack_from('<3fH', d, a + ko + 16 * (k0 + j)) for j in range(nk)]
                if kind not in (TRANSLATE_U, TRANSLATE_V) or nk != 2:
                    raise SystemExit('animation track %d: type %d with %d keys; two-key translations expected'
                                     % (t, kind, nk))
                (_, _, v0, fa), (_, _, v1, fb) = keys
                layer['u' if kind == TRANSLATE_U else 'v'] = {'from': v0, 'to': v1, 'first': f0, 'last': f1,
                                                              'per_frame': (v1 - v0) / max(fb - fa, 1)}
            layers.append(layer)
        return layers
