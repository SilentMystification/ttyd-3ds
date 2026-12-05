#!/usr/bin/env python3
"""LOCAL-ONLY: build the CIA/3dsx icon and banner from the owner's own disc image.

    make_disc_art.py --out-dir DIR [--src DISC_OR_DIR] [--version G8ME01] [--dev] [--dump DIR2]

Reads two textures from the disc (US file system, plain .iso):
  - the icon: the Mario medallion of the chapter card, e/us/effect_sys.tpl image 0
  - the banner: the title screen logo (English), mariost.tpl image 21
and writes DIR/icon.png (48x48) and DIR/banner.png (256x128). With --dev both get the DEV band of
make_placeholder_art.py. Standard library only.

This is for a private build. The output goes to the build directory only and must never be committed or
shipped (standing rule: release and shared CIA/3dsx hold no game assets). CMake option TTYD_DISC_ART.

--dump DIR2 writes every image of the TPL files named by --dump-files as PNG, to find an image index.
"""

import argparse
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import discfind  # noqa: E402
import make_placeholder_art as art  # noqa: E402

# Image indices in mariost.tpl (US). See docs/PORT_3DS_TESTING.md, "Local disc art".
ICON_TPL = "e/us/effect_sys.tpl"
ICON_IMAGE = 0    # the chapter card coins: 0 Mario, 1 Peach, 2 Bowser, 3 crest
LOGO_TPL = "mariost.tpl"
LOGO_IMAGE = 21   # seq_title.c disp2: tbl[language] = {21, 21, 22, 23, 24, 25}; English is 21 (400x216)
LOGO_BG = (0x1A, 0x2A, 0x6A)


# ------------------------------------------------------------------ disc ----

class Disc:
    def __init__(self, path):
        self.f = open(path, "rb")
        self.f.seek(0x424)
        fst, size = struct.unpack(">II", self.f.read(8))
        self.f.seek(fst)
        d = self.f.read(size)
        n = struct.unpack_from(">I", d, 8)[0]
        names = d[n * 12:]
        self.files = {}

        def nm(o):
            return names[o:names.index(b"\0", o)].decode("latin-1")

        def walk(i, end, pre):
            while i < end:
                no = struct.unpack_from(">I", d, i * 12)[0] & 0xFFFFFF
                a, b = struct.unpack_from(">II", d, i * 12 + 4)
                if d[i * 12]:
                    walk(i + 1, b, pre + nm(no) + "/")
                    i = b
                else:
                    self.files[pre + nm(no)] = (a, b)
                    i += 1

        walk(1, n, "")

    def read(self, name):
        if name not in self.files:
            raise SystemExit(f"make_disc_art: {name} is not on the disc")
        off, size = self.files[name]
        self.f.seek(off)
        return self.f.read(size)


# ------------------------------------------------------------- TPL decode ----

def rgb565(v):
    return ((v >> 11 & 31) * 255 // 31, (v >> 5 & 63) * 255 // 63, (v & 31) * 255 // 31, 255)


def rgb5a3(v):
    if v & 0x8000:
        return ((v >> 10 & 31) * 255 // 31, (v >> 5 & 31) * 255 // 31, (v & 31) * 255 // 31, 255)
    return ((v >> 8 & 15) * 17, (v >> 4 & 15) * 17, (v & 15) * 17, (v >> 12 & 7) * 255 // 7)


def ia8(v):
    return (v & 255, v & 255, v & 255, v >> 8)


PAL = {0: ia8, 1: rgb565, 2: rgb5a3}
# format: (block width, block height)
BLOCK = {0: (8, 8), 1: (8, 4), 2: (8, 4), 3: (4, 4), 4: (4, 4), 5: (4, 4), 6: (4, 4), 8: (8, 8), 9: (8, 4),
         10: (4, 4), 14: (8, 8)}


def decode(b, w, h, fmt, pal):
    """RGBA rows of a GX texture."""
    if fmt not in BLOCK:
        raise SystemExit(f"make_disc_art: texture format {fmt} is not handled")
    bw, bh = BLOCK[fmt]
    img = [[(0, 0, 0, 0)] * w for _ in range(h)]
    pos = 0

    def put(x, y, px):
        if x < w and y < h:
            img[y][x] = px

    for by in range(0, h, bh):
        for bx in range(0, w, bw):
            if fmt == 6:  # RGBA32: 32 bytes AR, 32 bytes GB
                for i in range(16):
                    a, r = b[pos + 2 * i], b[pos + 2 * i + 1]
                    g, bl = b[pos + 32 + 2 * i], b[pos + 33 + 2 * i]
                    put(bx + i % 4, by + i // 4, (r, g, bl, a))
                pos += 64
            elif fmt == 14:  # CMPR: 2x2 sub-blocks of 4x4
                for sub in range(4):
                    c0, c1, bits = struct.unpack_from(">HHI", b, pos)
                    pos += 8
                    p0, p1 = rgb565(c0), rgb565(c1)
                    if c0 > c1:
                        cols = [p0, p1,
                                tuple((2 * p0[k] + p1[k]) // 3 for k in range(3)) + (255,),
                                tuple((p0[k] + 2 * p1[k]) // 3 for k in range(3)) + (255,)]
                    else:
                        cols = [p0, p1, tuple((p0[k] + p1[k]) // 2 for k in range(3)) + (255,), (0, 0, 0, 0)]
                    ox, oy = bx + (sub & 1) * 4, by + (sub >> 1) * 4
                    for i in range(16):
                        put(ox + i % 4, oy + i // 4, cols[bits >> (30 - 2 * i) & 3])
            else:
                for y in range(bh):
                    for x in range(bw):
                        if fmt == 0:   # I4
                            v = b[pos + (y * bw + x) // 2]
                            v = (v >> 4 if x % 2 == 0 else v & 15) * 17
                            px = (v, v, v, v)
                        elif fmt == 1:  # I8
                            v = b[pos + y * bw + x]
                            px = (v, v, v, v)
                        elif fmt == 2:  # IA4
                            v = b[pos + y * bw + x]
                            i = (v & 15) * 17
                            px = (i, i, i, (v >> 4) * 17)
                        elif fmt == 3:  # IA8
                            px = ia8(struct.unpack_from(">H", b, pos + 2 * (y * bw + x))[0])
                            px = (px[0], px[1], px[2], px[3])
                        elif fmt == 4:
                            px = rgb565(struct.unpack_from(">H", b, pos + 2 * (y * bw + x))[0])
                        elif fmt == 5:
                            px = rgb5a3(struct.unpack_from(">H", b, pos + 2 * (y * bw + x))[0])
                        elif fmt == 8:  # CI4
                            v = b[pos + (y * bw + x) // 2]
                            px = pal[v >> 4 if x % 2 == 0 else v & 15]
                        elif fmt == 9:  # CI8
                            px = pal[b[pos + y * bw + x]]
                        else:  # CI14X2
                            px = pal[struct.unpack_from(">H", b, pos + 2 * (y * bw + x))[0] & 0x3FFF]
                        put(bx + x, by + y, px)
                pos += {0: 32, 1: 32, 2: 32, 3: 32, 4: 32, 5: 32, 8: 32, 9: 32, 10: 32}[fmt]
    return img


def tpl_images(b):
    """[(width, height, format)] and a function index -> RGBA rows."""
    magic, n, desc = struct.unpack_from(">III", b, 0)
    if magic != 0x0020AF30:
        raise SystemExit("make_disc_art: not a TPL file")
    heads = []
    for i in range(n):
        th, ch = struct.unpack_from(">II", b, desc + 8 * i)
        h, w, fmt, off = struct.unpack_from(">HHII", b, th)
        heads.append((w, h, fmt, off, ch))

    def get(i):
        w, h, fmt, off, ch = heads[i]
        pal = None
        if ch:
            cnt, _u, _p, pfmt, poff = struct.unpack_from(">HBBII", b, ch)
            pal = [PAL[pfmt](struct.unpack_from(">H", b, poff + 2 * k)[0]) for k in range(cnt)]
        return decode(b[off:], w, h, fmt, pal)

    return [(w, h, fmt) for w, h, fmt, _o, _c in heads], get


# ------------------------------------------------------------------ image ----

def resize(img, tw, th):
    """Bilinear-ish area resize of RGBA rows (premultiplied, so transparent edges do not bleed)."""
    sh, sw = len(img), len(img[0])
    out = []
    for y in range(th):
        y0, y1 = y * sh / th, (y + 1) * sh / th
        row = []
        for x in range(tw):
            x0, x1 = x * sw / tw, (x + 1) * sw / tw
            acc = [0.0, 0.0, 0.0, 0.0]
            wsum = 0.0
            iy = int(y0)
            while iy < y1 and iy < sh:
                wy = min(y1, iy + 1) - max(y0, iy)
                ix = int(x0)
                while ix < x1 and ix < sw:
                    wx = min(x1, ix + 1) - max(x0, ix)
                    r, g, b, a = img[iy][ix]
                    wt = wx * wy
                    acc[0] += r * a * wt
                    acc[1] += g * a * wt
                    acc[2] += b * a * wt
                    acc[3] += a * wt
                    wsum += wt
                    ix += 1
                iy += 1
            a = acc[3]
            if a <= 0:
                row.append((0, 0, 0, 0))
            else:
                row.append((int(acc[0] / a + .5), int(acc[1] / a + .5), int(acc[2] / a + .5), int(a / wsum + .5)))
        out.append(row)
    return out


def crop_alpha(img):
    ys = [y for y, r in enumerate(img) if any(p[3] > 8 for p in r)]
    xs = [x for x in range(len(img[0])) if any(r[x][3] > 8 for r in img)]
    if not ys or not xs:
        return img
    return [r[xs[0]:xs[-1] + 1] for r in img[ys[0]:ys[-1] + 1]]


def fit(img, tw, th):
    """Scale to fit inside tw x th keeping the aspect, centred on a transparent canvas."""
    sh, sw = len(img), len(img[0])
    s = min(tw / sw, th / sh)
    nw, nh = max(1, round(sw * s)), max(1, round(sh * s))
    small = resize(img, nw, nh)
    canvas = [[(0, 0, 0, 0)] * tw for _ in range(th)]
    ox, oy = (tw - nw) // 2, (th - nh) // 2
    for y in range(nh):
        canvas[oy + y][ox:ox + nw] = small[y]
    return canvas


def over(canvas, img, ox, oy):
    for y, row in enumerate(img):
        for x, (r, g, b, a) in enumerate(row):
            if a == 0:
                continue
            c = canvas[oy + y][ox + x]
            canvas[oy + y][ox + x] = tuple((p * a + q * (255 - a)) // 255 for p, q in zip((r, g, b, 255), c + (255,)))[:4]


def write_rgba_png(path, img):
    """RGBA PNG (the icon keeps its transparency)."""
    import zlib
    h, w = len(img), len(img[0])
    raw = b"".join(b"\x00" + bytes(c for px in row for c in px) for row in img)

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def flat(img):
    return [[p[:3] for p in row] for row in img]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out-dir", type=Path)
    ap.add_argument("--src", type=Path, help="disc image or a directory holding it (default: iso/ of the repo)")
    ap.add_argument("--version", default="G8ME01")
    ap.add_argument("--dev", action="store_true", help="paint the DEV band (files icon.png, banner.png)")
    ap.add_argument("--both", action="store_true", help="write icon.png, banner.png and icon_dev.png, banner_dev.png")
    ap.add_argument("--check", action="store_true", help="only check that the disc and its files are there")
    ap.add_argument("--dump", type=Path, help="write every image of --dump-files as PNG here and exit")
    ap.add_argument("--dump-files", nargs="*", default=["mariost.tpl"])
    args = ap.parse_args()

    src = args.src
    if src is None or src.is_dir():
        src = discfind.find(args.version, [src] if src else None)
    if src is None or not Path(src).is_file():
        sys.exit(f"make_disc_art: no {args.version} disc image found (set TTYD_DISC_ART_SRC to the .iso or its directory)")
    disc = Disc(src)

    if args.check:
        for name in (ICON_TPL, LOGO_TPL):
            disc.read(name)
        print(src)
        return
    if args.dump:
        args.dump.mkdir(parents=True, exist_ok=True)
        for name in args.dump_files:
            infos, get = tpl_images(disc.read(name))
            for i, (w, h, fmt) in enumerate(infos):
                try:
                    write_rgba_png(args.dump / f"{Path(name).stem}_{i:03d}_{w}x{h}_f{fmt}.png", get(i))
                except SystemExit as e:
                    print(f"{name}[{i}] {w}x{h} f{fmt}: {e}")
        return

    if args.out_dir is None:
        ap.error("--out-dir is required")
    args.out_dir.mkdir(parents=True, exist_ok=True)

    _, get = tpl_images(disc.read(ICON_TPL))
    # 40 of 48 px (5/6, a 4 px margin each side): the circle keyline of the Material Design icon grid (20 of 24).
    medal = fit(crop_alpha(get(ICON_IMAGE)), 40, 40)
    _, get = tpl_images(disc.read(LOGO_TPL))
    logo = crop_alpha(get(LOGO_IMAGE))
    # Without --dev: icon.png, banner.png. With --dev: icon_dev.png, banner_dev.png (DEV band). --both: all four.
    for dev in ((False, True) if args.both else (args.dev,)):
        suffix = "_dev" if dev and args.both else ""
        icon, banner = compose(medal, logo, dev)
        write_rgba_png(args.out_dir / f"banner{suffix}.png", banner)
        write_rgba_png(args.out_dir / f"icon{suffix}.png", icon)
    print(f"make_disc_art: {src.name} -> {args.out_dir}")


def compose(medal, logo, dev):
    """The 48x48 RGBA icon (opaque) and the 256x128 RGBA banner rows (transparent around the logo).

    Owner 2026-12-06: the banner has no background rectangle (bannertool keeps PNG alpha, RGBA4444 texture); the
    DEV band stays on the banner of dev CIAs; the icon never has the DEV band."""
    banner = [[(0, 0, 0, 0)] * 256 for _ in range(128)]
    top = 30 if dev else 4  # leave the DEV band's rows free
    s = min(244 / len(logo[0]), (124 - top) / len(logo))
    nw, nh = max(1, round(len(logo[0]) * s)), max(1, round(len(logo) * s))
    ox, oy = (256 - nw) // 2, top + (124 - top - nh) // 2
    for y, row in enumerate(resize(logo, nw, nh)):  # transparent canvas: copy, do not blend with black
        banner[oy + y][ox:ox + nw] = row
    if dev:
        before = flat(banner)
        rgb = [r[:] for r in before]
        art.dev_band(rgb, 256, 128)
        for y in range(128):  # the band is opaque
            for x in range(256):
                if rgb[y][x] != before[y][x]:
                    banner[y][x] = rgb[y][x] + (255,)
    # The SMDH icon is RGB565 (no alpha): put the medallion on the logo's deep blue, the complement of its gold,
    # so the corners are not black (owner 2026-12-06).
    icon = [[LOGO_BG + (255,)] * 48 for _ in range(48)]
    over(icon, medal, (48 - len(medal[0])) // 2, (48 - len(medal)) // 2)
    return icon, banner


if __name__ == "__main__":
    main()
