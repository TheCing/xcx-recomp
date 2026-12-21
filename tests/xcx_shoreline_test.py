"""The parts of the shoreline sample (tools/xcx_shoreline.py; docs/xcx-unreal-bridge.md, "The shoreline sample") that
run without the game's data or Unreal:

- the .xsm file reads back as written, and the viewer's loader (XcxViewerActor.cpp LoadSample) expects the same magic
  and version;
- the ground under a point is the highest triangle there, and none outside every triangle;
- the picture measures: the waterline found column by column in a made-up picture, and a rock's top and bottom edges
  found where the game's picture changes colour, with the offset's sign.

    python tests/xcx_shoreline_test.py
"""
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import xcx_shoreline as xs  # noqa: E402

ACTOR_CPP = ROOT / 'unreal' / 'XcxBridgeViewer' / 'Source' / 'XcxBridgeViewer' / 'Private' / 'XcxViewerActor.cpp'


class FileTest(unittest.TestCase):
    def test_round_trip(self):
        parts = {xs.GROUND: [((0, -80, 0), (10, -79, 0), (0, -79.5, 10))],
                 xs.ROCK: [((1, 2, 3), (4, 5, 6), (7, 8, 9)), ((-1, -2, -3), (-4, -5, -6), (-7, -8, -9))],
                 xs.WATER: []}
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


if __name__ == '__main__':
    unittest.main()
