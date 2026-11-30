#!/usr/bin/env python3
"""Reads the [GXOWN] lines of a game log (switch gxown=N, docs/PORT_3DS_NATIVE_RENDER.md step 0) and prints the
GX attribution census: per owner (dispDraw callback slot, or the GX call's return address outside dispDraw) the
per-frame counts, resolved with addr2line on the dev ELF and grouped by source file into subsystems. Rows and
subsystems above 3% of GX time or 1,000 events per frame are flagged.

  gxown_report.py --log build/azahar-last/game_log.txt --elf build/3ds/game/ttyd.elf [--from 1141]
                  [--gx-ms 26.6] [--md out.md]

GX time per owner: a callback row's ticks are the whole callback (its game code too; the two plat_ticks around
it). --gx-ms is today's GX CPU of the scene (the doc's baseline, or run A minus a run with every owner's GX
removed); a row's share is its callback ms over it, else over the sum of callback ms. The ablation pair (run A,
run B with gxownskip=S at the same vblank count) is compared with --ablate-a/--ablate-b (core-0 busy, from the
gxthread lines). --selftest runs the parser and grouping on a synthetic log.
"""
import argparse
import re
import shutil
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

TICKS_PER_SEC = 268111856
FIELDS_DEFAULT = ("calls set chg tex mtx list lgeo lstate fused prim vtx slot lprim lvtx copy get bbox fence dsh "
                  "dcpu flw").split()
EVENT_FIELDS = ("set", "list", "prim", "copy", "get", "bbox", "fence")  # tex/mtx are setters already
RE_FIELDS = re.compile(r"\[GXOWN\] fields frame row kind addr ticks (.*)$")
RE_WIN = re.compile(r"\[GXOWN\] win (\d+) frames (\d+) ticks (\d+)")
RE_ROW = re.compile(r"\[GXOWN\] row (\d+) (\d+) ([cgor]) ([0-9a-fA-F]+) (\d+) ([\d ]+)$")
RE_CHECK = re.compile(r"\[GXOWN\] check (\d+) .* (ok|BAD)\s*$")
RE_BUSY = re.compile(r"gxthread \d frame (\d+): game us: frame (\d+) busy (\d+)")

# (path regex, subsystem); first match wins. Characters are split by the caller's file.
SUBSYSTEMS = [
    (r"driver/mapdrv\.c|driver/hitdrv\.c|/map\w*\.c", "map"),
    (r"battle/battle_(unit|mario|party|disp|stage_object)\w*\.c|src/unit/", "characters: battle unit"),
    (r"driver/npcdrv\.c|npc_event\.c", "characters: npc"),
    (r"src/mario/|mario\w*\.c|peach\.c", "characters: mario"),
    (r"src/party|unit/party|party\.c", "characters: party"),
    (r"driver/mobjdrv\.c|mobj", "characters: mobj"),
    (r"driver/itemdrv\.c", "characters: item"),
    (r"driver/animdrv\.c", "characters: anim (direct)"),
    (r"driver/shadowdrv\.c", "shadows"),
    (r"src/effect/(\w+)\.c", "effects: {1}"),
    (r"driver/effdrv\.c", "effects: effdrv"),
    (r"manager/fontmgr\.c|romfont\.c", "fonts"),
    (r"driver/icondrv\.c", "icons"),
    (r"battle/battle_(menu|status|icon|information|message|ac|monosiri|break_slot|actrecord|audience)\w*\.c|"
     r"battle/ac/|battle/sac/", "battle UI"),
    (r"driver/windowdrv\.c|src/window/|manager/winmgr\.c|statuswindow\.c|driver/msgdrv\.c", "window"),
    (r"driver/(fadedrv|bgdrv|envdrv|imgdrv|offscreendrv)\.c", "fades/bg/env"),
    (r"driver/camdrv\.c|cam_\w+\.c|battle_camera\.c", "camera"),
    (r"driver/dispdrv\.c", "dispdrv (per-entry blend set-up)"),
    (r"port3ds/game/gx/", "gx internal"),
]


def find_addr2line():
    for cand in ("arm-none-eabi-addr2line", "/opt/devkitpro/devkitARM/bin/arm-none-eabi-addr2line", "addr2line"):
        p = shutil.which(cand) or (cand if Path(cand).is_file() else None)
        if p:
            return p
    return None


def resolve(elf, addrs, is_ra):
    """{addr: (function, file)}; return addresses look up the call (addr - 1)."""
    out = {a: ("?", "?") for a in addrs}
    a2l = find_addr2line() if elf else None
    if not addrs or not a2l:
        return out
    q = [f"{(a - 1) if is_ra.get(a) and a > 4 else a:x}" for a in addrs]
    res = subprocess.run([a2l, "-e", str(elf), "-f", "-C"] + q, capture_output=True, text=True)
    lines = res.stdout.splitlines()
    for i, a in enumerate(addrs):
        try:
            fn, loc = lines[i * 2], lines[i * 2 + 1]
        except IndexError:
            continue
        loc = re.sub(r"^.*?/work/", "", loc)
        path = re.sub(r":(\d+|\?).*$", "", loc)
        if path in ("", "?", "??"):
            path = src_file_of(fn) or "?"
        out[a] = (fn, path)
    return out


_SRC_INDEX = None


def src_file_of(fn):
    """The src/ file that defines function fn (a line starting with a type and 'fn('), for an ELF without line
    info (the release ELF); None when not found."""
    global _SRC_INDEX
    if _SRC_INDEX is None:
        _SRC_INDEX = {}
        root = Path(__file__).resolve().parents[2]
        rx = re.compile(r"^[A-Za-z_][\w \*]*?\b(\w+)\s*\([^;]*$", re.M)
        for d in ("src", "port3ds/game"):
            for f in sorted((root / d).rglob("*.c")):
                try:
                    text = f.read_text(errors="replace")
                except OSError:
                    continue
                for m in rx.finditer(text):
                    _SRC_INDEX.setdefault(m.group(1), str(f.relative_to(root)))
    base = re.sub(r"\..*$", "", fn)  # LTO/clone suffixes: npcDisp.lto_priv.0, x.constprop.1
    return _SRC_INDEX.get(base)


def load_symbols(path):
    """--symbols file: 'addr function file' per line (tests, or a resolution done elsewhere)."""
    out = {}
    for line in Path(path).read_text().splitlines():
        p = line.split()
        if len(p) >= 3:
            out[int(p[0], 16)] = (p[1], p[2])
    return out


def subsystem(fn, path):
    for rx, name in SUBSYSTEMS:
        m = re.search(rx, path)
        if m:
            return name.replace("{1}", m.group(1)) if "{1}" in name else name
    return "other" if path != "?" else "unresolved"


def parse(lines, first=0):
    fields = list(FIELDS_DEFAULT)
    frames = 0
    win_ticks = 0
    rows = {}  # (kind, addr, row) -> {"ticks": n, field: n}
    checks = {"ok": 0, "BAD": 0}
    cur_ok = False
    for line in lines:
        m = RE_FIELDS.search(line)
        if m:
            fields = m.group(1).split()
            continue
        m = RE_WIN.search(line)
        if m:
            cur_ok = int(m.group(1)) >= first
            if cur_ok:
                frames += int(m.group(2))
                win_ticks += int(m.group(3))
            continue
        m = RE_ROW.search(line)
        if m:
            if not cur_ok:
                continue
            key = (m.group(3), int(m.group(4), 16), int(m.group(2)))
            r = rows.setdefault(key, defaultdict(int))
            r["ticks"] += int(m.group(5))
            for name, v in zip(fields, m.group(6).split()):
                r[name] += int(v)
            continue
        m = RE_CHECK.search(line)
        if m and int(m.group(1)) >= first:
            checks[m.group(2)] += 1
    return fields, frames, win_ticks, rows, checks


def busy_ms(lines, first=0):
    v = [int(m.group(3)) for m in map(RE_BUSY.search, lines) if m and int(m.group(1)) >= first]
    return sum(v) / len(v) / 1000.0 if v else None


def report(fields, frames, win_ticks, rows, checks, names, gx_ms=None, top=40):
    if frames == 0:
        return "no [GXOWN] windows (switch gxown=N, gxthread=0)\n"
    per = 1.0 / frames
    ms_per_tick = 1000.0 / TICKS_PER_SEC
    cb_ms_total = sum(r["ticks"] for (k, _, _), r in rows.items() if k == "c") * ms_per_tick * per
    denom = gx_ms if gx_ms else cb_ms_total
    lines = []
    lines.append(f"frames {frames}, frame {win_ticks * ms_per_tick * per:.2f} ms, callbacks {cb_ms_total:.2f} ms"
                 f"{f', GX baseline {gx_ms:.2f} ms' if gx_ms else ''}; checks ok {checks['ok']} BAD {checks['BAD']}")
    table = []
    groups = defaultdict(lambda: defaultdict(float))
    for (kind, addr, row), r in rows.items():
        fn, path = names.get(addr, ("?", "?")) if addr else ({"g": "(dispDraw loop)", "o": "(table full)"}[kind], "")
        sub = subsystem(fn, path) if addr else ("dispdrv (per-entry blend set-up)" if kind == "g" else "other")
        ms = r["ticks"] * ms_per_tick * per
        ev = sum(r[f] for f in EVENT_FIELDS) * per
        d = {f: r[f] * per for f in fields}
        table.append((ms, ev, kind, row, addr, fn, path, sub, d))
        g = groups[sub]
        g["ms"] += ms
        g["ev"] += ev
        for f in fields:
            g[f] += d[f]
    def flag(ms, ev):
        f = []
        if denom and ms / denom > 0.03:
            f.append("time>3%")
        if ev > 1000:
            f.append("ev>1000")
        return ",".join(f)
    cols = ["set", "chg", "tex", "mtx", "list", "lgeo", "lstate", "fused", "prim", "vtx", "lprim", "lvtx", "get",
            "bbox", "fence", "copy", "dsh", "dcpu", "flw"]
    cols = [c for c in cols if c in fields]
    lines.append("")
    lines.append("## By subsystem (per frame)")
    lines.append("")
    lines.append("| subsystem | ms | share | events | " + " | ".join(cols) + " | flag |")
    lines.append("|---" * (len(cols) + 5) + "|")
    for sub, g in sorted(groups.items(), key=lambda x: (-x[1]["ms"], -x[1]["ev"])):
        share = f"{100 * g['ms'] / denom:.1f}%" if denom else "-"
        lines.append(f"| {sub} | {g['ms']:.2f} | {share} | {g['ev']:.0f} | " +
                     " | ".join(f"{g[c]:.0f}" for c in cols) + f" | {flag(g['ms'], g['ev'])} |")
    lines.append("")
    lines.append(f"## Owners (top {top} by ms, then events; per frame; slot = gxownskip value for callbacks)")
    lines.append("")
    lines.append("| slot | kind | addr | function | file | subsystem | calls | ms | events | " +
                 " | ".join(cols) + " | flag |")
    lines.append("|---" * (len(cols) + 10) + "|")
    for ms, ev, kind, row, addr, fn, path, sub, d in sorted(table, key=lambda x: (-x[0], -x[1]))[:top]:
        lines.append(f"| {row if kind == 'c' else '-'} | {kind} | {addr:08x} | {fn} | {path} | {sub} | "
                     f"{d.get('calls', 0):.1f} | {ms:.3f} | {ev:.0f} | " + " | ".join(f"{d[c]:.0f}" for c in cols) +
                     f" | {flag(ms, ev)} |")
    return "\n".join(lines) + "\n"


def selftest():
    log = [
        "x [GXOWN] fields frame row kind addr ticks " + " ".join(FIELDS_DEFAULT),
        "x [GXOWN] win 60 frames 60 ticks 268111856",
        "x [GXOWN] row 60 17 c 00100000 26811185 " + " ".join(["60"] + ["0"] * 20),
        "x [GXOWN] win 120 frames 60 ticks 268111856",
        "x [GXOWN] row 120 17 c 00100000 26811185 " + " ".join(["60", "120000"] + ["0"] * 19),
        "x [GXOWN] row 120 300 r 00200004 0 " + " ".join(["0", "600"] + ["0"] * 19),
        "x [GXOWN] row 120 321 g 00000000 0 " + " ".join(["0"] * 18 + ["60", "0", "0"]),
        "x [GXOWN] check 120 draws 60 ref 60 unbalanced 0 open_at_enter 0 nested 0 depth 0 ok",
    ]
    f, frames, wt, rows, checks = parse(log, first=100)
    assert frames == 60 and checks["ok"] == 1, (frames, checks)
    assert rows[("c", 0x100000, 17)]["set"] == 120000
    names = {0x100000: ("mapDisp", "src/driver/mapdrv.c"), 0x200004: ("npcDisp", "src/driver/npcdrv.c")}
    out = report(f, frames, wt, rows, checks, names, gx_ms=None)
    assert "| map | 1.67 | 100.0% | 2000 |" in out, out
    assert "ev>1000" in out and "time>3%" in out, out
    assert subsystem("x", "src/effect/eff_spark.c") == "effects: eff_spark"
    assert subsystem("x", "src/battle/battle_menu_disp.c") == "battle UI"
    assert subsystem("x", "src/battle/battle_unit.c") == "characters: battle unit"
    assert subsystem("x", "src/mario/mario_motion.c") == "characters: mario"
    assert subsystem("x", "src/battle/battle_mario.c") == "characters: battle unit"
    assert src_file_of("dispDraw") == "src/driver/dispdrv.c", src_file_of("dispDraw")
    print(out)
    print("selftest ok")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--log", type=Path, help="game log with [GXOWN] lines")
    ap.add_argument("--elf", type=Path, help="the dev ELF of the build that ran (addr2line)")
    ap.add_argument("--symbols", type=Path, help="'addr function file' lines instead of addr2line")
    ap.add_argument("--from", dest="first", type=int, default=0, help="first window end frame to count")
    ap.add_argument("--gx-ms", type=float, help="the scene's GX CPU ms per frame (share denominator)")
    ap.add_argument("--top", type=int, default=40)
    ap.add_argument("--md", type=Path, help="also write the report here")
    ap.add_argument("--ablate-a", type=Path, help="log of run A (no gxownskip)")
    ap.add_argument("--ablate-b", type=Path, help="log of run B (gxownskip=S), same frames")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        selftest()
        return 0
    out = ""
    if a.ablate_a and a.ablate_b:
        ba = busy_ms(a.ablate_a.read_text(errors="replace").splitlines(), a.first)
        bb = busy_ms(a.ablate_b.read_text(errors="replace").splitlines(), a.first)
        if ba is None or bb is None:
            out += "ablation: no gxthread busy lines (add gxthreadstats=60)\n"
        else:
            out += f"ablation: core-0 busy A {ba:.2f} ms, B {bb:.2f} ms, owner = A - B = {ba - bb:.2f} ms\n"
    if a.log:
        lines = a.log.read_text(errors="replace").splitlines()
        fields, frames, wt, rows, checks = parse(lines, a.first)
        addrs = sorted({addr for (k, addr, _) in rows if addr})
        if a.symbols:
            names = load_symbols(a.symbols)
        else:
            names = resolve(a.elf, addrs, {addr: k == "r" for (k, addr, _) in rows})
        out += report(fields, frames, wt, rows, checks, names, a.gx_ms, a.top)
    if not out:
        ap.error("--log (or --ablate-a/--ablate-b, or --selftest)")
    sys.stdout.write(out)
    if a.md:
        a.md.write_text(out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
