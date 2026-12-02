#!/usr/bin/env python3
"""Per-register comparison of two PICA command-list dumps of the same game frame (D path against SP path).

    tools/port3ds/gpu_list_diff.py d.bin sp.bin [-n 40] [--names D SP]

The dumps are the .bin files of plat/gpudump.c (switch gpudump=N, game frame N, determ mode in Azahar: the scene is the
same on both paths). gpu_cmd_diff.py compares command by command and stops being useful when the two paths order their
words differently; this tool compares what each list sends by count:

  1. totals: words, commands, parameter writes, command lists (the .txt next to the .bin), list ends (FINALIZE),
     framebuffer flush / invalidate / early-depth clear writes, draw triggers;
  2. parameter writes per register, ranked by the difference B - A, and how many of them were redundant (the same value
     as the register held already; data ports, draw triggers and list-end registers are not counted as redundant);
  3. when both lists have the same number of draws: the shadow register file at each draw trigger (address registers
     masked) is compared draw by draw; the registers that differ most often are listed.

The first list is the reference (D), the second the one that is measured against it (SP): positive numbers are extra
words in the second list.
"""
import argparse
import os
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gpu_cmd_diff as g  # noqa: E402

TRIGGERS = (0x22E, 0x22F)
ENDS = {0x010: "FINALIZE", 0x111: "FRAMEBUFFER_FLUSH", 0x110: "FRAMEBUFFER_INVALIDATE", 0x063: "EARLYDEPTH_CLEAR"}
CMDBUF = range(0x238, 0x240)
NOT_REDUNDANT = set(TRIGGERS) | set(ENDS) | set(CMDBUF) | {0x232, 0x233}


def is_port(reg):
    n = g.name_of(reg) or ""
    return "DATA" in n or "_INDEX" in n or "_CONFIG" in n and "UNIFORM" in n or "CODETRANSFER" in n or "OPDESC" in n


def analyse(path):
    words = g.load(path)
    cmds = g.decode(words)
    st = {
        "words": len(words),
        "cmds": len(cmds),
        "writes": 0,
        "reg": Counter(),     # parameter writes per register
        "cmdreg": Counter(),  # commands per first register
        "red": Counter(),     # redundant writes per register
        "draws": 0,
        "snaps": [],
    }
    shadow = {}
    for c in cmds:
        if c.reg < 0:
            continue
        st["cmdreg"][c.reg] += 1
        for k, p in enumerate(c.params):
            r = c.reg + (k if c.consec else 0)
            m = c.mask
            mk = (0xFF if m & 1 else 0) | (0xFF00 if m & 2 else 0) | (0xFF0000 if m & 4 else 0) | (0xFF000000 if m & 8 else 0)
            st["writes"] += 1
            st["reg"][r] += 1
            if r not in NOT_REDUNDANT and not is_port(r):
                old = shadow.get(r)
                new = ((old or 0) & ~mk) | (p & mk)
                if old is not None and old == new:
                    st["red"][r] += 1
                shadow[r] = new
            else:
                shadow[r] = p
            if r in TRIGGERS and (k == 0 or c.consec):
                st["draws"] += 1
                st["snaps"].append({a: v for a, v in shadow.items() if a not in g.ADDR_REGS and not is_port(a) and a not in NOT_REDUNDANT})
    stem = path[:-4] if path.endswith(".bin") else path
    st["lists"] = None
    txt = stem + ".txt"
    if os.path.exists(txt):
        for line in open(txt):
            if line.startswith("lists="):
                st["lists"] = int(line.split("=")[1])
    return st


def label(r):
    return "%s(0x%03X)" % (g.name_of(r) or "?", r)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("-n", type=int, default=30, help="registers shown")
    ap.add_argument("--names", nargs=2, default=["D", "SP"])
    args = ap.parse_args()
    na, nb = args.names
    a, b = analyse(args.a), analyse(args.b)
    print("== totals: %s | %s | %s - %s" % (na, nb, nb, na))
    for key, lab in (("words", "words"), ("cmds", "commands"), ("writes", "parameter writes"), ("draws", "draw triggers"),
                     ("lists", "command lists")):
        va, vb = a[key], b[key]
        print("  %-18s %8s %8s %+8s" % (lab, va, vb, (vb - va) if va is not None and vb is not None else "?"))
    for r, nm in ENDS.items():
        va, vb = a["reg"][r], b["reg"][r]
        print("  %-18s %8d %8d %+8d" % (nm.lower().replace("_", " "), va, vb, vb - va))
    ra, rb = sum(a["red"].values()), sum(b["red"].values())
    print("  %-18s %8d %8d %+8d" % ("redundant writes", ra, rb, rb - ra))
    regs = set(a["reg"]) | set(b["reg"])
    rows = sorted(regs, key=lambda r: -abs(b["reg"][r] - a["reg"][r]))
    print("== parameter writes per register, ranked by |%s - %s| (red: redundant writes)" % (nb, na))
    print("  %-40s %7s %7s %7s | %6s %6s" % ("register", na, nb, "diff", "red " + na, "red " + nb))
    for r in rows[:args.n]:
        d = b["reg"][r] - a["reg"][r]
        if d == 0:
            break
        print("  %-40s %7d %7d %+7d | %6d %6d" % (label(r), a["reg"][r], b["reg"][r], d, a["red"][r], b["red"][r]))
    print("== redundant writes ranked by %s's count" % nb)
    for r, v in b["red"].most_common(min(args.n, 15)):
        print("  %-40s %s %5d   %s %5d" % (label(r), nb, v, na, a["red"][r]))
    if a["draws"] == b["draws"] and a["draws"]:
        diffs = Counter()
        ndiff = 0
        for sa, sb in zip(a["snaps"], b["snaps"]):
            dr = [r for r in set(sa) | set(sb) if sa.get(r) != sb.get(r)]
            if dr:
                ndiff += 1
                diffs.update(dr)
        print("== draw by draw: %d of %d draws have another register state (addresses masked)" % (ndiff, a["draws"]))
        for r, v in diffs.most_common(min(args.n, 15)):
            print("  %-40s differs at %d draws" % (label(r), v))
    else:
        print("== draw by draw: not run (%d draws against %d)" % (a["draws"], b["draws"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
