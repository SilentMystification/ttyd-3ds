#!/usr/bin/env python3
"""Per-draw GPU state of one PICA command-list dump, grouped, and the same grouping for two dumps side by side.

    tools/port3ds/gpu_draw_state.py sp.bin [d.bin] [--names SP D] [--list N]

The dumps are the .bin files of plat/gpudump.c (switch gpudump=N; the file name carries the path: dump_sp_*, dump_d_*).
For every draw trigger (DRAWARRAYS 0x22E, DRAWELEMENTS 0x22F) the shadow register file is read and cut into groups:

  vsh      vertex shader: entry point, bool uniforms (vsh/lit/texgen units), output count and output map, input count
  attr     attribute formats (ATTRIBBUFFERS_FORMAT), loader count, stride and extent of every buffer
  mem      where the vertex buffers, the index buffer and each texture live (VRAM / linear heap / other)
  tex      texture units on, format, size, levels, filter/wrap parameter
  prim     primitive type, index format, vertices per draw
  frag     early depth, depth/colour mask, alpha test, blend, logic op, stencil, face culling, scissor, viewport
  tev      number and content of the texture environment stages (used stages only)

Output: per group, the number of draws per distinct value (with the vertex count behind it), for each dump; with two dumps
also the draws whose group value differs when both dumps have the same draw count. --list N prints the first N draws.
"""
import argparse
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gpu_cmd_diff as g  # noqa: E402

TRIG = (0x22E, 0x22F)
TYPE_NAME = {0: "s8", 1: "u8", 2: "s16", 3: "f32"}


def region(a):
    if a == 0:
        return "none"
    if g.in_range(a, g.VRAM):
        return "VRAM"
    if g.in_range(a, g.LINEAR):
        return "linear"
    return "other%08X" % (a >> 24)


def snapshots(path):
    cmds = g.decode(g.load(path))
    st = {}
    out = []
    for c in cmds:
        if c.reg < 0:
            continue
        for k, p in enumerate(c.params):
            r = c.reg + (k if c.consec else 0)
            mk = (0xFF if c.mask & 1 else 0) | (0xFF00 if c.mask & 2 else 0) | (0xFF0000 if c.mask & 4 else 0) | (0xFF000000 if c.mask & 8 else 0)
            st[r] = (st.get(r, 0) & ~mk) | (p & mk)
            if r in TRIG and (k == 0 or c.consec):
                out.append(dict(st))
    return out


def attr_fmt(s):
    lo, hi = s.get(0x201, 0), s.get(0x202, 0)
    n = (hi >> 28) + 1  # attribute count in bits 28-31 of FORMAT_HIGH
    fm = []
    for a in range(min(n, 12)):
        v = (lo >> 4 * a if a < 8 else hi >> 4 * (a - 8)) & 0xF
        fm.append("%s%d" % (TYPE_NAME[v & 3], (v >> 2) + 1))
    fixed = (hi >> 16) & 0xFFF  # fixed attribute mask (bits 16-27)
    return fm, bin(fixed).count("1")


def groups(s, n):
    G = {}
    om = [s.get(r, 0) for r in range(0x50, 0x57)]
    outs = s.get(0x4F, 0) & 0xF
    bools = s.get(0x2B0, 0) & 0xFFFF
    G["vsh"] = "entry %d bools %04X outputs %d outmap-mask %02X inputs %d" % (
        s.get(0x2BA, 0) & 0xFFFF, bools, outs, s.get(0x2BD, 0) & 0xFFFF, (s.get(0x2B9, 0) & 0xF) + 1)
    fm, nfixed = attr_fmt(s)
    bufs = g.attr_buffers(s)
    G["attr"] = "loaders %d fmt %s fixed %d buffers %s" % (
        len(bufs), ",".join(fm), nfixed, " ".join("[stride %d ext %d]" % (b[2], b[3]) for b in bufs))
    elements = s.get(0x227, 0)
    ib = ((s.get(0x200, 0) << 3) + (elements & 0x0FFFFFFF)) & 0xFFFFFFFF
    mem = "attr %s idx %s" % ("+".join(sorted(set(region(b[1]) for b in bufs))) or "none", region(ib))
    cfg = s.get(0x80, 0)
    texs = []
    for u in range(3):
        if cfg >> u & 1:
            t = g.tex_info(s, u)
            if t:
                texs.append((u, t))
    G["mem"] = mem + " tex " + (",".join("u%d:%s" % (u, region(t["addr"])) for u, t in texs) or "none")
    G["tex"] = "units %d: %s" % (len(texs), " ".join(
        "u%d %s %dx%d L%d p%08X" % (u, t["fmt"], t["w"], t["h"], t["levels"], s.get([0x83, 0x93, 0x9B][u], 0)) for u, t in texs) or "-")
    G["texsz"] = "units %d: %s" % (len(texs), " ".join(
        "%s %dB" % (t["fmt"], t["size"]) for u, t in texs) or "-")
    nv = s.get(0x228, 0)
    G["prim"] = "prim %d index %s" % ((s.get(0x25E, 0) >> 8) & 3, "u16" if elements >> 31 else "u8")
    G["frag"] = "early %08X/%08X dcmask %08X alpha %08X blend %08X logic %08X color_op %08X stencil %08X/%08X cull %d" % (
        s.get(0x62, 0), s.get(0x118, 0), s.get(0x107, 0), s.get(0x104, 0), s.get(0x101, 0), s.get(0x102, 0), s.get(0x100, 0),
        s.get(0x105, 0), s.get(0x106, 0), s.get(0x40, 0) & 3)
    G["target"] = "vp %08X scissor %d pos %08X dim %08X fbdim %08X" % (s.get(0x41, 0), s.get(0x65, 0) & 3, s.get(0x66, 0), s.get(0x67, 0), s.get(0x11E, 0))
    G["tev"] = " ".join("%08X/%08X" % (s.get(b0, 0), s.get(b0 + 2, 0)) for b0 in (0xC0, 0xC8, 0xD0, 0xD8, 0xF0, 0xF8)[:3]) + " ..."
    return G, nv


def summarise(snaps, name, shown=12):
    print("=== %s: %d draws" % (name, len(snaps)))
    rows = [groups(s, i) for i, s in enumerate(snaps)]
    for grp in ("vsh", "attr", "mem", "tex", "texsz", "prim", "frag", "target", "tev"):
        c, vc = Counter(), Counter()
        for G, nv in rows:
            c[G[grp]] += 1
            vc[G[grp]] += nv
        print("-- %s: %d distinct" % (grp, len(c)))
        for v, k in c.most_common(shown):
            print("   %4d draws %7d vertices  %s" % (k, vc[v], v))
        if len(c) > shown:
            print("   ... %d more" % (len(c) - shown))
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("a")
    ap.add_argument("b", nargs="?")
    ap.add_argument("--names", nargs=2, default=["A", "B"])
    ap.add_argument("--list", type=int, default=0, metavar="N")
    ap.add_argument("--shown", type=int, default=12)
    a = ap.parse_args()
    sa = snapshots(a.a)
    ra = summarise(sa, a.names[0], a.shown)
    rb = None
    if a.b:
        sb = snapshots(a.b)
        rb = summarise(sb, a.names[1], a.shown)
        if len(sa) == len(sb):
            print("=== draw by draw, same count (%d): draws whose group differs" % len(sa))
            for grp in ra[0][0]:
                d = sum(1 for x, y in zip(ra, rb) if x[0][grp] != y[0][grp])
                print("   %-7s %4d of %d" % (grp, d, len(sa)))
        else:
            print("=== draw counts differ: %d against %d (no draw-by-draw)" % (len(sa), len(sb)))
    if a.list:
        for i, (G, nv) in enumerate(ra[:a.list]):
            print("draw %d nv %d" % (i, nv))
            for k, v in G.items():
                print("    %-6s %s" % (k, v))


if __name__ == "__main__":
    main()
