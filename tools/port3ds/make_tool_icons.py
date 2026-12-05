#!/usr/bin/env python3
"""Generate the icon (48x48) and banner (256x128) PNGs of each non-game CIA.

    python3 tools/port3ds/make_tool_icons.py          (from anywhere in the repository)

Each CIA target gets its own pair next to its CMakeLists.txt: icon.png is a
solid colour with two large letters, banner.png the same colour with the
tool's title text. The HOME Menu shows the icon in the list and the banner
when the CIA is selected, so the colour and the title tell the tools apart.
The outputs are checked in; the CMake build only reads them. Needs PIL (Pillow).
The banner sound is not made here: the CIA keeps the shared banner.wav.
"""

from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

REPO = Path(__file__).resolve().parents[2]

FONT_FILES = [
    "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf",
]

TEXT = (0xFF, 0xFF, 0xFF)

# (target folder, icon letters, background colour, banner title). The folder
# holds the target's CMakeLists.txt; the PNGs are written there.
TOOLS = [
    ("libs/ctr-devkit/core3test", "C3", (0x1B, 0x5E, 0x20), "ctr-devkit core3test"),
    ("libs/ctr-devkit/qtmbench", "QB", (0x0D, 0x47, 0xA1), "ctr-devkit qtmbench"),
    ("libs/ctr-devkit/examples/crash", "CR", (0xB7, 0x1C, 0x1C), "ctr-devkit crash"),
    ("libs/ctr-devkit/examples/devupdate", "DU", (0x4A, 0x14, 0x8C), "ctr-devkit devupdate"),
    ("libs/ctr-devkit/supervisor", "SV", (0xE6, 0x51, 0x00), "ctr-devkit supervisor"),
    ("port3ds/probe", "PR", (0x00, 0x60, 0x64), "TTYD 3DS probe"),
]


def font(size):
    for path in FONT_FILES:
        if Path(path).exists():
            return ImageFont.truetype(path, size)
    return ImageFont.load_default(size=size)  # Pillow >= 10.1 (FreeType build)


def fit_font(lines, max_w, max_h, start):
    """The largest font size from start down at which every line fits the box."""
    probe = ImageDraw.Draw(Image.new("RGB", (1, 1)))
    for size in range(start, 5, -1):
        f = font(size)
        widths = [probe.textbbox((0, 0), line, font=f) for line in lines]
        w = max(b[2] - b[0] for b in widths)
        h = sum(b[3] - b[1] for b in widths) + (len(lines) - 1) * size // 6
        if w <= max_w and h <= max_h:
            return f
    return font(6)


def draw_centred(draw, lines, f, box_w, box_h, y0=0):
    """Draw lines centred in a box of box_w x box_h starting at y0."""
    probe = draw
    boxes = [probe.textbbox((0, 0), line, font=f) for line in lines]
    gap = max(2, f.size // 6)
    total = sum(b[3] - b[1] for b in boxes) + gap * (len(lines) - 1)
    y = y0 + (box_h - total) // 2
    for line, b in zip(lines, boxes):
        w = b[2] - b[0]
        x = (box_w - w) // 2 - b[0]
        draw.text((x, y - b[1]), line, font=f, fill=TEXT)
        y += (b[3] - b[1]) + gap


def icon(letters, colour):
    img = Image.new("RGB", (48, 48), colour)
    draw = ImageDraw.Draw(img)
    f = fit_font([letters], 42, 40, 40)
    draw_centred(draw, [letters], f, 48, 48)
    return img


def split_title(title):
    """One line if it fits, else two lines split at the space nearest the middle."""
    words = title.split()
    if len(words) < 2:
        return [title]
    best = min(range(1, len(words)), key=lambda i: abs(len(" ".join(words[:i])) - len(title) / 2))
    return [" ".join(words[:best]), " ".join(words[best:])]


def banner(title, colour):
    img = Image.new("RGB", (256, 128), colour)
    draw = ImageDraw.Draw(img)
    lines = split_title(title)
    f = fit_font(lines, 236, 116, 64)
    draw_centred(draw, lines, f, 256, 128)
    return img


def main():
    for folder, letters, colour, title in TOOLS:
        out = REPO / folder
        if not out.is_dir():
            raise SystemExit(f"make_tool_icons: no folder {out}")
        icon(letters, colour).save(out / "icon.png", optimize=True)
        banner(title, colour).save(out / "banner.png", optimize=True)
        print(f"wrote {folder}/icon.png and {folder}/banner.png ({letters}, {title})")


if __name__ == "__main__":
    main()
