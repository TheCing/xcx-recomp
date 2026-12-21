"""tools/xcx_world.py without game data: a made-up glTF laid out as xc3_gltf lays out the world map (a root with
group0, terrain in world coordinates, and group1, props placed by their nodes' matrices), cut by `area` and read back."""
import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import xcx_world  # noqa: E402


def make_gltf(folder):
    """Two terrain triangles (one at the origin, one 1 km away), a 2 m prop mesh placed at (10, 0, 0) and at
    (500, 0, 0), and a batch: a prop mesh with triangles at x = 5 and x = 900 placed once from x = 400."""
    buf = bytearray()
    views, accessors = [], []

    def add(arr, kind):
        arr = np.ascontiguousarray(arr)
        views.append({'buffer': 0, 'byteOffset': len(buf), 'byteLength': arr.nbytes})
        buf.extend(arr.tobytes())
        ct = 5126 if arr.dtype == np.float32 else 5125
        acc = {'bufferView': len(views) - 1, 'componentType': ct, 'count': len(arr), 'type': kind}
        if kind == 'VEC3':
            acc['min'], acc['max'] = arr.min(0).tolist(), arr.max(0).tolist()
        accessors.append(acc)
        return len(accessors) - 1

    def mesh(pos, mat):
        pos = np.array(pos, np.float32)
        n = np.tile(np.array([0, 1, 0], np.float32), (len(pos), 1))
        uv = np.zeros((len(pos), 2), np.float32)
        return {'primitives': [{'attributes': {'POSITION': add(pos, 'VEC3'), 'NORMAL': add(n, 'VEC3'),
                                               'TEXCOORD_0': add(uv, 'VEC2')},
                                'indices': add(np.arange(len(pos), dtype=np.uint32), 'SCALAR'), 'material': mat}]}
    meshes = [
        mesh([[0, 0, 0], [0, 0, 5], [5, 0, 0], [1000, 0, 0], [1000, 0, 5], [1005, 0, 0]], 0),
        mesh([[0, 0, 0], [0, 2, 0], [1, 0, 0]], 1),
        mesh([[-395, 0, 0], [-395, 1, 0], [-394, 0, 0], [500, 0, 0], [500, 1, 0], [501, 0, 0]], 1),
    ]

    def at(x):
        return {'mesh': 1, 'matrix': [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, 0, 0, 1]}
    nodes = [{'name': 'ma.root0', 'children': [1, 3]},
             {'name': 'group0', 'children': [2]}, {'mesh': 0},
             {'name': 'group1', 'children': [4, 5, 6]}, at(10), at(500),
             {'mesh': 2, 'translation': [400, 0, 0]}]
    g = {'asset': {'version': '2.0'}, 'scene': 0, 'scenes': [{'nodes': [0]}], 'nodes': nodes, 'meshes': meshes,
         'materials': [{'name': 'sand', 'pbrMetallicRoughness': {'baseColorTexture': {'index': 0}}},
                       {'name': 'rock', 'alphaMode': 'MASK', 'alphaCutoff': 0.25, 'doubleSided': True}],
         'textures': [{'source': 0}], 'images': [{'uri': 'sand.png'}],
         'buffers': [{'uri': 'w.bin', 'byteLength': len(buf)}], 'bufferViews': views, 'accessors': accessors}
    (folder / 'w.bin').write_bytes(bytes(buf))
    (folder / 'w.gltf').write_text(json.dumps(g), encoding='utf-8')
    return folder / 'w.gltf'


class AreaTest(unittest.TestCase):
    def test_cut_and_read_back(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            gltf = make_gltf(d)
            out = d / 'a.xwa'
            xcx_world.main(['area', '--gltf', str(gltf), '--at=0,0', '--radius', '100', '--out', str(out)])
            (x, z, r), mats, meshes, inst = xcx_world.read_xwa(out)
            self.assertEqual((x, z, r), (0, 0, 100))
            terrain = [m for m in meshes if m[0] == 0]
            props = [m for m in meshes if m[0] == 1]
            # the near terrain triangle only
            self.assertEqual(len(terrain), 1)
            self.assertEqual(len(terrain[0][2]), 3)
            self.assertLess(np.abs(terrain[0][1][:, 0]).max(), 10)
            # the prop mesh once, with its near placement; the batch cut to its near triangle, in world coordinates
            placed = [(meshes[mi][0], m) for mi, m in inst if meshes[mi][0] == 1 and not np.allclose(m, np.eye(4)[:3])]
            self.assertEqual(len(placed), 1)
            self.assertAlmostEqual(placed[0][1][0, 3], 10)
            batch = [m for m in props if len(m[2]) == 3 and m[1][:, 0].min() > 4]
            self.assertEqual(len(batch), 1)
            self.assertAlmostEqual(float(batch[0][1][:, 0].min()), 5, places=4)
            # materials: texture as an absolute path, alpha mode, cutoff and sides kept
            by = {m[0]: m for m in mats}
            self.assertTrue(by['sand'][2].endswith('sand.png') and Path(by['sand'][2]).is_absolute())
            self.assertEqual(by['rock'][3:], (1, 0.25, 1))

    def test_cells(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            gltf = make_gltf(d)
            out = d / 'cells'
            xcx_world.main(['cells', '--gltf', str(gltf), '--cell', '500', '--out', str(out)])
            size, mats, props, cells = xcx_world.read_world(out)
            self.assertEqual(size, 500)
            by_cell = {(c[0], c[1]): xcx_world.read_cell(out, c) for c in cells}
            # the terrain triangles in the cells under them: (0, 0) and (2, 0)
            terrain = {k: sum(len(m[2]) // 3 for m in v[0] if m[0] == 0) for k, v in by_cell.items()}
            self.assertEqual(terrain.get((0, 0)), 1)
            self.assertEqual(terrain.get((2, 0)), 1)
            # the prop placed twice, once in (0, 0) and once in (1, 0), stored once in props.bin
            placed = sorted((k, round(float(m[0, 3]))) for k, v in by_cell.items() for mi, m in v[1])
            self.assertEqual(placed, [((0, 0), 10), ((1, 0), 500)])
            self.assertEqual(len({mi for v in by_cell.values() for mi, m in v[1]}), 1)
            # the batch, cut into world coordinates: its triangles at x = 5 and x = 900
            batch = sorted(round(float(m[1][:, 0].min())) for v in by_cell.values() for m in v[0] if m[0] == 1)
            self.assertEqual(batch, [5, 900])

    def test_large_meshes_are_split(self):
        rng = np.random.default_rng(1)
        n = xcx_world.CHUNK * 2 + 5
        pos = rng.random((n * 3, 3)).astype(np.float32)
        tri = np.arange(n * 3, dtype=np.uint32).reshape(-1, 3)
        z = np.zeros((n * 3, 3), np.float32)
        uv = np.zeros((n * 3, 2), np.float32)
        pieces = list(xcx_world.split_chunk([(pos, z, uv, tri)]))
        self.assertEqual([len(p[3]) for p in pieces], [xcx_world.CHUNK, xcx_world.CHUNK, 5])
        # each piece's triangles are the same corners as before
        got = np.concatenate([p[0][p[3]] for p in pieces])
        self.assertTrue(np.array_equal(got, pos[tri]))

    def test_refuses_other_files(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'x.xwa'
            p.write_bytes(b'XWA1' + struct.pack('<4I3f', 2, 0, 0, 0, 0, 0, 0))
            with self.assertRaises(SystemExit):
                xcx_world.read_xwa(p)


if __name__ == '__main__':
    unittest.main()
