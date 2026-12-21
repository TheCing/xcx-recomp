"""The parts of the shoreline sample (tools/xcx_shoreline.py; docs/xcx-unreal-bridge.md, "The shoreline sample") that
run without the game's data or Unreal:

- the .xsm file reads back as written, and the viewer's loader (XcxViewerActor.cpp LoadSample) expects the same magic
  and version;
- the ground under a point is the highest triangle there, and none outside every triangle;
- the picture measures: the waterline found column by column in a made-up picture, and a rock's top and bottom edges
  found where the game's picture changes colour, with the offset's sign;
- the sea: the environment model's reader (tools/xcx_envmodel.py) on a small block built to the layout its docstring
  gives (a mesh, its material, textures and scrolling UV layer), the UV plane fit, and the sea draw's uniforms picked
  out of a made-up frame dump listing and turned into world space.

    python tests/xcx_shoreline_test.py
"""
import sys
import tempfile
import unittest
from pathlib import Path

import struct

import numpy as np

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import xcx_envmodel as em  # noqa: E402
import xcx_shoreline as xs  # noqa: E402

ACTOR_CPP = ROOT / 'unreal' / 'XcxBridgeViewer' / 'Source' / 'XcxBridgeViewer' / 'Private' / 'XcxViewerActor.cpp'


class FileTest(unittest.TestCase):
    def test_round_trip(self):
        parts = {xs.GROUND: [((0, -80, 0), (10, -79, 0), (0, -79.5, 10))],
                 xs.ROCK: [((1, 2, 3), (4, 5, 6), (7, 8, 9)), ((-1, -2, -3), (-4, -5, -6), (-7, -8, -9))],
                 xs.WATER: [], xs.DEEP: [((0, -115, 0), (1, -115, 0), (0, -115, 1))]}
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'a.xsm'
            xs.write_xsm(p, -80.0, parts)
            sea, back = xs.read_xsm(p)
        self.assertEqual(sea, -80.0)
        self.assertEqual(sorted(back), sorted(parts))
        for k in parts:
            self.assertEqual(len(back[k]), len(parts[k]))
            for t, u in zip(back[k], parts[k]):
                np.testing.assert_allclose(np.array(t), np.array(u, float), atol=1e-5)

    def test_viewer_reads_the_same_header(self):
        src = ACTOR_CPP.read_text(encoding='utf-8')
        self.assertIn('"%s"' % xs.MAGIC.decode(), src)
        self.assertIn('Version != %d' % xs.VERSION, src)
        self.assertIn('Kind > %d' % xs.DEEP, src)

    def test_refuses_other_files(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'b.xsm'
            p.write_bytes(b'NOPE' + bytes(12))
            with self.assertRaises(SystemExit):
                xs.read_xsm(p)


class GroundTest(unittest.TestCase):
    def test_highest_triangle(self):
        low = ((0, -82, 0), (10, -82, 0), (0, -82, 10))
        sloped = ((0, -80, 0), (10, -78, 0), (0, -80, 10))
        self.assertAlmostEqual(xs.ground_below([low, sloped], 5, 1), -79.0, places=5)
        self.assertAlmostEqual(xs.ground_below([low], 1, 1), -82.0, places=5)
        self.assertIsNone(xs.ground_below([low, sloped], 9, 9))
        self.assertIsNone(xs.ground_below([], 0, 0))


class PictureTest(unittest.TestCase):
    def test_waterline(self):
        # water above row 300 on the left half, above row 320 on the right; sand below
        h, w = 400, 200
        sand = np.zeros((h, w), bool)
        water = np.zeros((h, w), bool)
        for x in range(w):
            edge = 300 if x < 100 else 320
            water[:edge, x] = True
            sand[edge:, x] = True
        line = xs.waterline(sand, water, range(w))
        self.assertEqual(line[10], 300)
        self.assertEqual(line[150], 320)
        self.assertNotIn(5, xs.waterline(sand & False, water, [5]))

    def test_rock_edges(self):
        # the viewer's rock spans rows 100-139; the game's picture has the rock 3 rows lower: grey on blue above,
        # grey on sand below
        h, w = 240, 200
        game = np.zeros((h, w, 3), np.uint8)
        game[:] = (60, 110, 150)                 # water
        game[143:] = (200, 185, 150)             # sand
        game[103:143, 40:160] = (150, 150, 150)  # rock
        ys, xs_ = np.mgrid[100:140, 40:160]
        comp = np.stack([ys.ravel(), xs_.ravel()], 1)
        e = xs.rock_edges(comp, xs.column_gradient(game), game, 12)
        self.assertEqual(e['top_px'], 3.0)
        self.assertEqual(e['bottom_px'], 3.0)
        self.assertGreater(e['top_columns'], 40)

    def test_rock_edges_skip_dark_columns(self):
        # a character (dark) across the whole rock: no column counts
        h, w = 240, 200
        game = np.full((h, w, 3), (60, 110, 150), np.uint8)
        game[103:143, 40:160] = (150, 150, 150)
        game[80:170, 30:170] = (20, 20, 20)
        ys, xs_ = np.mgrid[100:140, 40:160]
        comp = np.stack([ys.ravel(), xs_.ravel()], 1)
        self.assertIsNone(xs.rock_edges(comp, xs.column_gradient(game), game, 12))

    def test_classify_viewer(self):
        img = np.zeros((2, 4, 3), np.uint8)
        img[0, 0] = xs.VIEW_GROUND
        img[0, 1] = xs.VIEW_ROCK
        img[0, 2] = xs.VIEW_WATER
        img[0, 3] = (255, 0, 255)                # the capsule
        self.assertEqual(list(xs.classify_viewer(img)[0]), [xs.GROUND, xs.ROCK, xs.WATER, -1])


def env_block():
    """A small environment model block: one mesh (a triangle with positions and UVs) with the material SEA_01, one
    texture, and one UV layer whose u scrolls from 0 to 1 over frames 0 to 100."""
    b = bytearray(0x2100)
    put = lambda fmt, at, *v: struct.pack_into('<' + fmt, b, at, *v)
    models, mats, anims, vert, texs = 0x100, 0x400, 0x800, 0x1000, 0x2000
    put('5I', 0, models, mats, anims, vert, texs)
    put('2I', models + 24, 0x40, 1)                           # one model
    put('2I', models + 0x40, 0x80, 1)                         # one mesh
    put('4I', models + 0x80 + 8, 0, 0, 1, 0)                  # vertex buffer 0, index buffer 0, material 0
    work = [0.5, 0, 0, 0.25, 0, 0.5, 0, 0.75]                 # a 2 x 4 UV matrix
    put('2I', mats, 0x40, 1)
    put('2I', mats + 16, 0x200, len(work))
    put('%df' % len(work), mats + 0x200, *work)
    put('I', mats + 0x40, 0x300)
    b[mats + 0x300:mats + 0x307] = b'SEA_01\0'
    put('2I', mats + 0x40 + 60, 0x280, 1)
    put('2H', mats + 0x280, 0, 3)                             # texture 0
    put('8I', anims, 1, 0x40, 1, 0x50, 1, 0x60, 2, 0x80)
    put('2H', anims + 0x40, 0, 1)
    put('4HI', anims + 0x50, 0, 0, 1, 0, 0)
    put('2I4H', anims + 0x60, 0, 2, em.TRANSLATE_U, 0, 0, 100)
    put('3f2H', anims + 0x80, 0, 0, 0.0, 0, 0)
    put('3f2H', anims + 0x90, 0, 0, 1.0, 100, 0)
    put('2I2I', vert, 0x20, 1, 0x40, 1)
    put('5I', vert + 0x20, 0x100, 3, 20, 0x60, 2)
    put('4H', vert + 0x60, 0, 12, 5, 8)                       # position, then the first UV
    put('3I', vert + 0x40, 0x200, 3, 0)
    for i, (p, uv) in enumerate((((0, -80, 0), (0, 0)), ((3, -80, 0), (1, 0)), ((0, -80, 3), (0, 1)))):
        put('5f', vert + 0x100 + 20 * i, *p, *uv)
    put('3H', vert + 0x200, 0, 1, 2)
    put('4I', texs, 1, 0x10, 0, 0x40)
    put('4I', texs + 0x10, 7, 4, 0x30, 0x40)
    b[texs + 0x30:texs + 0x34] = b'MIBL'
    b[texs + 0x40:texs + 0x44] = b'TEX\0'
    return bytes(b)


class SeaTest(unittest.TestCase):
    def test_env_model(self):
        env = em.EnvModel(env_block())
        index, mat = env.material('SEA_01')
        self.assertEqual((index, mat['textures']), (0, [0]))
        mesh = env.mesh_of(index)
        self.assertEqual(env.triangles(mesh), [((0, -80, 0), (3, -80, 0), (0, -80, 3))])
        self.assertEqual(env.attribute(mesh, 5, '2f'), [(0, 0), (1, 0), (0, 1)])
        self.assertEqual(env.textures, [{'name': 'TEX', 'usage': 7, 'mibl': b'MIBL'}])
        (layer,) = env.uv_layers(mat)
        self.assertEqual(layer['matrix'], [0.5, 0, 0, 0.25, 0, 0.5, 0, 0.75])
        self.assertIsNone(layer['v'])
        self.assertEqual((layer['u']['from'], layer['u']['to'], layer['u']['last']), (0, 1, 100))
        self.assertAlmostEqual(layer['u']['per_frame'], 0.01)
        with self.assertRaises(SystemExit):
            env.material('NOPE')
        with self.assertRaises(SystemExit):
            env.attribute(mesh, 17, '4B')                     # no colour in this buffer

    def test_fit_plane(self):
        xs_, zs = [0, 3, 0, 5], [0, 0, 3, 7]
        (a, b, c), err = xs.fit_plane(xs_, zs, [x / 3 + 11.74 for x in xs_])
        self.assertAlmostEqual(a, 1 / 3)
        self.assertAlmostEqual(b, 0)
        self.assertAlmostEqual(c, 11.74)
        self.assertLess(err, 1e-9)

    def test_frame_uniforms(self):
        c4 = {21: '1 0.8 1 0.2', 22: '0.5 -0.5 0.6 0.25', 23: '0.5 0.5 0 1'}
        rows = lambda d: ' '.join('[%d] %s' % kv for kv in d.items())
        # view rotation: the camera turned 90 degrees about y, so view x is world -z (c3[11..13]: inverse rotation)
        c3 = {11: '0 0 1 0', 12: '0 1 0 0', 13: '-1 0 0 0', 25: '1 0 0 0', 26: '0 1 0 0'}
        listing = '\n'.join([
            'pass 0180: render pass, draws 2',
            '  pipe 0 (draws 1): inst 1 idx 4',
            '    fs ubo c4 addr 0x1 size 0x1b0',
            '      [21] 9 9 9 9',
            '  pipe 1 (draws 1): inst 1 idx 2958',
            '    fs ubo c4 addr 0x2 size 0x1b0',
            '      ' + rows(c4),
            '    fs ubo c3 addr 0x3 size 0x300',
            '      ' + rows(c3),
            '    fs ubo c6 addr 0x4 size 0x70',
            '      [0] 0 1 0 0 [1] 0 0 1 0',
            'pass 0181: render pass, draws 1'])
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'passes.txt'
            p.write_text(listing, encoding='utf-8')
            want = [float(x) for k in (21, 22, 23) for x in c4[k].split()]
            f = xs.frame_uniforms(p, want)
            self.assertEqual(f['c4'][22], [0.5, -0.5, 0.6, 0.25])
            self.assertEqual(f['world']['light1'], [0, 0, -1])
            self.assertEqual(f['world']['light2'], [0, 1, 0])
            self.assertEqual(f['world']['sun'], [1, 0, 0])
            with self.assertRaises(SystemExit):
                xs.frame_uniforms(p, [0.0] * 12)


if __name__ == '__main__':
    unittest.main()
