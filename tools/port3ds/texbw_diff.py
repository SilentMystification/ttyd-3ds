#!/usr/bin/env python3
"""Pixel difference of the `determ` shots of two configurations (build/determ-ab/<scene>/a and /b, made by
determ_ab.py): per shot the largest and mean absolute channel difference, and the share of pixels that changed
(any channel) and that changed by more than 16 in any channel.

    tools/port3ds/texbw_diff.py gor_01 pik_00 battle
"""
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from determ_ab import OUT, read_ppm  # noqa: E402


def main():
    for scene in sys.argv[1:]:
        a, b = OUT / scene / "a", OUT / scene / "b"
        for pa in sorted(a.glob("[0-9]*.ppm")):
            pb = b / pa.name
            if pa.name.count(".") != 1 or not pb.exists():
                continue
            x, y = read_ppm(pa).astype(np.int16), read_ppm(pb).astype(np.int16)
            d = np.abs(x - y)
            px = d.max(axis=2)
            print(f"{scene} {pa.name}: max {int(d.max())} mean {d.mean():.3f} changed {100.0 * (px > 0).mean():.2f}% "
                  f">16 {100.0 * (px > 16).mean():.2f}% >48 {100.0 * (px > 48).mean():.2f}%")


main()
