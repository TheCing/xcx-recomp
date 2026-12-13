"""Collision written from fields (tools/havok_mesh.py, tools/havok_tag.py) and map_pieces.py's provenance check, on
made-up triangles: no game files.

  python tests/havok_writer_test.py -v
"""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import havok_mesh  # noqa: E402
import havok_tag  # noqa: E402
import map_pieces  # noqa: E402

MESH_TYPE = 133   # any number: the piece's items name it, the check compares with it


def grid_tris(n=9, cell=7.0):
    """A small bumpy grid of triangles, in shape-local metres."""
    h = lambda i, j: ((i * 7 + j * 3) % 5) * 0.4
    tris = []
    for i in range(n):
        for j in range(n):
            a = (i * cell, h(i, j), j * cell)
            b = ((i + 1) * cell, h(i + 1, j), j * cell)
            c = (i * cell, h(i, j + 1), (j + 1) * cell)
            d = ((i + 1) * cell, h(i + 1, j + 1), (j + 1) * cell)
            tris += [(a, c, b), (b, c, d)]
    return tris


def piece_of(blocks):
    """A bodies piece as tools/map_pieces.py reads it: one written body per (mesh blob, position)."""
    recs, tail, items = b'', bytearray(), []
    for k, (blob, its, pos) in enumerate(blocks):
        tail += bytes(-len(tail) % 16)
        base = len(tail)
        tail += blob
        for j, (_, o, c) in enumerate(its):
            ty = MESH_TYPE if j == 0 else 7
            items.append(((0x10 if j == 0 else 0x20) << 24 | ty, 1, base + o, c))
        recs += havok_tag.body_record(0x80000000 | k, 0, pos)
    return {'esize': havok_tag.BODY_SIZE, 'count': len(blocks), 'recs': recs, 'over': [], 'items': items,
            'tail': bytes(tail)}


class Mesh(unittest.TestCase):
    def test_round_trip(self):
        tris = grid_tris()
        blob, items, (lo, hi) = havok_mesh.build(tris, tag=3)
        got, tags, orders = havok_mesh.decode(blob)
        key = lambda t: tuple(sorted(tuple(round(v * 512) for v in p) for p in t))
        self.assertEqual(sorted(map(key, got)), sorted(map(key, tris)))
        self.assertEqual(tags[0][1], 3)
        self.assertEqual(items[0], ('hknpMeshShape', 0, 1))
        for o in orders:   # a one-node section's slot order is never identity (the game hangs on it)
            self.assertNotEqual(o, (0, 1, 2, 3))

    def test_header_from_fields(self):
        blob = havok_mesh.build(grid_tris(3))[0]
        h = havok_mesh._header(blob[28])
        self.assertEqual(blob[:112], bytes(h[:112]))
        self.assertEqual((blob[24], blob[25], struct.unpack_from('<H', blob, 26)[0]), (7, 2, 4))


class Body(unittest.TestCase):
    def test_record_fields(self):
        r = havok_tag.body_record(5, 9, (1.0, 2.0, 3.0), filter_info=2)
        self.assertEqual(len(r), havok_tag.BODY_SIZE)
        self.assertEqual(struct.unpack_from('<Q', r, 0)[0], 5)
        self.assertEqual(struct.unpack_from('<I', r, 16)[0], 2)
        self.assertEqual(struct.unpack_from('<3f', r, 48), (1.0, 2.0, 3.0))
        self.assertEqual(struct.unpack_from('<f', r, 112)[0], -1.0)


class Provenance(unittest.TestCase):
    def setUp(self):
        b1, i1, _ = havok_mesh.build(grid_tris(4))
        b2, i2, _ = havok_mesh.build(grid_tris(6, 11.0))
        self.p = piece_of([(b1, i1, (100.0, 0.0, 50.0)), (b2, i2, (900.0, -2.0, 50.0))])

    def check(self, p):
        return map_pieces.coli_provenance(p, MESH_TYPE)

    def test_written_pieces_pass(self):
        v = self.check(self.p)
        self.assertEqual((v['bodies'], v['bodies_ok'], v['meshes'], v['meshes_ok']), (2, 2, 2, 2))

    def test_other_record_field_fails(self):
        # a field the writer never sets (here the material id at 20): the record no longer rebuilds from its fields
        recs = bytearray(self.p['recs'])
        recs[havok_tag.BODY_SIZE + 20] = 4
        v = self.check(dict(self.p, recs=bytes(recs)))
        self.assertEqual(v['bodies_ok'], 1)

    def test_other_header_field_fails(self):
        tail = bytearray(self.p['tail'])
        tail[32] = 1   # convexRadius
        v = self.check(dict(self.p, tail=bytes(tail)))
        self.assertEqual(v['meshes_ok'], 1)

    def test_other_shape_counted(self):
        items = self.p['items'] + [((0x10 << 24) | (MESH_TYPE + 1), 1, 0, 1)]   # an object of another shape type
        v = self.check(dict(self.p, items=items))
        self.assertEqual(v['other_shapes'], 1)
        self.assertFalse(map_pieces.provenance_good(v))
        self.assertTrue(map_pieces.provenance_good(self.check(self.p)))

    def test_changed_bodies_as_written(self):
        """A changed game body: version 3 (runs) passes, a version 2 whole record doesn't; make judges what it wrote."""
        game_rec = havok_tag.body_record(7, 0, (1.0, 2.0, 3.0))
        moved = havok_tag.body_record(7, 0, (1.0, 2.5, 3.0))
        p = dict(self.p, array=1, ptrs=[], over=[(4, moved)])
        v3 = map_pieces.read_bodies('b.bin', map_pieces.bodies_bytes(p, {4: game_rec}))
        self.assertEqual(map_pieces.u32(map_pieces.bodies_bytes(p, {4: game_rec}), 4), 3)
        v = self.check(v3)
        self.assertEqual((v['changed'], v['changed_whole'], v['bodies_ok']), (1, 0, 2))
        v2 = map_pieces.read_bodies('b.bin', map_pieces.bodies_bytes(p))
        self.assertEqual(self.check(v2)['changed_whole'], 1)

    def test_command_reads_pieces_txt_as_parse_does(self):
        """provenance finds pieces.txt and its bodies lines as parse() does (any case, # comments), and a folder with
        no bodies line fails rather than passing with nothing judged."""
        import argparse
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            out, game = os.path.join(d, 'out'), os.path.join(d, 'game')
            os.makedirs(out)
            os.makedirs(game)
            run = lambda: map_pieces.cmd_provenance(argparse.Namespace(out=out, game=game))   # noqa: E731
            with open(os.path.join(out, 'PIECES.TXT'), 'w') as f:
                f.write('xcx-map-pieces 1\n# no bodies here\n')
            with self.assertRaisesRegex(SystemExit, 'no bodies line'):
                run()
            with open(os.path.join(out, 'PIECES.TXT'), 'a') as f:
                f.write('bodies mapcoli/abc bodies-abc.bin 64   # a note\n')
            with self.assertRaisesRegex(SystemExit, r'no abc\.wihkar'):   # the line was read: it looked for the game's
                run()


if __name__ == '__main__':
    unittest.main()
