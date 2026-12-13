"""Havok tagfile 2 (TAG0, SDK 2023.2, as in the game's collision files) and the '1RAS' archive around it: read, add
static bodies, write. Our code; the format is in docs/map-mods.md (Collision) and havok_mesh.py.

Layout: big-endian section headers (u32 size | flags << 30, 4-char tag). TAG0 holds SDKV, DATA (the objects as a memory
image), TYPE (TST1 type-name strings, TNA1 type names + template arguments, FST1 field-name strings, TBDY type bodies,
...) and INDX (ITEM: 12-byte items = type | flags << 24, DATA offset, count; PTCH: per pointer type, the DATA offsets of
pointer fields, which hold item numbers). Array fields hold 0: an array's size is its item's count.

The archive ('1RAS'): u32 size, 0x101, u32 count at +12, 64-byte entries at 0xa0 (offset, size, hash, name); entries
padded to 128 (sizes count the padding), the file padded to 2048.

No game data is in this file: types are found by name in the file being edited.
"""
import struct

import map_pieces as _mp   # the shared readers and writers of the archive and the tagfile

BODY_TYPE = 'hknpPhysicsSystemData::ExtendedBodyCinfo'
BODY_SIZE = 176
# item flags as the game's files use them: an object pointed at by a pointer field, an array's elements
ITEM_OBJECT, ITEM_ARRAY = 0x10, 0x20


varint = _mp._varint


def sections(b, off, end):
    out = []
    while off < end:
        sz, tag = struct.unpack_from('>I4s', b, off)
        sz &= 0x3FFFFFFF
        if sz < 8:
            break
        out.append((tag.decode('latin1'), off, sz))
        off += sz
    return out


class Type:
    def __init__(self, i):
        self.i, self.name, self.templ, self.parent, self.flags = i, None, [], 0, 0
        self.size = None
        self.members = []

    def __repr__(self):
        return '<%d %s>' % (self.i, self.name)


class Tag:
    def __init__(self, b):
        self.b = b
        top = sections(b, 0, len(b))
        if not top or top[0][0] != 'TAG0':
            raise ValueError('not a Havok tagfile')
        _, o, sz = top[0]
        self.sec = {}
        for tag, so, ssz in sections(b, o + 8, o + sz):
            self.sec[tag] = (so, ssz)
            if tag in ('TYPE', 'INDX'):
                for t2, so2, ssz2 in sections(b, so + 8, so + ssz):
                    self.sec[t2] = (so2, ssz2)
        do, dsz = self.sec['DATA']
        self.data = b[do + 8:do + dsz]
        self._types()
        self._index()

    def blob(self, tag):
        o, sz = self.sec[tag]
        return self.b[o + 8:o + sz]

    def _types(self):
        tst = [s.decode('latin1') for s in self.blob('TST1').split(b'\0')]
        fst = [s.decode('latin1') for s in self.blob('FST1').split(b'\0')]
        b = self.blob('TNA1')
        n, o = varint(b, 0)
        self.types = [Type(i) for i in range(n)]
        for i in range(1, n):
            t = self.types[i]
            nm, o = varint(b, o)
            t.name = tst[nm]
            nt, o = varint(b, o)
            for _ in range(nt):
                a, o = varint(b, o)
                v, o = varint(b, o)
                t.templ.append((tst[a], v))
        b = self.blob('TBDY')
        o = 0
        while o < len(b):
            ti, o = varint(b, o)
            if ti == 0:
                continue
            t = self.types[ti]
            t.parent, o = varint(b, o)
            t.flags, o = varint(b, o)
            for bit in (1, 2, 4):
                if t.flags & bit:
                    _, o = varint(b, o)
            if t.flags & 8:
                t.size, o = varint(b, o)
                _, o = varint(b, o)
            if t.flags & 16:
                _, o = varint(b, o)
            if t.flags & 32:
                nm, o = varint(b, o)
                for _ in range(nm):
                    fn, o = varint(b, o)
                    ff, o = varint(b, o)
                    if ff & 0x80:
                        _, o = varint(b, o)
                    fo, o = varint(b, o)
                    ft, o = varint(b, o)
                    t.members.append((fst[fn] if fn < len(fst) else '?%d' % fn, ff, fo, ft))
            if t.flags & 64:
                ni, o = varint(b, o)
                for _ in range(2 * ni):
                    _, o = varint(b, o)
            if t.flags & 128:
                _, o = varint(b, o)

    def _index(self):
        b = self.blob('ITEM')
        self.items = [list(struct.unpack_from('<III', b, 12 * i)) for i in range(len(b) // 12)]
        b = self.blob('PTCH')
        self.patches = []
        o = 0
        while o + 8 <= len(b):
            ti, n = struct.unpack_from('<II', b, o)
            self.patches.append((ti, list(struct.unpack_from('<%dI' % n, b, o + 8))))
            o += 8 + 4 * n

    def item(self, k):
        f, off, cnt = self.items[k]
        return f & 0xFFFFFF, f >> 24, off, cnt

    def type_index(self, name):
        for t in self.types[1:]:
            if t.name == name and not t.templ:
                return t.i
        raise KeyError('no type %s' % name)

    def member(self, type_name, field):
        """(offset, type index) of a field of a type (its own members or a parent's)."""
        t = self.types[self.type_index(type_name)]
        while t:
            for m in t.members:
                if m[0] == field:
                    return m[2], m[3]
            t = self.types[t.parent] if t.parent else None
        raise KeyError('%s has no %s' % (type_name, field))

    def bodies_item(self):
        ti = self.type_index(BODY_TYPE)
        return next(k for k in range(1, len(self.items)) if self.item(k)[0] == ti)

    def cstr(self, k):
        _, _, off, cnt = self.item(k)
        return self.data[off:off + cnt].split(b'\0')[0].decode('latin1')


section = _mp.tag_section


def _flags_of(t, tag):
    return struct.unpack_from('>I', t.b, t.sec[tag][0])[0] >> 30


def build_tag(t, data, items, patches):
    item = b''.join(struct.pack('<III', *i) for i in items)
    ptch = b''.join(struct.pack('<II', ti, len(p)) + struct.pack('<%dI' % len(p), *p) for ti, p in patches)
    typ = t.b[t.sec['TYPE'][0]:t.sec['TYPE'][0] + t.sec['TYPE'][1]]
    indx = section('INDX', _flags_of(t, 'INDX'), section('ITEM', _flags_of(t, 'ITEM'), item) +
                   section('PTCH', _flags_of(t, 'PTCH'), ptch))
    sdkv = t.b[t.sec['SDKV'][0]:t.sec['SDKV'][0] + t.sec['SDKV'][1]]
    body = sdkv + section('DATA', _flags_of(t, 'DATA'), data) + typ + indx
    return section('TAG0', struct.unpack_from('>I', t.b, 0)[0] >> 30, body)


def read_archive(raw):
    """The archive's entries [[offset, size]], checked as map_pieces.coli_view checks them."""
    v = _mp.coli_view(raw)
    if not v:
        raise ValueError('not a collision file (a 1RAS archive around a Havok tagfile)')
    return [list(e) for e in v['ents']]


def load(path):
    with open(path, 'rb') as f:
        raw = f.read()
    ents = read_archive(raw)
    return raw, ents, Tag(raw[ents[0][0]:ents[0][0] + ents[0][1]])


write_archive = _mp.coli_archive


def body_record(shape_item, name_ptr, position, filter_info=1, rotation=(0.0, 0.0, 0.0, 1.0)):
    """A static body (hknpBodyCinfo + attachedBody), every field set by name from our own values (no game record is
    copied): shape, flags 0, collision control 0, collisionFilterInfo (1 = ground, 2 = wall), material 0, quality 0,
    name, userData 0, motionType 0 (static), position, orientation, no velocity, mass -1 (static), no mass
    distribution, drag or local frame, motionPropertiesId 0xffff (none), maxDepenetrationSpeed 1, desiredBodyIndex
    0x00ffffff (any), motionId 0x7fffffff (none), look-ahead 0, activation priority 0, attachedBody -1. These are the
    values the game's own static ground bodies hold (read from its collision files); none was varied to see what the
    game does with another."""
    b = bytearray(BODY_SIZE)
    struct.pack_into('<Q', b, 0, shape_item)
    struct.pack_into('<I', b, 16, filter_info)
    struct.pack_into('<Q', b, 24, name_ptr)
    struct.pack_into('<4f', b, 48, position[0], position[1], position[2], 0.0)
    struct.pack_into('<4f', b, 64, *rotation)
    struct.pack_into('<f', b, 112, -1.0)
    struct.pack_into('<H', b, 136, 0xFFFF)
    struct.pack_into('<f', b, 140, 1.0)
    struct.pack_into('<I', b, 144, 0x00FFFFFF)
    struct.pack_into('<I', b, 148, 0x7FFFFFFF)
    struct.pack_into('<i', b, 172, -1)
    return bytes(b)


def ground_name_ptr(t):
    """The name pointer the game's own 'ground' body holds (an item number of the file being edited), else 0."""
    off_name, _ = t.member('hknpBodyCinfo', 'name')
    off_cfi, _ = t.member('hknpBodyCinfo', 'collisionFilterInfo')
    kb = t.bodies_item()
    _, _, boff, bcnt = t.item(kb)
    for i in range(bcnt):
        at = boff + BODY_SIZE * i
        nm = struct.unpack_from('<Q', t.data, at + off_name)[0]
        if nm and struct.unpack_from('<I', t.data, at + off_cfi)[0] == 1 and t.cstr(nm & 0xFFFFFFFF) == 'ground':
            return nm
    return 0


def add_bodies(raw, ents, t, blocks, filter_info=1):
    """Add one static body per block to the body array. blocks: [(blob, items [(type name, offset in blob, count)],
    position)], where items[0] is the shape the body points at. Returns the new archive bytes."""
    kb = t.bodies_item()
    _, _, boff, bcnt = t.item(kb)
    ins = boff + BODY_SIZE * bcnt
    delta = BODY_SIZE * len(blocks)
    data = bytearray(t.data)
    items = [list(i) for i in t.items]
    tail = bytearray()
    end_after = len(data) + delta
    shape_items = []
    for blob, its, _ in blocks:
        tail += b'\0' * ((-(end_after + len(tail))) % 16)
        base = end_after + len(tail)
        tail += blob
        for j, (name, o, c) in enumerate(its):
            if j == 0:
                shape_items.append(len(items))
            fl = ITEM_OBJECT if j == 0 else ITEM_ARRAY
            items.append([t.type_index(name) | (fl << 24), base + o, c])
    name_ptr = ground_name_ptr(t)
    new = bytearray()
    for (_, _, pos), si in zip(blocks, shape_items):
        new += body_record(si, name_ptr, pos, filter_info)
    data = data[:ins] + new + data[ins:] + tail
    for i in range(1, len(t.items)):
        if items[i][1] >= ins:
            items[i][1] += delta
    items[kb][2] += len(blocks)
    off_shape, shape_ptr_type = t.member('hknpBodyCinfo', 'shape')
    off_name, name_ptr_type = t.member('hknpBodyCinfo', 'name')
    listed = {ti for ti, _ in t.patches}
    if shape_ptr_type not in listed or (name_ptr and name_ptr_type not in listed):
        raise ValueError("the file has no pointer list for a body's shape or name field")
    patches = []
    for ti, p in t.patches:
        p = [o + delta if o >= ins else o for o in p]
        for j in range(len(blocks)):
            at = ins + BODY_SIZE * j
            if ti == shape_ptr_type:
                p.append(at + off_shape)
            if ti == name_ptr_type and name_ptr:
                p.append(at + off_name)
        patches.append((ti, sorted(p)))
    data += b'\0' * ((-len(data)) % 16)
    return write_archive(raw, ents, build_tag(t, bytes(data), items, patches))
