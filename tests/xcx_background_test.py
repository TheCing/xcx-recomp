"""tools/xcx_background_check.py on made-up pictures of the bridge's test pattern (runtime/shaders/bg_pattern.frag,
drawn by runtime/vk_background.c): the pattern alone, under an interface box, under a fade, and no pattern at all.

    python tests/xcx_background_test.py [-v]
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
import xcx_background_check as bg  # noqa: E402


def pattern(h, w, frame):
    """The shader's picture, computed again from its comment (one row of pixels at a time is enough here)."""
    img, col, cell = bg.squares(h, w)
    img = img.copy()
    img[col == frame % math.ceil(w / cell)] = 255
    band = h - math.floor(cell / 2)
    xs = np.arange(w)
    bits = 31 - np.minimum((xs + 0.5) * 32 // w, 31).astype(int)
    img[band:, :] = (((frame >> bits) & 1) * 255)[None, :, None]
    return img


def save(img, path):
    from PIL import Image
    Image.fromarray(np.clip(img, 0, 255).astype(np.uint8)).save(path)
    return path


class Background(unittest.TestCase):
    def test_the_shader_and_the_check_agree_on_the_squares(self):
        # the shader's colour table and cell size, read from its source
        src = (ROOT / 'runtime' / 'shaders' / 'bg_pattern.frag').read_text(encoding='utf-8')
        table = re.search(r'COLORS\[6\] = vec3\[6\]\((.*?)\);', src).group(1)
        cols = [tuple(int(v) for v in t.split(',')) for t in re.findall(r'vec3\(([^)]*)\)', table)]
        self.assertEqual(cols, [tuple(v // 255 for v in c) for c in bg.COLORS.tolist()])
        self.assertIn('floor(p.size.y / 9.0)', src)
        self.assertIn('(i + 2u * j) % 6u', src)

    def test_verdicts(self):
        h, w = 540, 960
        base = pattern(h, w, 1234)
        hud = base.copy()
        hud[20:120, 700:940] = (30, 30, 40)            # a minimap-sized box
        hud[480:500, 0:300] = (200, 200, 200)
        faded = base * 0.4
        faded[20:60, 800:940] = 255                    # the HUD stays bright over a fade
        cases = {'pattern': base, 'interface': hud, 'faded': faded, 'own picture': np.full((h, w, 3), 40)}
        with tempfile.TemporaryDirectory() as d:
            for want, img in cases.items():
                r = bg.check(save(img, Path(d) / 'x.png'))
                self.assertEqual(r['verdict'], want, r)
                if want != 'own picture':
                    self.assertEqual(r['column'], 1234 % math.ceil(w / math.floor(h / 9)), r)
            self.assertAlmostEqual(bg.check(save(faded, Path(d) / 'f.png'))['dim'], 0.4, delta=0.01)


if __name__ == '__main__':
    unittest.main()
