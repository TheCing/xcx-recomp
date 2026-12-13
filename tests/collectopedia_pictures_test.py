"""tools/collectopedia_pictures.py: its BC7 encoder round-trips through its own mode 6 decoder with little loss and
Pillow's decoder reads the same pixels, the DDS files have a DX10 BC7 header and every mip, and banners get the game's
banner size, edges and grading ranges. Pictures are made in the test (no game data).

    python tests/collectopedia_pictures_test.py        (needs numpy and Pillow: tools/requirements.txt)
"""
import contextlib
import io
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))

try:
    import numpy as np
    from PIL import Image
    import collectopedia_pictures as cp
except ImportError:   # pragma: no cover
    np = None


def decode_bc7_mode6(blocks, w, h):
    """BC7 mode 6 blocks (as encode_bc7 writes them) -> (h, w, 4) uint8."""
    bw, bh = (w + 3) // 4, (h + 3) // 4
    img = np.zeros((bh * 4, bw * 4, 4), np.uint8)
    for n in range(bw * bh):
        v = int.from_bytes(blocks[n * 16:n * 16 + 16], 'little')
        assert v & 0x7f == 0x40, 'not mode 6'
        pos, e = 7, np.zeros((2, 4), np.int32)
        for ch in range(4):
            for k in range(2):
                e[k, ch] = (v >> pos) & 0x7f
                pos += 7
        p = [(v >> pos) & 1, (v >> (pos + 1)) & 1]
        pos += 2
        e = e * 2 + np.array(p)[:, None]
        pal = cp._palette(e[0:1], e[1:2])[0]
        for i in range(16):
            bits = 3 if i == 0 else 4
            k = (v >> pos) & ((1 << bits) - 1)
            pos += bits
            img[(n // bw) * 4 + i // 4, (n % bw) * 4 + i % 4] = pal[k]
    return img[:h, :w]


def psnr(a, b):
    mse = ((a.astype(np.float64) - b) ** 2).mean()
    return 99.0 if mse == 0 else 10 * np.log10(255 ** 2 / mse)


def scene(w, h, seed=1):
    """A picture with gradients, edges and noise (sky, sea, cliffs)."""
    r = np.random.default_rng(seed)
    y, x = np.mgrid[0:h, 0:w].astype(np.float64)
    img = np.zeros((h, w, 4))
    img[..., 0] = 120 + 60 * np.sin(x / 37.0) + 30 * (y / h)
    img[..., 1] = 140 + 50 * np.cos(y / 11.0)
    img[..., 2] = 200 - 100 * (y / h) + 20 * ((x // 25) % 2)
    img[..., :3] += r.normal(0, 6, (h, w, 3))
    img[..., 3] = 255
    return np.clip(img, 0, 255).astype(np.uint8)


@unittest.skipUnless(np is not None, 'needs numpy and Pillow')
class PicturesTest(unittest.TestCase):
    def test_round_trip(self):
        img = scene(64, 32)
        img[0:4, 0:4] = [250, 10, 10, 255]          # a solid block
        img[4:8, 0:4, 3] = 0                        # a transparent block
        # Two mirror-image blocks, a white pixel first on black and a black one first on white: whichever way the
        # block's axis points, one of them has its first pixel at the far end and is written with the endpoints
        # swapped (the first index's top bit is not stored).
        img[8:12, 0:4], img[8, 0] = [0, 0, 0, 255], [255, 255, 255, 255]
        img[12:16, 0:4], img[12, 0] = [255, 255, 255, 255], [0, 0, 0, 255]
        blocks = cp.encode_bc7(img)
        self.assertEqual(len(blocks), 16 * 8 * 16)
        out = decode_bc7_mode6(blocks, 64, 32)
        self.assertGreater(psnr(out, img), 34.0)
        for y in (0, 8, 12):
            self.assertTrue((np.abs(out[y:y + 4, 0:4].astype(int) - img[y:y + 4, 0:4]) <= 2).all(), y)
        self.assertTrue((out[4:8, 0:4, 3] <= 2).all())
        for n in range(len(blocks) // 16):           # every block mode 6
            v = int.from_bytes(blocks[n * 16:n * 16 + 16], 'little')
            self.assertEqual(v & 0x7f, 0x40)

    def test_two_colors_of_equal_sum(self):
        # red and green (and red and blue): their only axis is orthogonal to (1, 1, 1, 1), a start that collapses them
        for a, b in (([255, 0, 0, 255], [0, 255, 0, 255]), ([255, 0, 0, 255], [0, 0, 255, 255])):
            img = np.zeros((4, 4, 4), np.uint8)
            img[0::2], img[1::2] = a, b
            out = decode_bc7_mode6(cp.encode_bc7(img), 4, 4)
            self.assertTrue((np.abs(out.astype(int) - img) <= 2).all(), (a, b, out[:2, 0].tolist()))

    def test_odd_size(self):
        img = scene(10, 6)
        out = decode_bc7_mode6(cp.encode_bc7(img), 10, 6)
        self.assertEqual(out.shape, (6, 10, 4))
        self.assertGreater(psnr(out, img), 30.0)

    def test_odd_mips_keep_their_edges(self):
        img = np.full((3, 39, 4), 255, np.uint8)
        img[:, -1, :3] = 0                          # a black last column, the one a plain pair average drops
        img[-1, :, :3] = 0                          # and a black last row
        mips = cp.mip_chain(img)
        self.assertEqual([m.shape[:2] for m in mips], [(3, 39), (1, 19), (1, 9), (1, 4), (1, 2), (1, 1)])
        self.assertLess(int(mips[1][0, -1, 0]), int(mips[1][0, 0, 0]))     # the last pixel is darker: it holds them
        self.assertTrue((mips[1][..., 3] == 255).all())

    def test_dds(self):
        mips = cp.mip_chain(scene(80, 80))
        self.assertEqual([m.shape[:2] for m in mips][-1], (1, 1))
        self.assertEqual(len(mips), 7)
        d = cp.dds_bc7(mips)
        self.assertEqual(d[:4], b'DDS ')
        h, w, mipcount = struct.unpack_from('<I', d, 12)[0], struct.unpack_from('<I', d, 16)[0], \
            struct.unpack_from('<I', d, 28)[0]
        self.assertEqual((w, h, mipcount), (80, 80, 7))
        self.assertEqual(d[84:88], b'DX10')
        self.assertEqual(struct.unpack_from('<I', d, 128)[0], 98)
        size = 148 + sum(((max(1, 80 >> k) + 3) // 4) ** 2 * 16 for k in range(7))
        self.assertEqual(len(d), size)

    def test_pillow_decodes_the_same(self):
        """Pillow's own BC7 decoder (an independent one) reads the DDS file to the same pixels."""
        img = scene(84, 36, 5)
        img[:, :12, 3] = np.linspace(0, 255, 36)[:, None]     # soft alpha
        d = cp.dds_bc7(cp.mip_chain(img))
        with Image.open(io.BytesIO(d)) as im:
            self.assertEqual(im.size, (84, 36))
            theirs = np.asarray(im.convert('RGBA'))
        self.assertTrue((theirs == decode_bc7_mode6(d[148:], 84, 36)).all())

    def test_banner(self):
        src = Image.fromarray(scene(1920, 1080, 2)[..., :3], 'RGB')
        b = cp.banner(src, y=0.4)
        self.assertEqual(b.shape, (136, 624, 4))
        self.assertTrue((b[:, :cp.EDGE, 3] == 0).all() and (b[:, -cp.EDGE:, 3] == 0).all())
        self.assertTrue((b[:, cp.EDGE + 1:-cp.EDGE - 1, 3] == 255).all())
        lum = cp._lum(b[..., :3].astype(np.float64))[:, cp.EDGE + 1:-cp.EDGE - 1]
        self.assertGreaterEqual(lum.mean(), cp.LUM_MEAN[0] * (1 - cp.BOTTOM_DARKEN) - 2)
        self.assertLessEqual(lum.mean(), cp.LUM_MEAN[1] + 2)
        flat = cp.banner(Image.fromarray(np.full((720, 1280, 3), 120, np.uint8), 'RGB'))
        fl = cp._lum(flat[..., :3].astype(np.float64))[:, 10:-10]
        self.assertLess(fl[-4:].mean(), fl[:4].mean() * (1 - cp.BOTTOM_DARKEN / 2))   # darker toward the bottom
        dark = Image.fromarray(np.full((720, 1280, 3), 20, np.uint8), 'RGB')
        self.assertGreater(cp._lum(cp.banner(dark)[..., :3].astype(np.float64)).mean(), cp.LUM_MEAN[0] - 10)
        plain = cp.banner(src, crop=(0, 0, 1920, 418), grade=False)
        self.assertEqual(plain.shape, (136, 624, 4))
        # a near-black, noisy screenshot is brightened without its noise becoming bright colored specks
        noise = np.random.default_rng(6).integers(0, 4, (720, 1280, 3)).astype(np.uint8)
        nb = cp.banner(Image.fromarray(noise, 'RGB'))[:, cp.EDGE + 1:-cp.EDGE - 1, :3].astype(int)
        self.assertGreater(cp._lum(nb.astype(np.float64)).mean(), cp.LUM_MEAN[0] - 10)
        self.assertLess((nb.max(-1) - nb.min(-1)).max(), 80)   # 174 with no cap on the gain

    def test_icon_and_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            tall = Path(tmp) / 'tall.png'
            Image.fromarray(scene(40, 100, 3), 'RGBA').save(tall)
            out = Path(tmp) / 'i.dds'
            self.assertEqual(cp.main(['icon', str(tall), str(out)]), 0)
            d = out.read_bytes()
            self.assertEqual((struct.unpack_from('<I', d, 16)[0], struct.unpack_from('<I', d, 12)[0]), (80, 80))
            with Image.open(tall) as im:
                ic = cp.icon(im)
            self.assertEqual(ic[:, 0, 3].max(), 0)      # centered on transparency
            self.assertEqual(ic[40, 40, 3], 255)
            soft = np.zeros((80, 80, 4), np.uint8)
            soft[..., :3], soft[..., 3] = (200, 150, 100), 128    # a soft edge keeps its alpha and color
            self.assertEqual(list(cp.icon(Image.fromarray(soft, 'RGBA'))[40, 40]), [200, 150, 100, 128])
            small = cp.icon(Image.fromarray(scene(20, 40, 7), 'RGBA'))    # enlarged to the cell's height
            self.assertTrue((small[:, 40, 3] == 255).all())
            self.assertEqual(small[:, :19, 3].max(), 0)
            wide = Path(tmp) / 'wide.png'
            Image.fromarray(scene(1280, 720, 4)[..., :3], 'RGB').save(wide)
            b = Path(tmp) / 'b.dds'
            self.assertEqual(cp.main(['banner', str(wide), str(b), '--crop', '0,100,1280,279']), 0)
            d = b.read_bytes()
            self.assertEqual((struct.unpack_from('<I', d, 16)[0], struct.unpack_from('<I', d, 12)[0],
                              struct.unpack_from('<I', d, 28)[0]), (624, 136, 10))
            err = io.StringIO()
            with contextlib.redirect_stderr(err):                       # another shape: stretched, with a note
                self.assertEqual(cp.main(['banner', str(wide), str(b), '--crop', '0,0,1280,400']), 0)
            self.assertIn('stretched', err.getvalue())
            for bad in (['--crop', '0,0,1281,279'], ['--crop', '-1,0,100,30'], ['--crop', '0,0,0,30'],
                        ['--crop', '1,2,3'], ['--crop', 'a,b,c,d'], ['--y', '1.5']):
                with self.assertRaises(SystemExit, msg=bad), contextlib.redirect_stderr(io.StringIO()):
                    cp.main(['banner', str(wide), str(b)] + bad)
            # inputs it can't read and a folder that isn't there: a message, not a traceback
            text = Path(tmp) / 'notes.png'
            text.write_text('not a picture')
            for args in (['icon', str(text), str(out)], ['icon', str(Path(tmp) / 'missing.png'), str(out)],
                         ['icon', str(tall), str(Path(tmp) / 'no-such-folder' / 'i.dds')],
                         ['icon', str(tall), str(out), '--png', str(Path(tmp) / 'no-such-folder' / 'i.png')],
                         ['icon', str(tall), str(out), '--png', str(Path(tmp) / 'i.notapicture')]):
                err = io.StringIO()
                with self.assertRaises(SystemExit, msg=args), contextlib.redirect_stderr(err):
                    cp.main(args)
                self.assertNotIn('Traceback', err.getvalue())

    def test_inputs_as_the_author_sees_them(self):
        with tempfile.TemporaryDirectory() as tmp:
            # a 16-bit gray PNG: its grays, not clipped to white
            g16 = Path(tmp) / 'g16.png'
            Image.fromarray(np.tile(np.linspace(0, 65535, 80).astype(np.uint16), (80, 1))).save(g16)
            ic = cp.icon(cp.load(g16))
            self.assertLess(abs(int(ic[40, 40, 0]) - 128), 8)
            self.assertLess(int(ic[40, 2, 0]), 16)
            dark = Path(tmp) / 'dark16.png'                 # a dark one: still 16-bit, not taken for 8-bit grays
            Image.fromarray(np.full((8, 8), 200, np.uint16)).save(dark)
            self.assertLessEqual(int(np.asarray(cp.load(dark)).max()), 1)
            # a camera photo stored sideways with an EXIF orientation: turned upright first
            photo = Path(tmp) / 'photo.jpg'
            exif = Image.Exif()
            exif[0x0112] = 6                            # shown turned 90 degrees clockwise
            Image.fromarray(scene(100, 50, 8)[..., :3], 'RGB').save(photo, exif=exif)
            self.assertEqual(cp.load(photo).size, (50, 100))
            self.assertEqual(cp.icon(cp.load(photo))[:, 0, 3].max(), 0)     # portrait: transparent at the sides
            # a picture smaller than the banner's shape still gives a banner of it
            dot = cp.banner(Image.fromarray(np.full((1, 1, 3), (20, 200, 40), np.uint8), 'RGB'), grade=False)
            self.assertEqual(list(dot[68, 300, :3]), [20, 200, 40])


if __name__ == '__main__':
    unittest.main()
