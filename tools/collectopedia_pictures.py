"""Collectopedia pictures for a mod (docs/regions.md, "Collectopedia pictures"): BC7 DDS files of the sizes the game's
own Collectopedia picture sheets use, a region banner's 624x136 and a collectible icon's 80x80. Made only from the
author's own pictures: the tool reads no game file.

    python tools/collectopedia_pictures.py icon   IN.png OUT.dds
    python tools/collectopedia_pictures.py banner IN.png OUT.dds [--crop X,Y,W,H] [--y 0.5] [--no-grade]

icon:   any picture, scaled to fit 80x80 (aspect kept, centered on transparency when it isn't square).
banner: a screenshot (an in-game one is fine): a 624x136 strip is cut from it (--crop in the input's pixels, or the
        full width, or the middle of a wider picture, at height --y, 0 top .. 1 bottom, of the strip's center), then
        graded like the game's own region banners (their brightness, contrast and saturation ranges, a slight
        darkening toward the bottom where the name and percent sit) and given their transparent left and right edges.
        A camera photo is turned upright by its EXIF orientation first; --crop is in the upright picture's pixels.

Both are written as DDS (DXGI BC7_UNORM) with every mip down to 1x1. The encoder is this file's own: BC7 mode 6 (one
subset, RGBA endpoints with a p-bit each, 4-bit indices), endpoints from the block's principal axis, refined once by
least squares. Needs numpy and Pillow (tools/requirements.txt).
"""
import argparse
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageOps, UnidentifiedImageError

BANNER = (624, 136)
ICON = (80, 80)
WEIGHTS = np.array([0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64], np.int32)

# The game's region banners, measured (2026-11-29) over the five of them: luminance mean 83..164, standard deviation
# 28..56, mean saturation 0.23..0.52, rows darker by about 5% at the bottom than the top. A picture already inside a
# range is left there; one outside is moved to the range's nearest end.
LUM_MEAN = (83.0, 164.0)
LUM_STD = (28.0, 56.0)
SAT_MEAN = (0.23, 0.52)
BOTTOM_DARKEN = 0.05
GAIN_MAX = 4.0   # the most a pixel's color is multiplied by when its brightness is raised
EDGE = 3   # transparent columns on each side; the next one is half transparent


# ---- BC7 mode 6 -----------------------------------------------------------------------------------------------------

def _palette(e0, e1):
    """(n, 4) endpoints (0..255) -> (n, 16, 4) palette."""
    w = WEIGHTS[None, :, None]
    return ((64 - w) * e0[:, None, :] + w * e1[:, None, :] + 32) >> 6


def _quantize(e):
    """(n, 4) float endpoints -> (n, 4) 8-bit values whose low bits (the p-bit) agree, and the p-bits."""
    best, bestp, beste = None, None, None
    for p in (0, 1):
        q = np.clip(np.rint((e - p) / 2), 0, 127).astype(np.int32)
        v = q * 2 + p
        err = ((v - e) ** 2).sum(1)
        if best is None:
            best, bestp, beste = v, np.full(len(e), p), err
        else:
            take = err < beste
            best[take], bestp[take], beste[take] = v[take], p, err[take]
    return best, bestp


def _indices(px, e0, e1):
    pal = _palette(e0, e1).astype(np.int32)                          # (n, 16, 4)
    # (n, 16 px, 16 entries); at most 4 * 255^2 each, so int32 holds it
    d = ((px[:, :, None, :].astype(np.int32) - pal[:, None, :, :]) ** 2).sum(-1)
    return d.argmin(-1), d.min(-1).sum(1)


def encode_bc7(rgba):
    """(h, w, 4) uint8 -> BC7 blocks, row by row, 16 bytes each."""
    h, w = rgba.shape[:2]
    bw, bh = (w + 3) // 4, (h + 3) // 4
    pad = np.zeros((bh * 4, bw * 4, 4), np.uint8)
    pad[:h, :w] = rgba
    if w % 4: pad[:, w:] = pad[:, w - 1:w]
    if h % 4: pad[h:, :] = pad[h - 1:h, :]
    px = pad.reshape(bh, 4, bw, 4, 4).transpose(0, 2, 1, 3, 4).reshape(-1, 16, 4).astype(np.float64)
    mean = px.mean(1, keepdims=True)
    c = px - mean
    cov = np.einsum('npi,npj->nij', c, c)
    # Start from the block's covariance column with the largest variance: a fixed start such as (1, 1, 1, 1) is
    # orthogonal to some blocks' only axis (two colors of equal sum, red and green), which then collapse to their mean.
    axis = np.take_along_axis(cov, cov.diagonal(0, 1, 2).argmax(1)[:, None, None], 2)[..., 0]
    axis /= np.maximum(np.linalg.norm(axis, axis=1, keepdims=True), 1e-9)
    for _ in range(8):                                              # power iteration for the principal axis
        axis = np.einsum('nij,nj->ni', cov, axis)
        axis /= np.maximum(np.linalg.norm(axis, axis=1, keepdims=True), 1e-9)
    t = np.einsum('npi,ni->np', c, axis)
    e0f = mean[:, 0] + t.min(1)[:, None] * axis
    e1f = mean[:, 0] + t.max(1)[:, None] * axis
    e0, p0 = _quantize(np.clip(e0f, 0, 255))
    e1, p1 = _quantize(np.clip(e1f, 0, 255))
    idx, err = _indices(px, e0, e1)
    # one least-squares refit of the endpoints from the indices
    wgt = WEIGHTS[idx] / 64.0                                       # (n, 16)
    a, b = 1 - wgt, wgt
    aa, ab, bb = (a * a).sum(1), (a * b).sum(1), (b * b).sum(1)
    det = aa * bb - ab * ab
    ok = np.abs(det) > 1e-6
    ax, bx = np.einsum('np,npc->nc', a, px), np.einsum('np,npc->nc', b, px)
    r0 = np.where(ok[:, None], (bb[:, None] * ax - ab[:, None] * bx) / np.where(ok, det, 1)[:, None], e0f)
    r1 = np.where(ok[:, None], (aa[:, None] * bx - ab[:, None] * ax) / np.where(ok, det, 1)[:, None], e1f)
    q0, s0 = _quantize(np.clip(r0, 0, 255))
    q1, s1 = _quantize(np.clip(r1, 0, 255))
    idx2, err2 = _indices(px, q0, q1)
    better = err2 < err
    e0[better], e1[better], p0[better], p1[better] = q0[better], q1[better], s0[better], s1[better]
    idx[better] = idx2[better]
    # the first pixel's index must have its top bit clear: else swap the endpoints and mirror the indices
    flip = idx[:, 0] >= 8
    e0[flip], e1[flip] = e1[flip].copy(), e0[flip].copy()
    p0[flip], p1[flip] = p1[flip].copy(), p0[flip].copy()
    idx[flip] = 15 - idx[flip]
    out = bytearray()
    for n in range(len(px)):
        v, pos = 1 << 6, 7                                          # mode 6
        for ch in range(4):
            for e in (e0[n, ch], e1[n, ch]):
                v |= (int(e) >> 1) << pos
                pos += 7
        v |= int(p0[n]) << pos
        v |= int(p1[n]) << (pos + 1)
        pos += 2
        for i in range(16):
            bits = 3 if i == 0 else 4
            v |= int(idx[n, i]) << pos
            pos += bits
        out += v.to_bytes(16, 'little')
    return bytes(out)


# ---- mips and DDS ---------------------------------------------------------------------------------------------------

def _halve(a, axis):
    """Halve an axis by averaging pairs (to n // 2, as DDS mips do); an odd length's last pixel joins the last pair, so
    no edge is dropped."""
    n = a.shape[axis]
    if n == 1:
        return a
    a = np.moveaxis(a, axis, 0)
    m = n // 2
    s = (a[0:2 * m:2] + a[1:2 * m:2]) / 2
    if n % 2:
        s[-1] = (a[n - 3] + a[n - 2] + a[n - 1]) / 3
    return np.moveaxis(s, 0, axis)


def mip_chain(rgba):
    """(h, w, 4) uint8 -> list of images down to 1x1, box-filtered in premultiplied alpha."""
    out = [rgba]
    while out[-1].shape[0] > 1 or out[-1].shape[1] > 1:
        a = out[-1].astype(np.float64)
        prem = a.copy()
        prem[..., :3] *= a[..., 3:4] / 255.0
        s = _halve(_halve(prem, 0), 1)
        alpha = s[..., 3:4]
        s[..., :3] = np.where(alpha > 0, s[..., :3] * 255.0 / np.maximum(alpha, 1e-9), 0)
        out.append(np.clip(np.rint(s), 0, 255).astype(np.uint8))
    return out


def dds_bc7(images):
    """Mips (largest first) -> DDS bytes (DX10 header, DXGI_FORMAT_BC7_UNORM)."""
    h, w = images[0].shape[:2]
    data = [encode_bc7(m) for m in images]
    hd = bytearray(148)
    hd[:4] = b'DDS '
    # size, flags (caps, height, width, pixel format, mip count, linear size), height, width, linear size, depth, mips
    struct.pack_into('<7I', hd, 4, 124, 0x000A1007, h, w, len(data[0]), 0, len(data))
    struct.pack_into('<2I4s', hd, 76, 32, 4, b'DX10')                 # pixel format: FOURCC 'DX10'
    struct.pack_into('<I', hd, 108, 0x401008)                          # caps: complex, texture, mipmap
    struct.pack_into('<5I', hd, 128, 98, 3, 0, 1, 0)                   # BC7_UNORM, 2D, array size 1
    return bytes(hd) + b''.join(data)


# ---- the two pictures -----------------------------------------------------------------------------------------------

def _lum(rgb):
    return rgb @ np.array([0.2126, 0.7152, 0.0722])


def grade_banner(rgb):
    """(136, 624, 3) float 0..255 -> graded the way the game's banners are."""
    l = _lum(rgb)
    m, s = l.mean(), max(l.std(), 1e-6)
    tm = float(np.clip(m, *LUM_MEAN))
    ts = float(np.clip(s, *LUM_STD))
    nl = (l - m) * (ts / s) + tm
    # Each pixel reaches its new luminance by scaling its color, at most GAIN_MAX times; the rest is added as gray, so
    # the noise of near-black pixels doesn't turn into bright colored specks.
    scale = np.clip(nl / np.maximum(l, 1e-6), 0, GAIN_MAX)
    rgb = np.clip(rgb * scale[..., None] + (nl - l * scale)[..., None], 0, 255)
    mx, mn = rgb.max(-1), rgb.min(-1)
    sat = np.where(mx > 0, (mx - mn) / np.maximum(mx, 1), 0).mean()
    target = float(np.clip(sat, *SAT_MEAN))
    if sat > 1e-6 and abs(target - sat) > 1e-6:
        l = _lum(rgb)[..., None]
        rgb = np.clip(l + (rgb - l) * (target / sat), 0, 255)
    rows = 1 - BOTTOM_DARKEN * np.linspace(0, 1, rgb.shape[0])[:, None, None]
    return rgb * rows


def banner(img, crop=None, y=0.5, grade=True):
    img = img.convert('RGB')
    W, H = img.size
    if crop:
        x0, y0, cw, ch = crop
    else:
        cw, ch = W, max(1, round(W * BANNER[1] / BANNER[0]))
        if ch > H:
            ch, cw = H, max(1, round(H * BANNER[0] / BANNER[1]))
        x0 = (W - cw) // 2
        y0 = int(round(np.clip(y * H - ch / 2, 0, H - ch)))
    strip = img.crop((x0, y0, x0 + cw, y0 + ch)).resize(BANNER, Image.LANCZOS)
    rgb = np.asarray(strip, np.float64)
    if grade:
        rgb = grade_banner(rgb)
    a = np.full(rgb.shape[:2], 255.0)
    a[:, :EDGE] = a[:, -EDGE:] = 0
    a[:, EDGE] = a[:, -EDGE - 1] = 128
    return np.dstack([np.clip(np.rint(rgb), 0, 255), a]).astype(np.uint8)


def icon(img):
    img = img.convert('RGBA')
    k = min(ICON[0] / img.width, ICON[1] / img.height)          # shrunk or enlarged to touch the cell's sides
    size = (max(1, min(ICON[0], round(img.width * k))), max(1, min(ICON[1], round(img.height * k))))
    if size != img.size:
        img = img.resize(size, Image.LANCZOS)
    out = Image.new('RGBA', ICON, (0, 0, 0, 0))
    # pasted as it is: the picture as its own mask would blend it into the transparent black (alpha squared)
    out.paste(img, ((ICON[0] - img.width) // 2, (ICON[1] - img.height) // 2))
    return np.asarray(out, np.uint8)


def load(path):
    """A picture as the author sees it: turned by its EXIF orientation (camera photos), and 16-bit or float grays
    brought to 8 bits (Pillow's own conversion would clip them to white)."""
    with Image.open(path) as im:
        im.load()
        img = ImageOps.exif_transpose(im)
    if img.mode in ('I;16', 'I;16L', 'I;16B', 'I;16N', 'I', 'F'):
        a = np.asarray(img, np.float64)
        if img.mode.startswith('I;16'):
            top = 65535.0
        else:
            # 'I' and 'F' carry no bit depth: 16-bit grays (as older Pillow opens them) when anything is above 255, else
            # 8-bit ones, and a float picture in 0..1 when nothing is above 1. A 32-bit picture is cut at 65535.
            top = 1.0 if img.mode == 'F' and a.max() <= 1.0 else 255.0 if a.max() <= 255 else 65535.0
        img = Image.fromarray(np.clip(np.rint(a * 255.0 / top), 0, 255).astype(np.uint8), 'L')
    return img


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('kind', choices=['icon', 'banner'])
    ap.add_argument('input')
    ap.add_argument('output')
    ap.add_argument('--crop', help='X,Y,W,H in the input picture, turned upright by its EXIF orientation (banner)')
    ap.add_argument('--y', type=float, default=0.5, help="the strip's center height, 0 top .. 1 bottom (banner)")
    ap.add_argument('--no-grade', action='store_true', help='crop and scale only (banner)')
    ap.add_argument('--png', help='also write the picture (before encoding) as PNG here, to look at')
    a = ap.parse_args(argv)
    try:
        src = load(a.input)
    except (OSError, UnidentifiedImageError, Image.DecompressionBombError) as e:
        ap.error(f'{a.input}: not a picture this tool can read ({e})')
    for out in [a.output] + ([a.png] if a.png else []):
        out_dir = Path(out).resolve().parent
        if not out_dir.is_dir():
            ap.error(f'{out}: the folder {out_dir} does not exist')
    if a.kind == 'icon':
        rgba = icon(src)
    else:
        crop = None
        if a.crop:
            try:
                crop = tuple(int(v) for v in a.crop.split(','))
            except ValueError:
                crop = ()
            if len(crop) != 4 or crop[2] < 1 or crop[3] < 1 or min(crop[:2]) < 0 or \
                    crop[0] + crop[2] > src.width or crop[1] + crop[3] > src.height:
                ap.error(f'--crop {a.crop}: give X,Y,W,H inside the {src.width}x{src.height} picture')
            if abs(crop[2] * BANNER[1] / (crop[3] * BANNER[0]) - 1) > 0.02:
                print(f'note: --crop {crop[2]}x{crop[3]} is not the banner\'s shape ({BANNER[0]}x{BANNER[1]}): '
                      f'it is stretched to fit (a height of {round(crop[2] * BANNER[1] / BANNER[0])} keeps it)',
                      file=sys.stderr)
        if not 0 <= a.y <= 1:
            ap.error(f'--y {a.y}: give a height from 0 (top) to 1 (bottom)')
        rgba = banner(src, crop, a.y, not a.no_grade)
    if a.png:
        try:
            Image.fromarray(rgba, 'RGBA').save(a.png)
        except (OSError, ValueError) as e:
            ap.error(f'--png {a.png}: could not write it ({e})')
    mips = mip_chain(rgba)
    data = dds_bc7(mips)
    try:
        with open(a.output, 'wb') as f:
            f.write(data)
    except OSError as e:
        ap.error(f'{a.output}: could not write it ({e})')
    msg = f'{a.output}: {rgba.shape[1]}x{rgba.shape[0]} BC7, {len(mips)} mips'
    enc = getattr(sys.stdout, 'encoding', None) or 'utf-8'
    print(msg.encode(enc, 'replace').decode(enc))    # a name the console can't show doesn't fail the run
    return 0


if __name__ == '__main__':
    sys.exit(main())
