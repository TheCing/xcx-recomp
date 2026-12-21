"""Check the game's screenshots taken with XCX_BRIDGE_BACKGROUND=pattern (runtime/vk_background.c): per picture, how
much of it is the test pattern exactly, how dark the rest of the pattern is, and so whether the game's interface, a
fade or nothing at all was drawn over it.

The pattern (runtime/shaders/bg_pattern.frag) is computed here again: squares of a ninth of the height in six pure
colours, one white column (frame mod columns, found in the picture), and along the bottom half a square of black and
white cells with the frame's number. A pixel matches when every channel is within TOLERANCE of the pattern's. `dim` is
the median of picture over pattern on the pattern's lit channels over the whole picture, and `dimmed` the share of
pixels that match the pattern scaled by it: a fade drawn over the scene darkens the whole pattern by one factor.

    python tools/xcx_background_check.py <png or folder> ... [--csv out.csv] [--expect-pattern] [--sheet out.png]

Each line: the picture, the pattern's share of its pixels, the white column, dim, and a verdict:
    pattern      over 99.5 % of the pixels are the pattern: nothing drawn over it (XCX_HIDE_UI)
    interface    the pattern with something drawn over part of it (the HUD, a menu)
    faded        the pattern under a fade: over half the pixels are the pattern darkened by one factor (dim)
    own picture  no pattern, plain or darkened (under 10 %): a frame without the scene's draw (a load, DLSS, a movie)
--expect-pattern fails (exit 1) when a picture has no pattern at all.
"""
import argparse
import math
import sys
from pathlib import Path

import numpy as np

TOLERANCE = 6
COLORS = np.array([(1, 0, 0), (0, 1, 0), (0, 0, 1), (1, 1, 0), (1, 0, 1), (0, 1, 1)], np.int16) * 255


def load(path):
    from PIL import Image
    with Image.open(path) as im:
        return np.asarray(im.convert('RGB')).astype(np.int16)


def squares(h, w):
    """The pattern without its white column and band: colour per pixel, and the square's column index."""
    cell = math.floor(h / 9)
    ys, xs = np.mgrid[0:h, 0:w]
    i, j = (xs + 0.5) // cell, (ys + 0.5) // cell
    return COLORS[((i + 2 * j) % 6).astype(int)], i.astype(int), cell


def expected(img):
    """The pattern for this picture, the band's mask and the white column: the column whose pixels are the brightest
    grey (equal channels) in most rows, so a darkened pattern finds it too."""
    h, w = img.shape[:2]
    want, col, cell = squares(h, w)
    band = np.zeros((h, w), bool)
    band[h - math.floor(cell / 2):, :] = True
    columns = math.ceil(w / cell)
    grey = (img.max(axis=2) - img.min(axis=2) <= TOLERANCE) & (img.min(axis=2) > 20) & ~band
    score = [grey[col == c].mean() if (col == c).any() else 0 for c in range(columns)]
    c = int(np.argmax(score))
    want = want.copy()
    want[(col == c) & ~band] = 255
    return want, band, c, score[c]


def check(path):
    img = load(path)
    want, band, column, col_score = expected(img)
    body = ~band
    share = float(np.all(np.abs(img - want) <= TOLERANCE, axis=2)[body].mean())
    lit = (want > 0) & body[..., None]
    dim = float(np.median(img[lit] / want[lit])) if lit.any() else 0.0
    dimmed = float(np.all(np.abs(img - dim * want) <= TOLERANCE, axis=2)[body].mean()) if dim > 0.02 else 0.0
    if share > 0.995:
        verdict = 'pattern'
    elif dim < 0.95 and dimmed > 0.5:
        verdict = 'faded'
    elif max(share, dimmed) < 0.1:   # a flat dark picture matches a dimmed white column (1/16 of it)
        verdict = 'own picture'
    else:
        verdict = 'interface'
    return dict(png=Path(path).name, share=share, column=column, column_white=col_score, dim=dim, dimmed=dimmed,
                verdict=verdict)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('paths', nargs='+')
    ap.add_argument('--csv')
    ap.add_argument('--expect-pattern', action='store_true')
    a = ap.parse_args(argv)
    files = []
    for p in map(Path, a.paths):
        files += sorted(p.glob('*.png')) if p.is_dir() else [p]
    rows = [check(f) for f in files]
    for r in rows:
        print(f"{r['png']:>40}  pattern {100 * r['share']:6.2f} %  dimmed {100 * r['dimmed']:6.2f} % at {r['dim']:.2f}  "
              f"column {r['column']:2d}  {r['verdict']}")
    counts = {}
    for r in rows:
        counts[r['verdict']] = counts.get(r['verdict'], 0) + 1
    print(f'{len(rows)} pictures: ' + ', '.join(f'{n} {k}' for k, n in sorted(counts.items())))
    if a.csv:
        Path(a.csv).write_text('png,share,dimmed,dim,column,column_white,verdict\n' + ''.join(
            f"{r['png']},{r['share']:.5f},{r['dimmed']:.5f},{r['dim']:.3f},{r['column']},{r['column_white']:.3f},"
            f"{r['verdict']}\n"
            for r in rows), encoding='utf-8')
    return 1 if a.expect_pattern and counts.get('own picture') else 0


if __name__ == '__main__':
    sys.exit(main())
