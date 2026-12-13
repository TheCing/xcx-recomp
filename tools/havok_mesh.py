"""Havok mesh shapes (hknpMeshShape, SDK 2023.2, as in the game's collision files): build one from triangles, and read
one back. Our code; the shape's header is written from our own field values, nothing is copied from a game shape.

Layout (offsets from the shape's start; a relative array = i32 offset from the field + u32 count):
  +0   hkReferencedObject (24 bytes, 0 in a file), +24 type 7 (mesh), +25 dispatch type 2 (composite), +26 flags u16 4,
       +28 numShapeKeyBits = bits(sections) + 9, +32 convexRadius 0, +40 userData 0, +48 properties (empty), +64
       shapeTagCodecInfo 0xffffffff
  +80  vertex conversion: bitScale16 (512, 512, 512, 0), bitScale16Inv (1/512, ...)
  +112 shapeTagTable [(u32 first shape key, u16 tag, pad)]: one run from key 0, then an end entry with tag 0xffff
  +120 topLevelTree: nodes (rel array), +136 firstFreeIndex 0, +140 isCompact 1. A node (128 bytes): lx hx ly hy lz hz
       (4 floats each, one lane per child), data u32[4], u8 masks[4], flags (1 = leaf: data = section numbers, unused
       0xffffffff; 0 = inner: data = child nodes, unused 0), maxDepth, 2 bytes, parent u32, numLeaves u32. Node 0 is an
       empty dummy, node 1 the root.
  +144 geometrySections (64 bytes each): bvh (28-byte Aabb8 nodes: 6 x u8[4] boxes + u8[4] data), primitives (u8[4]
       vertex ids; a triangle has c == d), vertices (u16[3]), interior bits (2 per primitive), sectionOffset i32[3]
       (1/512 m), bitScale8Inv f32[3], bitOffset i16[3].
  +152 primitiveMapping 0.
A vertex is (sectionOffset + u16) / 512 m. A box value is u16 / sc + (sectionOffset / sc - bitOffset), sc =
bitScale8Inv * 512. Shape key = section << 9 | primitive << 1 | triangle half.

Built shapes hold at most 4 triangles per section (each section's tree is one leaf node), sections at most 120 m a side,
and a 4-wide top tree. **A one-node section's slot order must not be identity (0, 1, 2, 3)**: the game hangs at load (a
query loops). The orders used are the game's commonest: 4 -> (2, 3, 1, 0); 3 -> (2, 0, 1) + (0); 2 -> (1, 0) + (1, 0);
1 -> (0) + (0, 1, 0).

The header's constants are the values the game's own ground meshes hold (read from its collision files); none was
varied to see what the game does with another.
"""
import math
import struct

FMAX = 3.40282e38
SECTION_SPAN = 120.0          # metres a section may span per axis
SPLIT_SPAN = 100.0            # triangles wider than this are split (a section spans at most 65535 / 512 m)
SLOT_ORDER = {1: (0,), 2: (1, 0), 3: (2, 0, 1), 4: (2, 3, 1, 0)}
EMPTY_SLOT_DATA = {1: (0, 1, 0), 2: (1, 0), 3: (0,), 4: ()}


def _s32(v):
    return v - (1 << 32) if v >= 1 << 31 else v


def _rel(d, at):
    r, n = struct.unpack_from('<iI', d, at)
    return at + r, n


def decode(d, mo=0):
    """Triangles (shape-local metres) of the mesh shape at offset mo of d, its tag runs and its sections' slot orders."""
    gs, ng = _rel(d, mo + 144)
    tris, orders = [], []
    for g in range(ng):
        s = gs + 64 * g
        na, nn = _rel(d, s)
        pa, pn = _rel(d, s + 8)
        va, vn = _rel(d, s + 16)
        off = [_s32(v) for v in struct.unpack_from('<3I', d, s + 32)]
        P = [tuple((off[k] + v[k]) / 512 for k in range(3)) for v in
             (struct.unpack_from('<3H', d, va + 6 * i) for i in range(vn // 6))]
        for i in range(pn):
            a, b, c, e = d[pa + 4 * i:pa + 4 * i + 4]
            tris.append((P[a], P[b], P[c]))
            if c != e:
                tris.append((P[a], P[c], P[e]))
        orders.append(tuple(d[na + 24:na + 28]))
    ta, tn = _rel(d, mo + 112)
    tags = [struct.unpack_from('<IH', d, ta + 8 * i) for i in range(tn)]
    return tris, tags, orders


def _morton(p, lo, hi):
    def part(v):
        v &= 0x3ff
        v = (v | (v << 16)) & 0x030000ff
        v = (v | (v << 8)) & 0x0300f00f
        v = (v | (v << 4)) & 0x030c30c3
        v = (v | (v << 2)) & 0x09249249
        return v
    q = [int((p[k] - lo[k]) / max(hi[k] - lo[k], 1e-6) * 1023) for k in range(3)]
    return part(q[0]) | (part(q[1]) << 1) | (part(q[2]) << 2)


def _split(t):
    if max(max(p[k] for p in t) - min(p[k] for p in t) for k in range(3)) <= SPLIT_SPAN:
        return [t]
    a, b, c = t
    m = lambda u, v: tuple((u[k] + v[k]) / 2 for k in range(3))
    ab, bc, ca = m(a, b), m(b, c), m(c, a)
    return _split((a, ab, ca)) + _split((ab, b, bc)) + _split((ca, bc, c)) + _split((ab, bc, ca))


def _section(st):
    verts, vid, ids = [], {}, []
    for t in st:
        row = []
        for p in t:
            q = (int(round(p[0] * 512)), int(round(p[1] * 512)), int(round(p[2] * 512)))
            if q not in vid:
                vid[q] = len(verts)
                verts.append(q)
            row.append(vid[q])
        ids.append((row[0], row[1], row[2], row[2]))
    off = [min(v[k] for v in verts) for k in range(3)]
    u16 = [tuple(v[k] - off[k] for k in range(3)) for v in verts]
    rng = [max(v[k] for v in u16) for k in range(3)]
    if max(rng) > 65535:
        raise ValueError('a section spans more than 128 m')
    sc = [max(rng[k] / 253.0, abs(off[k]) / 32000.0, 1.0 / 16) for k in range(3)]
    bo = [math.floor(off[k] / sc[k]) for k in range(3)]
    frac = [off[k] / sc[k] - bo[k] for k in range(3)]
    node = bytearray(28)
    perm = SLOT_ORDER[len(ids)]
    empty = EMPTY_SLOT_DATA[len(ids)]
    for k in range(4):
        if k < len(ids):
            pid = set(ids[perm[k]])
            for a in range(3):
                qs = [u16[i][a] / sc[a] + frac[a] for i in pid]
                node[8 * a + k] = max(0, min(255, math.floor(min(qs))))
                node[8 * a + 4 + k] = max(0, min(255, math.ceil(max(qs))))
            node[24 + k] = perm[k]
        else:
            for a in range(3):
                node[8 * a + k], node[8 * a + 4 + k] = 255, 0
            node[24 + k] = empty[k - len(ids)]
    return dict(off=off, s8=[x / 512 for x in sc], bo=bo, node=bytes(node),
                prims=b''.join(bytes(i) for i in ids), verts=b''.join(struct.pack('<3H', *v) for v in u16),
                interior=bytes((2 * len(ids) + 7) // 8),
                lo=[off[k] / 512 for k in range(3)], hi=[(off[k] + rng[k]) / 512 for k in range(3)])


def _header(keybits):
    h = bytearray(160)
    h[24], h[25] = 7, 2                                   # type mesh, dispatch composite
    struct.pack_into('<H', h, 26, 4)                      # flags
    h[28] = keybits
    struct.pack_into('<I', h, 64, 0xFFFFFFFF)             # shapeTagCodecInfo: none
    struct.pack_into('<4f', h, 80, 512.0, 512.0, 512.0, 0.0)
    struct.pack_into('<4f', h, 96, 1 / 512, 1 / 512, 1 / 512, 0.0)
    return h


def _node_bytes(n):
    if n is None:
        return (struct.pack('<4f', *[FMAX] * 4) + struct.pack('<4f', *[-FMAX] * 4)) * 3 + bytes(32)
    out = b''
    for a in range(3):
        l = [n['boxes'][k][0][a] if k < len(n['boxes']) else FMAX for k in range(4)]
        h = [n['boxes'][k][1][a] if k < len(n['boxes']) else -FMAX for k in range(4)]
        out += struct.pack('<4f', *l) + struct.pack('<4f', *h)
    empty = 0xFFFFFFFF if n['leaf'] else 0
    data = [n['kids'][k] if k < len(n['kids']) else empty for k in range(4)]
    out += struct.pack('<4I', *data) + bytes(4) + bytes([1 if n['leaf'] else 0, n['depth'], 0, 0])
    return out + struct.pack('<II', n['parent'], n['leaves'])


def build(tris, tag=0):
    """A mesh shape from triangles in shape-local metres (keep them local: a far offset coarsens the section boxes).
    Returns (bytes, items [(type name, offset, count)] with the shape first, (lo, hi) bounds)."""
    if not tris:
        raise ValueError('no triangles')
    tris = [u for t in tris for u in _split(t)]
    lo = [min(p[k] for t in tris for p in t) for k in range(3)]
    hi = [max(p[k] for t in tris for p in t) for k in range(3)]
    tris.sort(key=lambda t: _morton([sum(p[k] for p in t) / 3 for k in range(3)], lo, hi))
    secs, box = [], None
    for t in tris:
        tl = [min(p[k] for p in t) for k in range(3)]
        th = [max(p[k] for p in t) for k in range(3)]
        if secs and len(secs[-1]) < 4:
            nl = [min(box[0][k], tl[k]) for k in range(3)]
            nh = [max(box[1][k], th[k]) for k in range(3)]
            if all(nh[k] - nl[k] <= SECTION_SPAN for k in range(3)):
                secs[-1].append(t)
                box = (nl, nh)
                continue
        secs.append([t])
        box = (tl, th)
    sec = [_section(st) for st in secs]
    ns = len(sec)
    keybits = (max(0, math.ceil(math.log2(ns))) if ns > 1 else 0) + 9
    if keybits > 32:
        raise ValueError('%d sections: more than a 32-bit shape key can number' % ns)

    nodes = [None]

    def make(idx, parent):
        me = len(nodes)
        nodes.append(None)
        if len(idx) <= 4:
            nodes[me] = dict(leaf=True, kids=idx, parent=parent, depth=1, leaves=len(idx),
                             boxes=[(sec[i]['lo'], sec[i]['hi']) for i in idx])
            return me
        groups = [idx[i * len(idx) // 4:(i + 1) * len(idx) // 4] for i in range(4)]
        kids, boxes, depth = [], [], 0
        for gi in groups:
            c = make(gi, me)
            kids.append(c)
            depth = max(depth, nodes[c]['depth'])
            boxes.append(([min(sec[i]['lo'][k] for i in gi) for k in range(3)],
                          [max(sec[i]['hi'][k] for i in gi) for k in range(3)]))
        nodes[me] = dict(leaf=False, kids=kids, parent=parent, depth=depth + 1, leaves=len(idx), boxes=boxes)
        return me
    make(list(range(ns)), 0)

    blk = _header(keybits)
    items = [('hknpMeshShape', 0, 1)]

    def put(b, al=16):
        blk.extend(b'\0' * ((-len(blk)) % al))
        at = len(blk)
        blk.extend(b)
        return at
    end_key = ((ns + 1) << 9) - 2
    tt = put(struct.pack('<IHH', 0, tag, 0) + struct.pack('<IHH', end_key, 0xFFFF, 0))
    items.append(('hknpMeshShape::ShapeTagTableEntry', tt, 2))
    tn = put(b''.join(_node_bytes(n) for n in nodes))
    items.append(('hkcdSimdTreeNamespace::Node', tn, len(nodes)))
    gs = put(bytes(64 * ns))
    items.append(('hknpMeshShape::GeometrySection', gs, ns))
    fields = {}
    for name, key, unit in (('hknpAabb8TreeNode', 'node', 28), ('hknpMeshShape::GeometrySection::Primitive', 'prims', 4),
                            ('hkUint8', 'verts', 1), ('hkUint8', 'interior', 1)):
        for i, s in enumerate(sec):
            at = put(s[key])
            items.append((name, at, len(s[key]) // unit))
            fields[(key, i)] = (at, len(s[key]) // unit)
    blk.extend(b'\0' * ((-len(blk)) % 16))
    for i, s in enumerate(sec):
        e = gs + 64 * i
        for fo, key in ((0, 'node'), (8, 'prims'), (16, 'verts'), (24, 'interior')):
            at, n = fields[(key, i)]
            struct.pack_into('<iI', blk, e + fo, at - (e + fo), n)
        struct.pack_into('<3i', blk, e + 32, *s['off'])
        struct.pack_into('<3f', blk, e + 44, *s['s8'])
        struct.pack_into('<3h', blk, e + 56, *s['bo'])
    struct.pack_into('<iI', blk, 112, tt - 112, 2)
    struct.pack_into('<iIII', blk, 120, tn - 120, 0, len(nodes), 0)
    struct.pack_into('<II', blk, 136, 0, 1)
    struct.pack_into('<iI', blk, 144, gs - 144, ns)
    return bytes(blk), items, (lo, hi)
