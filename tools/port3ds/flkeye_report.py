#!/usr/bin/env python3
"""Report of a console session run with switch flkeye=N (console_session/flkeye.json).

    tools/port3ds/flkeye_report.py <session folder> [--png-dir DIR]

Walks the folder for latest.log files (one per run), prints per run: the scene/config words found on the
'switches' line, the last 'flkeye: frames F, spikes S, cost X us/frame' line and every 'flkeye: spike frame' line.
The PPM sets saved by the game (flkeye/sNN_fK_{0,1,2}.ppm: frames k-1, k, k+1, upright 200x120) next to a log
are converted to one PNG strip each (the three frames side by side, the spike frame in the middle) in
DIR (default: <run folder>/flkeye_png). No third-party modules.
"""
import argparse
import re
import struct
import sys
import zlib
from pathlib import Path

STATUS = re.compile(r"flkeye: frames (\d+), spikes (\d+), cost (\d+) us/frame(?: \((?:copy and wait|queue) (\d+), test (\d+)(?:; warm-up spikes (\d+))?\))?")
SPIKE = re.compile(r"flkeye: spike frame (\d+): (\d+) pixels, bbox ([\d,\-]+)")
SWITCHES = re.compile(r"(?:switches|command line|args)[:=]\s*(.*)", re.I)


def read_ppm(path):
    data = Path(path).read_bytes()
    m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", data)
    if not m:
        raise ValueError(f"{path}: not a P6 file")
    w, h = int(m.group(1)), int(m.group(2))
    return w, h, data[m.end():m.end() + w * h * 3]


def write_png(path, w, h, rgb):
    raw = b"".join(b"\0" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body) & 0xFFFFFFFF)

    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                           chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def strip(files, out):
    imgs = [read_ppm(f) for f in files]
    h = max(i[1] for i in imgs)
    gap = 6
    w = sum(i[0] for i in imgs) + gap * (len(imgs) - 1)
    canvas = bytearray(b"\x40\x40\x40" * (w * h))
    x0 = 0
    for iw, ih, px in imgs:
        for y in range(ih):
            canvas[(y * w + x0) * 3:(y * w + x0 + iw) * 3] = px[y * iw * 3:(y + 1) * iw * 3]
        x0 += iw + gap
    write_png(out, w, h, bytes(canvas))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("session", help="session folder (the one holding steps/ and fetched/)")
    ap.add_argument("--png-dir", help="where the PNG strips go (default: next to each run's flkeye folder)")
    args = ap.parse_args()
    root = Path(args.session)
    if not root.is_dir():
        sys.exit(f"{root}: not a folder")
    logs = sorted(root.rglob("latest.log"))
    if not logs:
        sys.exit(f"{root}: no latest.log found")
    total_runs = total_spikes = 0
    print(f"{'run':<60} {'frames':>7} {'spikes':>6} {'us/frame':>9}")
    for log in logs:
        text = log.read_text(errors="replace")
        status = STATUS.findall(text)
        spikes = SPIKE.findall(text)
        if not status and not spikes:
            continue
        total_runs += 1
        name = str(log.parent.relative_to(root))
        frames, nsp, cost = (status[-1][0], status[-1][1], status[-1][2]) if status else ("?", str(len(spikes)), "?")
        total_spikes += int(nsp)
        print(f"{name:<60} {frames:>7} {nsp:>6} {cost:>9}")
        m = SWITCHES.search(text)
        if m:
            print(f"    switches: {m.group(1).strip()[:160]}")
        if status and status[-1][3]:
            print(f"    last cost split: copy and wait {status[-1][3]} us, test {status[-1][4]} us per frame"
                  f"; {status[-1][5] or 0} spikes in the first 300 frames (map load, not counted)")
        for k, p, bbox in spikes:
            print(f"    spike frame {k}: {p} pixels, bbox {bbox}")
        fk = log.parent / "flkeye"
        sets = {}
        for f in sorted(fk.glob("s*_f*_?.ppm")) if fk.is_dir() else []:
            m = re.match(r"(s\d+_f\d+)_(\d)\.ppm$", f.name)
            if m:
                sets.setdefault(m.group(1), {})[int(m.group(2))] = f
        outdir = Path(args.png_dir) / name if args.png_dir else log.parent / "flkeye_png"
        for key, parts in sorted(sets.items()):
            if sorted(parts) != [0, 1, 2]:
                print(f"    {key}: incomplete set ({sorted(parts)})")
                continue
            outdir.mkdir(parents=True, exist_ok=True)
            out = outdir / f"{key}.png"
            strip([parts[0], parts[1], parts[2]], out)
            print(f"    {out}")
    print(f"{total_runs} runs with flkeye lines, {total_spikes} spike frames in total")


if __name__ == "__main__":
    main()
