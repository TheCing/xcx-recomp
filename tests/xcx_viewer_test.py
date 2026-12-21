"""The parts of the Unreal bridge viewer (unreal/XcxBridgeViewer, tools/xcx_viewer.py) that run without Unreal:

- the plugin's copy of the sample and block offsets matches runtime/xcx_bridge_format.h and xcx_bridge_share.h, and
  its frame-to-game writer's matches the background block, runtime/xcx_bridge_bg.h;
- the viewer's way of drawing a sample (XCX to Unreal basis, a camera made from forward and up, the projection
  matrix XcxViewerLocalPlayer.cpp builds), done here in numpy, puts every point on the same pixel as the game's own
  matrices do, and a mirrored basis does not;
- the screenshot measurement finds markers to a fraction of a pixel and catches a mirrored picture.

    python tests/xcx_viewer_test.py
"""
import math
import re
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import xcx_bridge_read as xbr  # noqa: E402
import xcx_viewer as xv  # noqa: E402

PLUGIN_SAMPLE_H = ROOT / 'unreal' / 'XcxBridgeViewer' / 'Source' / 'XcxBridgeViewer' / 'Public' / 'XcxBridgeSample.h'
W, H = 1920, 1080


def to_ue(v):
    return np.array([v[2], -v[0], v[1]], float)


def viewer_project(s, p, flip=False):
    """Pixel of world point p as the viewer draws sample s (XcxViewerActor.cpp SetCamera and
    XcxViewerLocalPlayer.cpp GetProjectionData). flip: a basis that keeps handedness (z, x, y), which mirrors."""
    conv = (lambda v: np.array([v[2], v[0], v[1]], float)) if flip else to_ue
    m = s.view
    c = [-(m[0 + j] * m[3] + m[4 + j] * m[7] + m[8 + j] * m[11]) for j in range(3)]
    f = conv([-m[8], -m[9], -m[10]])
    u = conv([m[4], m[5], m[6]])
    x = f / np.linalg.norm(f)
    y = np.cross(u / np.linalg.norm(u), x)   # Unreal's FRotationMatrix::MakeFromXZ
    y /= np.linalg.norm(y)
    z = np.cross(x, y)
    d = 100 * conv(p) - 100 * conv(c)
    xv_, yv, zv = d @ y, d @ z, d @ x   # Unreal view space: x right, y up, z forward
    sx, cx, sy, cy = abs(s.proj[0]), math.copysign(1, s.proj[0]) * s.proj[2], abs(s.proj[5]), \
        math.copysign(1, s.proj[5]) * s.proj[6]
    nx, ny = sx * xv_ / zv - cx, sy * yv / zv - cy
    return (nx + 1) / 2 * W, (1 - ny) / 2 * H


def fake_screenshot(s, anchor, mirror=False):
    """A picture with a disc of each marker's colour where the game's matrices put it (or mirrored left-right)."""
    img = np.zeros((H, W, 3), np.uint8)
    yy, xx = np.mgrid[0:H, 0:W]
    rgb = {'red': (255, 0, 0), 'green': (0, 255, 0), 'blue': (0, 0, 255), 'yellow': (255, 255, 0),
           'cyan': (0, 255, 255), 'orange': (255, 124, 0)}
    for _, colour, p in xv.markers(s, anchor):
        px, py = xv.project(s, p, W, H)
        if mirror:
            px = W - px
        img[(xx + 0.5 - px) ** 2 + (yy + 0.5 - py) ** 2 <= 12 ** 2] = rgb[colour]
    return img


class Viewer(unittest.TestCase):
    def test_plugin_offsets_match_the_c_headers(self):
        c = {}
        for h in ('xcx_bridge_format.h', 'xcx_bridge_share.h'):
            text = (ROOT / 'runtime' / h).read_text(encoding='utf-8')
            for name, val in re.findall(r'\b(XB[RM]_[A-Z_]+)\s*=\s*([0-9]+)\b', text):
                c[name] = int(val)
            for name, val in re.findall(r'#define\s+(XB[RM]_[A-Z_]+)\s+(0x[0-9A-Fa-f]+|[0-9]+)u?\b', text):
                c[name] = int(val, 0)
            for name, bit in re.findall(r'\b(XB[RME]_[A-Z_]+)\s*=\s*1u\s*<<\s*([0-9]+)', text):
                c[name] = 1 << int(bit)
        plugin = (PLUGIN_SAMPLE_H).read_text(encoding='utf-8')
        found = 0
        for name, val in re.findall(r'constexpr\s+\w+\s+(XB[RM]_[A-Z_]+)\s*=\s*(0x[0-9A-Fa-f]+|[0-9]+)u?;', plugin):
            self.assertIn(name, c, f'{name} is not in the C headers')
            self.assertEqual(int(val, 0), c[name], name)
            found += 1
        for name, bit in re.findall(r'constexpr\s+\w+\s+(XB[RME]_[A-Z_]+)\s*=\s*1u\s*<<\s*([0-9]+);', plugin):
            self.assertEqual(1 << int(bit), c[name], name)
            found += 1
        self.assertGreater(found, 30)

    def test_frame_to_game_matches_the_background_block(self):
        # XcxBackgroundOut.h writes the block runtime/xcx_bridge_bg.h describes: the same sizes and offsets
        text = (ROOT / 'runtime' / 'xcx_bridge_bg.h').read_text(encoding='utf-8')
        c = {n: int(v, 0) for n, v in re.findall(r'#define\s+(XBG_[A-Z_0-9]+)\s+(0x[0-9A-Fa-f]+|[0-9]+)u?\b', text)}
        c.update({n: int(v) for n, v in re.findall(r'\b(XBG_[A-Z_0-9]+)\s*=\s*([0-9]+)\b', text)})
        plugin = (PLUGIN_SAMPLE_H.parent / 'XcxBackgroundOut.h').read_text(encoding='utf-8')
        p = {n: int(v, 0) for n, v in re.findall(r'\b([A-Z][A-Za-z0-9]+)\s*=\s*(0x[0-9A-Fa-f]+|[0-9]+)\b', plugin)}
        names = {'Magic': 'XBG_MAGIC', 'Version': 'XBG_VERSION', 'HeaderBytes': 'XBG_HEADER_BYTES',
                 'SlotHeader': 'XBG_SLOT_HEADER', 'Slots': 'XBG_SLOTS', 'MaxW': 'XBG_MAX_W', 'MaxH': 'XBG_MAX_H',
                 'OffVersion': 'XBG_OFF_VERSION', 'OffState': 'XBG_OFF_STATE', 'OffMaxW': 'XBG_OFF_MAX_W',
                 'OffMaxH': 'XBG_OFF_MAX_H', 'OffNow': 'XBG_OFF_NOW', 'SlotSeq': 'XBG_S_SEQ', 'SlotW': 'XBG_S_W',
                 'SlotH': 'XBG_S_H', 'SlotStamp': 'XBG_S_STAMP', 'SlotTime': 'XBG_S_TIME',
                 'SlotProducer': 'XBG_S_PRODUCER', 'SlotFormat': 'XBG_S_FORMAT', 'SlotPixels': 'XBG_S_PIXELS',
                 'StateOpen': 'XBG_OPEN', 'FormatRGBA8': 'XBG_RGBA8', 'OffShownStamp': 'XBG_OFF_SHOWN_STAMP',
                 'OffShownAt': 'XBG_OFF_SHOWN_AT', 'SlotAhead': 'XBG_S_AHEAD'}
        for ours, theirs in names.items():
            self.assertIn(ours, p, ours)
            self.assertEqual(p[ours], c[theirs], ours)

    def test_camera_moved_ahead_lands_on_a_steady_motion(self):
        # tools/xcx_background_lag.py predicted, the maths of XcxViewerActor.cpp SetCamera: a camera orbiting a point
        # at a steady rate while the point travels, moved ahead by k frames from its last two, turns exactly as the
        # camera of frame n + k and lands within a few centimetres of it (the orbit bends; the guess goes straight)
        import xcx_background_lag as lag
        base = xv.encode(view=xv.look_at((0, 2, 8), (0, 1, 0), (0, 1, 0)), proj=xv.perspective(50, 16 / 9),
                         flags=xbr.CAMERA)
        s0 = xbr.parse_sample(base)

        def orbit(i):
            a = 0.03 * i
            eye = (8 * math.sin(a) + 0.2 * i, 2.0, 8 * math.cos(a))
            return lag.with_pose(s0, *lag.pose(s0.__class__(**{**s0.__dict__, 'view': xv.look_at(
                eye, (0.2 * i, 1, 0), (0, 1, 0))})))
        for k in (1, 2, 3):
            got = lag.predicted(orbit(9), orbit(10), k)
            np.testing.assert_allclose(got.view, orbit(10 + k).view, atol=0.05)

    def test_viewer_drawing_matches_the_game_matrices(self):
        rng = np.random.default_rng(1)
        for raw in xv.synth_samples():
            s = xbr.parse_sample(raw)
            pts = [p for _, _, p in xv.markers(s, xv.SYNTH_ANCHOR)]
            pts += [tuple(np.add(xv.SYNTH_ANCHOR, rng.uniform(-4, 4, 3))) for _ in range(50)]
            for p in pts:
                want = xv.project(s, p, W, H)
                if want is None:
                    continue
                got = viewer_project(s, p)
                self.assertLess(math.hypot(got[0] - want[0], got[1] - want[1]), 0.01, (s.seq, p))   # float32 matrices

    def test_a_handedness_keeping_basis_mirrors(self):
        s = xbr.parse_sample(xv.synth_samples()[0])
        red = [p for n, _, p in xv.markers(s, xv.SYNTH_ANCHOR) if n.startswith('red')][0]
        green = [p for n, _, p in xv.markers(s, xv.SYNTH_ANCHOR) if n.startswith('green')][0]
        self.assertGreater(xv.project(s, red, W, H)[0], xv.project(s, green, W, H)[0])   # +x on the right
        self.assertGreater(viewer_project(s, red)[0], viewer_project(s, green)[0])
        self.assertLess(viewer_project(s, red, flip=True)[0], viewer_project(s, green, flip=True)[0])

    def test_facing(self):
        # facing 0 is +z, 90 is +x; the nose sits that way from the leader
        s = xbr.parse_sample(xv.synth_samples()[1])   # facing 90
        nose = [p for n, _, p in xv.markers(s, xv.SYNTH_ANCHOR) if n.startswith('cyan')][0]
        self.assertAlmostEqual(nose[0] - s.pos[0], xv.NOSE_AHEAD, places=5)
        self.assertAlmostEqual(nose[2] - s.pos[2], 0, places=5)

    def test_measure_finds_markers_and_catches_a_mirror(self):
        from PIL import Image
        with tempfile.TemporaryDirectory() as d:
            for mirror in (False, True):
                folder = Path(d) / ('mirror' if mirror else 'plain')
                folder.mkdir()
                lines = []
                for raw in xv.synth_samples():
                    s = xbr.parse_sample(raw)
                    png, sample = folder / f'shot_{s.seq}.png', folder / f'shot_{s.seq}.xbr'
                    Image.fromarray(fake_screenshot(s, xv.SYNTH_ANCHOR, mirror)).save(png)
                    sample.write_bytes(raw)
                    lines.append(f'{{"png": "{png.as_posix()}", "sample": "{sample.as_posix()}", "seq": {s.seq}, '
                                 f'"anchor": {list(xv.SYNTH_ANCHOR)}, "has_anchor": true, "width": {W}, '
                                 f'"height": {H}}}')
                (folder / 'shots.jsonl').write_text('\n'.join(lines) + '\n')
                rows, worst, problems = xv.measure(folder, quiet=True)
                if mirror:
                    self.assertTrue(problems)
                    self.assertGreater(worst, 50)
                else:
                    self.assertEqual(problems, [])
                    self.assertEqual(len(rows), 4 * 5 + 2)   # the enemy in two views (the third is depleted)
                    self.assertLess(worst, 0.25)   # a rasterised disc's centroid


if __name__ == '__main__':
    unittest.main()
