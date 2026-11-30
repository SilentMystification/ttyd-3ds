#!/usr/bin/env python3
"""Reads the setter-detail lines of the gxown census ([GXOWN] det / fn / sig / sigtop / site, port3ds/game/gx/gx_own.c)
and prints, per owner, per GX function: calls per frame, redundant calls, gap ms per frame; per owner the setters
per draw and the material-signature counts; per owner the top call sites resolved with addr2line.

  gxown_setters.py --log build/azahar-gor/game_log.txt --elf build/3ds/game-dev/ttyd.elf [--from 840] [--md out.md]
                   [--owners npc,mario,party,mobj]

Windows with a first frame >= --from are summed. "gap" is the plat_ticks from a call's hook to the next hook
(the call's body plus the game code until the next GX call; the hook's own work is not in it). A tick-call costs
`cal` ticks (logged); it is not taken off.
"""
import argparse
import re
import sys
from collections import defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gxown_report as R  # noqa: E402

TPS = R.TICKS_PER_SEC
RE_IDS = re.compile(r"\[GXOWN\] ids (.*)$")
RE_WIN = re.compile(r"\[GXOWN\] win (\d+) frames (\d+) ticks (\d+)")
RE_DET = re.compile(r"\[GXOWN\] det (\d+) (\d+) ([cgorr]) ([0-9a-f]+) draws (\d+) sets (\d+) nonred (\d+) orphan (\d+) "
                    r"hist (\d+) (\d+) (\d+) (\d+) (\d+) (\d+) dsets (\d+)")
RE_FN = re.compile(r"\[GXOWN\] fn (\d+) (\d+) (\d+) (\d+) (\d+) (\d+) (\d+)")
RE_SIG = re.compile(r"\[GXOWN\] sig (\d+) (\d+) ([ACB]) draws (\d+) window_distinct (\d+) frame_distinct_sum (\d+) "
                    r"seen_prev (\d+) overflow (\d+)")
RE_TOP = re.compile(r"\[GXOWN\] sigtop (\d+) (\d+) ([ACB]) (\d+) ([0-9a-f]+) (\d+) (\d+)")
RE_SITE = re.compile(r"\[GXOWN\] site (\d+) (\d+) ([0-9a-f]+) (\d+) (\d+) (\d+) (\d+)")
RE_ROW = re.compile(r"\[GXOWN\] row (\d+) (\d+) ([cgor]) ([0-9a-fA-F]+) (\d+) ([\d ]+)$")


def ms(t):
    return t * 1000.0 / TPS


def resolve_line(elf, ras):
    """{ra: [(function, file:line), ...]} innermost first (inlined callers), for return addresses (addr - 1)."""
    import subprocess
    out = {}
    a2l = R.find_addr2line() if elf else None
    if not a2l or not ras:
        return out
    q = []
    for r in ras:
        q += [f"{r - 1:x}", "0"]  # address 0 prints ?? / ??:0: the separator
    res = subprocess.run([a2l, "-e", str(elf), "-f", "-C", "-i"] + q, capture_output=True, text=True)
    ls = res.stdout.splitlines()
    chains, cur, i = [], [], 0
    while i + 1 < len(ls):
        fn, loc = ls[i], ls[i + 1]
        i += 2
        if fn == "??" and loc.startswith("??:0"):
            chains.append(cur)
            cur = []
        else:
            cur.append((fn, re.sub(r"^.*?/work/", "", loc)))
    for r, ch in zip(ras, chains):
        out[r] = ch
    return out


def parse(lines, first):
    names = {}
    frames = 0
    ok = False
    slot_key = {}
    owners = {}  # (kind, addr) -> dict
    cal = 0
    for line in lines:
        m = RE_IDS.search(line)
        if m:
            for tok in m.group(1).split():
                k, _, v = tok.partition("=")
                names[int(k)] = v
            continue
        m = re.search(r"\[GXOWN\] cal \S+ (\d+)", line)
        if m:
            cal = int(m.group(1))
            continue
        m = RE_WIN.search(line)
        if m:
            ok = int(m.group(1)) >= first
            slot_key = {}
            if ok:
                frames += int(m.group(2))
            continue
        if not ok:
            continue
        m = RE_ROW.search(line)
        if m:
            key = (m.group(3), int(m.group(4), 16))
            o = owners.setdefault(key, defaultdict(int))
            o["ticks"] += int(m.group(5))
            f = m.group(6).split()
            o["events_set"] += int(f[1])
            o["events_all"] += sum(int(x) for x in f[1:2]) + int(f[5]) + int(f[9])
            continue
        m = RE_DET.search(line)
        if m:
            key = (m.group(3), int(m.group(4), 16))
            slot_key[int(m.group(2))] = key
            o = owners.setdefault(key, defaultdict(int))
            for name, v in zip("draws sets nonred orphan h0 h1 h2 h3 h4 h5 dsets".split(), m.groups()[4:]):
                o[name] += int(v)
            o.setdefault("fn", defaultdict(lambda: [0, 0, 0, 0]))
            o.setdefault("sigs", {})
            o.setdefault("tops", defaultdict(list))
            o.setdefault("sites", defaultdict(lambda: [0, 0, 0, 0]))
            continue
        m = RE_FN.search(line)
        if m:
            key = slot_key.get(int(m.group(2)))
            if key:
                a = owners[key]["fn"][int(m.group(3))]
                for i in range(4):
                    a[i] += int(m.group(4 + i))
            continue
        m = RE_SIG.search(line)
        if m:
            key = slot_key.get(int(m.group(2)))
            if key:
                s = owners[key]["sigs"].setdefault(m.group(3), defaultdict(int))
                for name, v in zip("draws wdistinct fdistinct seenprev over".split(), m.groups()[3:]):
                    s[name] += int(v)
                s["windows"] += 1
            continue
        m = RE_TOP.search(line)
        if m:
            key = slot_key.get(int(m.group(2)))
            if key:
                owners[key]["tops"][m.group(3)].append((int(m.group(6)), int(m.group(7)), m.group(5)))
            continue
        m = RE_SITE.search(line)
        if m:
            key = slot_key.get(int(m.group(2)))
            if key:
                a = owners[key]["sites"][(int(m.group(3), 16), int(m.group(4)))]
                for i in range(3):
                    a[i] += int(m.group(5 + i))
            continue
    return names, frames, owners, cal


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--log", required=True, type=Path)
    ap.add_argument("--elf", type=Path)
    ap.add_argument("--from", dest="first", type=int, default=840)
    ap.add_argument("--min-sets", type=float, default=100.0, help="owners with fewer setters per frame are left out")
    ap.add_argument("--top-sites", type=int, default=5)
    ap.add_argument("--md", type=Path)
    a = ap.parse_args()
    lines = a.log.read_text(errors="replace").splitlines()
    names, frames, owners, cal = parse(lines, a.first)
    if frames == 0:
        sys.exit("no windows")
    cbs = sorted({k[1] for k in owners if k[0] in "cr"})
    res = R.resolve(a.elf, cbs, {x: k[0] == "r" for k in owners for x in [k[1]] if k[0] in "cr"}) if a.elf else {}
    out = []
    P = out.append
    P(f"frames {frames}, tick-call cost {cal} ticks ({ms(cal) * 1000:.2f} us)")
    P("")
    P("| Owner | callback ms/frame (census) | setters/frame | non-redundant | draws/frame | setters/draw | draws with 0 setters |")
    P("|---|---|---|---|---|---|---|")
    ranked = sorted(owners.items(), key=lambda kv: -kv[1]["sets"])
    for key, o in ranked:
        if o["sets"] / frames < a.min_sets:
            continue
        fn = res.get(key[1], ("?", "?"))[0] if key[0] != "g" else "glue"
        P(f"| {fn} ({key[0]} {key[1]:08x}) | {ms(o['ticks']) / frames:.2f} | {o['sets'] / frames:.0f} | "
          f"{o['nonred'] / frames:.0f} ({100.0 * o['nonred'] / max(1, o['dsets']):.0f}%) | {o['draws'] / frames:.0f} | "
          f"{o['dsets'] / max(1, o['draws']):.1f} | {o['h0'] / frames:.0f} |")
    for key, o in ranked:
        if o["sets"] / frames < a.min_sets:
            continue
        fn = res.get(key[1], ("?", "?"))[0] if key[0] != "g" else "glue"
        P("")
        P(f"#### {fn} ({key[0]} {key[1]:08x})")
        P(f"setters/draw histogram (draws/frame): 0: {o['h0'] / frames:.0f}, 1-4: {o['h1'] / frames:.0f}, 5-9: "
          f"{o['h2'] / frames:.0f}, 10-19: {o['h3'] / frames:.0f}, 20-39: {o['h4'] / frames:.0f}, 40+: {o['h5'] / frames:.0f}; "
          f"orphan setters (no draw before the callback ended): {o['orphan'] / frames:.0f}/frame")
        P("")
        P("| GX function | calls/frame | redundant/frame | red % | no slot/frame | net gap ms/frame | net gap us/call | net gap ms/frame of redundant calls (est.) |")
        P("|---|---|---|---|---|---|---|---|")
        tot = [0, 0, 0, 0]
        red_ms = 0.0
        for k, v in sorted(o["fn"].items(), key=lambda kv: -(kv[1][3] - cal * kv[1][0])):
            if v[0] == 0:
                continue
            nm = names.get(k, str(k))
            net = max(0, v[3] - cal * v[0])
            per = ms(net) / v[0] * 1000
            P(f"| {nm} | {v[0] / frames:.0f} | {v[1] / frames:.0f} | {100.0 * v[1] / v[0]:.0f}% | {v[2] / frames:.0f} | "
              f"{ms(net) / frames:.3f} | {per:.2f} | {ms(net) * v[1] / v[0] / frames:.3f} |")
            for i in range(3):
                tot[i] += v[i]
            tot[3] += net
            red_ms += ms(net) * v[1] / v[0]
        P(f"| all | {tot[0] / frames:.0f} | {tot[1] / frames:.0f} | {100.0 * tot[1] / max(1, tot[0]):.0f}% | {tot[2] / frames:.0f} | "
          f"{ms(tot[3]) / frames:.3f} | | {red_ms / frames:.3f} |")
        P("")
        P("| Signature set | draws/frame | distinct per frame | distinct per window (60 frames) | draws whose signature was in the previous frame |")
        P("|---|---|---|---|---|")
        for t, label in (("A", "A: sequence without matrix words"), ("C", "C: also without colours and array bases (the material alone)"), ("B", "B: every word")):
            s = o["sigs"].get(t)
            if not s:
                continue
            P(f"| {label} | {s['draws'] / frames:.0f} | {s['fdistinct'] / frames:.1f} | {s['wdistinct'] / s['windows']:.0f} | "
              f"{100.0 * s['seenprev'] / max(1, s['draws']):.0f}% |")
        P("")
        allsites = list(o["sites"].items())
        if allsites:
            ras = sorted({k[0] for k, _ in allsites})
            rs = resolve_line(a.elf, ras)
            byfn = defaultdict(lambda: [0, 0, 0, []])
            for (ra, fid), v in allsites:
                ch = rs.get(ra) or [("?", "?")]
                # the outermost frame that is not the port's GX layer is the game caller
                game = [c for c in ch if "port3ds/game/gx/" not in c[1]]
                fnn, loc = (game[-1] if game else ch[-1])
                e = byfn[(fnn, loc.split(":")[0])]
                e[0] += v[0]
                e[1] += v[1]
                e[2] += v[2]
                e[3].append((v[0], loc.split(":")[-1] if ":" in loc else "?", names.get(fid, fid)))
            P("Callers of the setters (return addresses logged per call site; the 64 busiest sites of each window are summed, so the shares below are lower bounds):")
            P("")
            P("| Caller function | file | setters/frame | redundant/frame | net gap ms/frame | busiest call lines (line: GX function, calls/frame) |")
            P("|---|---|---|---|---|---|")
            for (fnn, path), e in sorted(byfn.items(), key=lambda kv: -kv[1][0])[:a.top_sites]:
                lines = ", ".join(f"{ln}: {nm} {c / frames:.0f}" for c, ln, nm in sorted(e[3], reverse=True)[:4])
                net = max(0, e[2] - cal * e[0])
                P(f"| {fnn} | {path} | {e[0] / frames:.0f} | {e[1] / frames:.0f} | {ms(net) / frames:.3f} | {lines} |")
    text = "\n".join(out)
    if a.md:
        a.md.write_text(text + "\n")
    print(text)


if __name__ == "__main__":
    main()
