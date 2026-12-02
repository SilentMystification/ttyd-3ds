#!/usr/bin/env python3
"""Hardware baseline for the 60 fps work (docs/PORT_3DS_60FPS.md, Step 2): the ten scenes of
PORT_3DS_GX_PERF.md under today's defaults (config D) or the A/B configs of the console runbook, in one owner session.

    N3DS_IP=192.168.8.221 tools/port3ds/hw_baseline.py --dry-run          # print the commands only
    N3DS_IP=192.168.8.221 tools/port3ds/hw_baseline.py                    # the full run (30 runs)
    tools/port3ds/hw_baseline.py --scenes gor_01,hei_01 --configs D       # a part of it
    tools/port3ds/hw_baseline.py --configs D,K,I,g1,kg1,parD,allD,old,noqtm,recheap   # --configs list: the switches
    tools/port3ds/hw_baseline.py --ip 127.0.0.1 --port 5060 ...           # an Azahar azahar-session

This script talks to the console only when it is run without --dry-run (the planner, with the owner's
go). The game on the console must be the development CIA, already installed and running with the
devupdate switch (docs/PORT_3DS_60FPS.md Step 2 has the exact order). For each scene and configuration:

  1. `devupdate.py restart "<scene switches> <config> gxthreadstats=60 fastboot livelog hwb=<id>"`
  2. `run_hw.py --no-send` attaches to the live log (port 17492) until the log shows the boot line of
     THIS run (the id in `hwb=`) and then the end of the third measured window.
  3. The `gxthread` window lines (the same lines gx_perf_ab.py reads) are parsed: frame ms, core-0
     busy ms, render ms (render minus its vblank wait) per window, then the mean of the windows.

Windows end at frames 61, 121, ... (every 60). A scene with a `map=` switch warps at a game frame that is NOT
fixed: about 140-250 in Azahar since the direct boot (595 before it), 770-802 on the console before it (builds #745, #790). The windows that count are therefore
the first three that START at least --after-warp frames (default 180) after the frame in the log line
`warp: <map> (switch) at game frame N`. (Until 2026-11-30 the windows were the fixed frames 781/841/901: on
the console those were the boot screens before the warp, about 31 draws a frame, and every console number
taken that way is a boot-screen number: docs/PORT_3DS_60FPS_PATH.md.) A scene with no warp (`intro`) keeps
the fixed --settle frame. The
table goes to build/hw-baseline/baseline.md (and results.json, one log per run in the same folder).
Per-run time on the console: boot and warp about 40-60 s, the windows 30-45 s; budget 1.5-2 minutes a
run, about 45-60 minutes for all 30.
"""
import argparse
import json
import os
import re
import shlex
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
from gx_perf_ab import LINE, RENDER, SCENES, SPLIT, TEN  # noqa: E402  (the scene switches and the log formats, one copy)

DEVUPDATE = ROOT / "libs/ctr-devkit/devupdate/devupdate.py"
RUN_HW = HERE / "run_hw.py"
HW_LAST = ROOT / "build/hw-last/log.txt"  # run_hw.py always writes here
OUT = ROOT / "build/hw-baseline"
PAR = "jobw1=1 mapnameidx=1 mapdispjob=1"
# The A/B configurations of docs/PORT_3DS_CONSOLE_RUNBOOK.md (step D) and docs/PORT_3DS_SWITCHES.md. D is today's
# defaults: the switches that were once explicit (gxdirty, gxdirect, gximmdirect, gxsdl, texasync, texfast) are default
# on; "old" turns those still read off again (gxdirty, gximmdirect and gxsdl have no off path since batch R1;
# gxrecfuse and gxreclgroup went with the record path, batch R2; dlspread is 0 by default, so "old" leaves it alone). Every
# config is D plus its switches. Names are case-insensitive on the command line.
CONFIGS = {
    "D": "",                                   # the defaults
    "K": "gxone=1 gxchunk=1",                  # D + one GX_ProcessCommandList per run
    "I": "gxone=1 gxchunk=1 gximmfl=1",        # K + index arena physical base once per record
    "g1": "gpucore=1",                         # D + render thread on core 1
    "kg1": "gxone=1 gxchunk=1 gpucore=1",      # K + render thread on core 1
    "parD": PAR,                               # D + job worker 1, map name index, mapDisp job
    "allD": f"gpucore=1 {PAR}",                # g1 + parD
    "old": "gxdirect=0 texasync=0 texfast=0",
    "noqtm": "noqtm",                          # QTM question 2 (PORT_3DS_QTM.md section 9)
    "recheap": "place=gx_record:heap",         # QTM question 3
    "vramtex": "vramtex=1 vramstats=60",       # QTM tests 5-7
    "gpustore": "gpustore=1",                  # gpuplace merge: svc store instead of GSP flushes
    "gpuclean": "gpuclean=1",                  # gpuplace merge: one linear-heap store per record, no whole-heap GSP flush
    "gpuplace": "gpuplace=1",                  # gpuplace merge: tier policy (gx index in QTM, CPU-only data out)
    "gpuplacek": "gxone=1 gxchunk=1 gpuplace=1",  # gpuplace on K: the frame list in QTM too
    "gpuall": "gpuclean=1 gpuplace=1 vramtex=1 vramstats=60",  # gpuplace merge: everything
    "efb608": "efb608",                        # 608-row EFB target (VRAM free, render; a few pixels differ)
    # gxsubmit A/B (docs/PORT_3DS_SWITCHES.md, switch gxsubmit): KS against K, IS against I
    "KS": "gxone=1 gxchunk=1 gxsubmit=1",
    "IS": "gxone=1 gxchunk=1 gximmfl=1 gxsubmit=1",
    # group configs (docs/PORT_3DS_SWITCHES.md, "Proposed group configs"): one console pair against D per group
    "front0": "gxfogcache=0 gxunlit=0 gxstatedelta=0 gxurow=0 gxmerge=0 gxflushrender=0",
    "vsh0": "gxvshlit=0 gxvshtg=0 gxvshbbox=0 gxvshs16=0 gxvshimm=0",
    "gxvsh0": "gxvsh=0",
    "trust0": "gxtrust=0 textrust=0",          # textrust=0 also turns texasync off
    "copy0": "copyfull=0 copyevict=0",
    "gxcache0": "gxcache=0",
    "fence0": "gpufence=0",
    "lean1": "gxstatever=1 gxstatededup=1",
    "sync1": "gpusyncall=1",
}
# efbpack A/B (docs/PORT_3DS_SWITCHES.md, switch efbpack): E1/E2 against D; EV2 (the freed VRAM used) against
# gpuall-like VT (the same textures tier on the unpacked EFB)
CONFIGS["E1"] = "efbpack=1"
CONFIGS["E2"] = "efbpack=2"
CONFIGS["VT"] = "gpuplace=1 vramtex=1 vramstats=60"
CONFIGS["vshk120"] = "gxvshk=120"  # item 1.3: the stream hysteresis 90 frames later
CONFIGS["EV2"] = "efbpack=2 gpuplace=1 vramtex=1 vramtexreserve=1024 vramstats=60"
# core split S6 (docs/PORT_3DS_CORESPLIT.md, switch gxsplit): SP against B. B is the best native config (the "best" of
# console_session/next.json); SP moves the GX words side to the gxback thread on core 2 (the split line: core-2 ms)
# Stage 1 (docs/PORT_3DS_PICA_RENDER_DESIGN.md, 2026-12-03): SP is the default path, so SP is "" and B is SP without the
# gxsplit thread. Every config written above is relative to the old D path: it gets the internal switch gxpath=d below.
_SP_FIRST = list(CONFIGS)
CONFIGS["SP"] = ""
CONFIGS["B"] = "gxsplit=0"
for _k in _SP_FIRST:
    CONFIGS[_k] = ("gxpath=d " + CONFIGS[_k]).strip()
# Resolution modes (Options "Resolution", switch resmode; docs/PORT_3DS_SWITCHES.md): R0 GC Native 608x480 (= D),
# R1 GC Wide 800x480, R2 3DS Native 304x240, R3 3DS Wide 400x240, R4 Performance 400x304; on D, and on B (N + nmapfast npcmemo hitfast gxsubmit;
# docs/PORT_3DS_60FPS_PATH.md, "B"). Every other config runs resmode=0 (run_switches).
for _r in range(5):
    CONFIGS[f"R{_r}"] = f"resmode={_r}"
_B = CONFIGS["B"]
for _r in range(5):
    CONFIGS[f"BR{_r}"] = _B + f" resmode={_r}"
ALIASES = {"default": "D", "gxdirty": "D", "gxdirect": "D"}  # the old names: now all the defaults
# The old C3-based names (C3 was gxthread=2 gxpipeline=1, deleted with batch R2). They now mean the D-based configs.
RENAMED = {"gpucore1": "g1", "par": "parD", "all": "allD"}
ALIASES.update(RENAMED)


def resolve(names):
    """Config names (any case, aliases, renamed) -> (canonical names, unknown names). Prints a note for a renamed
    name on stderr."""
    by_lower = {k.lower(): k for k in CONFIGS}
    by_lower.update({k.lower(): v for k, v in ALIASES.items()})
    out, bad = [], []
    for raw in names:
        c = by_lower.get(raw.lower())
        if c is None:
            bad.append(raw)
            continue
        if raw.lower() in RENAMED:
            print(f"hw_baseline: note: '{raw}' is now '{c}' ({CONFIGS[c]}): the C3-based form was deleted",
                  file=sys.stderr)
        out.append(c)
    return out, bad


WINDOW = 60
DEFAULT_SETTLE = 781


def aligned_settle(settle, window):
    """Windows end at 1 + k * window (the first frame of the stats is frame 1): the first end >= settle."""
    k = -(-(settle - 1) // window)
    return 1 + k * window


def run_switches(scene, cfg, window, run_id):
    # resmode=0 (GC Native) unless the config names a resolution mode: the saved option never decides a test
    res = "" if "resmode=" in CONFIGS[cfg] or "resmode=" in SCENES[scene] else "resmode=0"
    # fixed RNG seed unless the scene or config names one
    seed = "" if "seed=" in CONFIGS[cfg] or "seed=" in SCENES[scene] else "seed=1"
    # hwb= first: the game's boot log line cuts the switch text at about 194 characters (a tag at the end got lost)
    return " ".join(w for w in (f"hwb={run_id}", SCENES[scene], CONFIGS[cfg], res, seed, f"gxthreadstats={window}",
                                "fastboot", "livelog") if w)


WARP = re.compile(r"warp: \S+ .*\(switch\) at game frame (\d+)")


def has_warp(scene):
    return "map=" in SCENES[scene]


def windows_after_warp(args):
    """Window lines to wait for after the warp line: the settle frames, one window of misalignment, the counted ones."""
    return -(-args.after_warp // WINDOW) + 1 + args.windows


def commands(args, scene, cfg, run_id, last_frame):
    sw = run_switches(scene, cfg, WINDOW, run_id)
    net = ["--ip", args.ip] if args.ip else []
    restart = [sys.executable, str(DEVUPDATE), *net, *(["--port", str(args.port)] if args.port else []), "restart", sw]
    if has_warp(scene):
        until = (rf"hwb={run_id}[\s\S]*warp: \S+ [^\n]*at game frame \d+"
                 rf"(?:[\s\S]*?gxthread \d frame \d+:){{{windows_after_warp(args)}}}")
    else:
        until = rf"hwb={run_id}[\s\S]*gxthread \d frame {last_frame}:"
    attach = [sys.executable, str(RUN_HW), "--no-send", *net, "--until", until, "--timeout", str(args.timeout),
              "--connect-timeout", str(args.connect_timeout)]
    return sw, restart, attach


PACE = re.compile(r"pace \d+: 60 vblanks: shown (\d+) repeats (\d+) dropped (\d+) \| game frames (\d+) \| "
                  r"frame end to screen avg (\d+) max (\d+) us(?:.*? \| gpu avg (\d+) us)?"
                  r"(?: \| wake g (\d+)/(\d+)/(\d+) r (\d+)/(\d+)/(\d+))?")
# the end of the gxthread frame line (plat/gpu.c submit waits, gx_frame_copydisp): per frame averages in us
WORK = re.compile(r"\| work (\d+) wait render (\d+) wait gpu (\d+) gpu (\d+)\s*$")


def tag_line(ln, run_id):
    """True when the boot line `ln` carries this run's tag. Old logs (before 2026-12-01): the game's log line holds
    256 characters, so a tag at the end of a long switch list was cut ("hwb=SP.battle." for "SP.battle.best-1", then
    "#3 boot:" of the next record glued on); such a cut tag counts when it is a prefix of the run id."""
    if "switches" not in ln:
        return False
    if f"hwb={run_id}" in ln:
        return True
    m = re.search(r"hwb=([^\s#]*)(?:#\d+ boot:)?", ln)
    return bool(m) and run_id.startswith(m.group(1)) and ("#" in ln[m.end(1):m.end(1) + 1])


def parse(text, run_id, first, count, after_warp=None):
    """The window rows of one run: only lines after the boot line that carries this run's id. after_warp (frames):
    the scene warps, and a window counts only when it starts that many frames after the warp line's frame (no
    warp line: no rows). None: a window counts when it ends at or after `first`."""
    lines = text.splitlines()
    start = None
    for i, ln in enumerate(lines):
        if tag_line(ln, run_id):
            start = i
    if start is None:
        return []
    rows = []
    lines = lines[start:]
    pace = []  # the "pace" lines (Debug mode, plat/gpu.c) since the window before this row
    warp = None
    if after_warp is not None:
        first = 1 << 30  # until the warp line is seen
    for i, ln in enumerate(lines):
        wm = WARP.search(ln) if after_warp is not None and warp is None else None
        if wm:
            warp = int(wm.group(1))
            first = warp + after_warp + WINDOW  # the window's end: its start is `after_warp` frames past the warp
            continue
        pm = PACE.search(ln)
        if pm:
            pace.append([int(x or 0) for x in pm.groups()])
            continue
        m = LINE.search(ln)
        if m and int(m.group(2)) < first:
            pace = []
        if not m or int(m.group(2)) < first:
            continue
        v = [int(x) for x in m.groups()[2:]]  # frame busy fences idle render
        render = v[4]
        split = None
        for nxt in lines[i + 1:i + 3]:
            rm = RENDER.search(nxt)
            if rm:
                render = int(rm.group(1)) - int(rm.group(2))  # minus the vblank wait
            sm = SPLIT.search(nxt)
            if sm:
                split = sm  # gxsplit=1: the decode thread's busy time on core 2, the game thread's sleeps
        row = {"end": int(m.group(2)), "frame": v[0] / 1000.0, "busy": v[1] / 1000.0, "render": render / 1000.0}
        if split is not None:
            row.update(dec=int(split.group(2)) / 1000.0, swait=int(split.group(3)) / 1000.0)
        if warp is not None:
            row["warp"] = warp
        if pace:
            n = len(pace)
            row.update(shown=sum(p[0] for p in pace) / n, repeats=sum(p[1] for p in pace) / n,
                       dropped=sum(p[2] for p in pace) / n, lat=sum(p[4] for p in pace) / n / 1000.0,
                       latmax=max(p[5] for p in pace) / 1000.0)
        wm2 = WORK.search(ln)
        if wm2:
            row.update(work=int(wm2.group(1)) / 1000.0, wait=(int(wm2.group(2)) + int(wm2.group(3))) / 1000.0,
                       gpu=int(wm2.group(4)) / 1000.0)
        if pace and any(p[6] for p in pace):
            row["pgpu"] = sum(p[6] for p in pace) / len(pace) / 1000.0
        if pace and any(p[7] or p[8] or p[10] or p[11] for p in pace):  # retrace wake latency (us in the log, ms here)
            n = len(pace)
            row.update(wgavg=sum(p[7] for p in pace) / n / 1000.0, wgmax=max(p[8] for p in pace) / 1000.0,
                       wglate=sum(p[9] for p in pace) / n,
                       wravg=sum(p[10] for p in pace) / n / 1000.0, wrmax=max(p[11] for p in pace) / 1000.0,
                       wrlate=sum(p[12] for p in pace) / n)
        pace = []
        rows.append(row)
        if len(rows) == count:
            break
    return rows


VSYNC0 = re.compile(r"vsync0: (\d+) game frames in (\d+) ms = ([\d.]+) fps \(avg frame (\d+) us\)")


def parse_vsync0(text, run_id, count, after_warp):
    """The window rows of a run without gxthreadstats (console_session baseline step with no_stats, vsync=0): the
    "vsync0: 60 game frames in N ms" lines after the warp line, skipping the settle windows (the same number the step's
    `until` waits for: after_warp frames rounded up to windows, plus one of misalignment). A row has "frame" (avg frame
    ms), "fps" and "ms". [] when the run's boot line or the warp line is missing."""
    lines = text.splitlines()
    start = None
    for i, ln in enumerate(lines):
        if tag_line(ln, run_id):
            start = i
    if start is None:
        return []
    warp = False
    skip = -(-after_warp // WINDOW) + 1
    rows = []
    for ln in lines[start:]:
        if not warp:
            warp = WARP.search(ln) is not None
            continue
        m = VSYNC0.search(ln)
        if m is None or int(m.group(1)) != WINDOW:
            continue
        if skip > 0:
            skip -= 1
            continue
        rows.append({"frame": int(m.group(4)) / 1000.0, "fps": float(m.group(3)), "ms": int(m.group(2))})
        if len(rows) == count:
            break
    return rows


def mean(rows, key):
    return sum(r[key] for r in rows) / len(rows)


# ---- one boot, many measurements: the scene list (scenes=) and live changes (devupdate set) ----
# port3ds/game/test_scenes.c logs "scene K/N: <scene> at game frame F" (the warp started) and "scene K/N: up at game frame F"
# (the scene is running); port3ds/game/test_live.c logs "live: <key>=<value> at game frame F" (the change took effect at the
# frame boundary F). A window line belongs to the segment whose mark line came last before it in the log, and counts when it
# starts at least `settle` frames after that mark's frame (the rule of parse()'s after_warp), so a window that straddles a
# mark is never counted for either side.
SCENE_WARP = re.compile(r"scene (\d+)/(\d+): (?!up at)(\S+) at game frame (\d+)")
SCENE_UP = re.compile(r"scene (\d+)/(\d+): up at game frame (\d+)")
LIVE_SET = re.compile(r"live: ([A-Za-z0-9_]+)=(\S+) at game frame (\d+)")


def parse_segments(text, run_id, kind, settle=60, settle_first=None):
    """Split one run's window lines by the scene or live log lines. kind "scenes": a segment starts at each "scene K/N: up"
    line; "live": the first segment starts at the scene's "up" line, each later one at a "live:" line (the phases A, B,
    A, B ...). settle_first replaces settle for the first segment of a live run. Only lines after this run's boot line
    count. Returns [{"label", "key", "value", "scene", "mark", "rows"}] in log order (rows as parse() makes them)."""
    lines = text.splitlines()
    start = None
    for i, ln in enumerate(lines):
        if f"hwb={run_id}" in ln and "switches" in ln:
            start = i
    if start is None:
        return []
    segs, cur, name = [], None, {}
    for ln in lines[start:]:
        wm = SCENE_WARP.search(ln)
        if wm:
            name[int(wm.group(1))] = wm.group(3)
            continue
        um = SCENE_UP.search(ln)
        lm = LIVE_SET.search(ln) if kind == "live" else None
        if um and (kind == "scenes" or not segs):
            k = int(um.group(1))
            first_live = kind == "live" and settle_first is not None
            cur = {"label": f"{k}/{um.group(2)} {name.get(k, '?')}" if kind == "scenes" else "start", "key": None,
                   "value": None, "scene": name.get(k), "mark": int(um.group(3)), "lines": [],
                   "settle": settle_first if first_live else settle}
            segs.append(cur)
        elif lm:
            cur = {"label": f"{lm.group(1)}={lm.group(2)}", "key": lm.group(1), "value": lm.group(2), "scene": None,
                   "mark": int(lm.group(3)), "lines": [], "settle": settle}
            segs.append(cur)
        elif cur is not None:
            cur["lines"].append(ln)
    out = []
    for sg in segs:
        first = sg["mark"] + sg["settle"] + WINDOW
        rows = parse(f"switches hwb={run_id}\n" + "\n".join(sg["lines"]), run_id, first, 1 << 30)
        out.append({**{k: sg[k] for k in ("label", "key", "value", "scene", "mark")}, "rows": rows})
    return out


def parse_scenes(text, run_id, settle=60):
    """The windows of each scene of a `scenes=` run."""
    return parse_segments(text, run_id, "scenes", settle)


def parse_live(text, run_id, settle=0, settle_first=120):
    """The windows of each phase of a live A/B run: the boot's value, then one segment per `live:` line."""
    return parse_segments(text, run_id, "live", settle, settle_first)


def seg_mean(rows):
    """frame / busy / render ms means of one segment's rows ({} when none)."""
    if not rows:
        return {}
    return {k: mean(rows, k) for k in ("frame", "busy", "render")}


def run_one(args, scene, cfg, last_frame, first):
    run_id = f"{int(time.time()) % 100000000:x}"
    sw, restart, attach = commands(args, scene, cfg, run_id, last_frame)
    tag = f"{scene}_{cfg}"
    err = ""
    for attempt in range(1, args.attempts + 1):
        deadline = time.monotonic() + args.restart_wait  # the console (or Azahar) may still be relaunching
        while True:
            r = subprocess.run(restart, capture_output=True, text=True)
            if r.returncode == 0 or time.monotonic() > deadline:
                break
            time.sleep(10)
        if r.returncode != 0:
            err = f"restart failed: {(r.stdout + r.stderr).strip().splitlines()[-1:] or ['?']}"
            time.sleep(10)
            continue
        for _ in range(4):  # the first connection may reach the old process, whose log closes as it relaunches
            HW_LAST.unlink(missing_ok=True)  # run_hw.py rewrites it; never read a stale one
            r = subprocess.run(attach, capture_output=True, text=True)
            text = HW_LAST.read_text(errors="replace") if HW_LAST.exists() else ""
            if f"hwb={run_id}" in text and re.search(r'switches "[^"]*hwb=' + run_id, text) or "[CRASH]" in text:
                break
            time.sleep(5)
        (args.out / f"{tag}.log").write_text(text)
        if "[CRASH]" in text:
            return None, "crash (see the log)"
        warped = has_warp(scene)
        rows = parse(text, run_id, first, args.windows, args.after_warp if warped else None)
        if len(rows) >= args.windows:
            return rows, ""
        if warped and not WARP.search(text):
            err = "no 'warp:' line in the log: the scene was never entered (nothing measured)"
            continue
        err = f"only {len(rows)} windows ({(r.stdout + r.stderr).strip().splitlines()[-1:] or ['?']})"
    return None, err


def table(results, configs, scenes):
    out = ["| scene | config | frame ms | core-0 busy ms | work ms | wait ms | gpu ms | render ms | frame min-max | windows | "
           "shown/60 vb | repeats | dropped | latency ms (max) | pace gpu ms | game wake ms (max) | game late >1 ms/60 | "
           "render wake ms (max) | render late >1 ms/60 | split core-2 ms (game wait) |",
           "|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|"]
    for scene in scenes:
        for cfg in configs:
            res = results.get(f"{scene}/{cfg}")
            if not res or not res.get("rows"):
                out.append(f"| {scene} | {cfg} | - | - | - | - | - | - | - | {res['note'] if res else 'not run'} | | | | | | | | | |")
                continue
            rows = res["rows"]
            fr = [r["frame"] for r in rows]
            pr = [r for r in rows if "shown" in r]
            pace = (f"{mean(pr, 'shown'):.1f} | {mean(pr, 'repeats'):.1f} | {mean(pr, 'dropped'):.1f} | "
                    f"{mean(pr, 'lat'):.1f} ({max(r['latmax'] for r in pr):.1f})") if pr else "- | - | - | -"
            pg = [r["pgpu"] for r in rows if "pgpu" in r]
            pace += f" | {sum(pg) / len(pg):.1f}" if pg else " | -"
            wk = [r for r in rows if "wgavg" in r]
            pace += (f" | {mean(wk, 'wgavg'):.2f} ({max(r['wgmax'] for r in wk):.2f}) | {mean(wk, 'wglate'):.1f} | "
                     f"{mean(wk, 'wravg'):.2f} ({max(r['wrmax'] for r in wk):.2f}) | {mean(wk, 'wrlate'):.1f}"
                     if wk else " | - | - | - | -")
            wr = [r for r in rows if "work" in r]
            new = " | ".join(f"{mean(wr, k):.1f}" for k in ("work", "wait", "gpu")) if wr else "- | - | -"
            sp = [r for r in rows if "dec" in r]
            spl = f"{mean(sp, 'dec'):.1f} ({mean(sp, 'swait'):.1f})" if sp else "-"
            out.append(f"| {scene} | {cfg} | {mean(rows, 'frame'):.1f} | {mean(rows, 'busy'):.1f} | {new} | "
                       f"{mean(rows, 'render'):.1f} | {min(fr):.1f}-{max(fr):.1f} | {len(rows)} | {pace} | {spl} |")
    return "\n".join(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ip", default=os.environ.get("N3DS_IP"), help="console (or 127.0.0.1) address; default $N3DS_IP")
    ap.add_argument("--port", type=int, default=None, help="devupdate port (default 5050; an azahar-session gives its own)")
    ap.add_argument("--scenes", default=TEN, help=f"comma list from: {', '.join(SCENES)} (default: the ten)")
    ap.add_argument("--configs", default="D", help=f"comma list from: {', '.join(CONFIGS)} (default D; 'list' prints "
                    "the switches of every config)")
    ap.add_argument("--settle", type=int, default=DEFAULT_SETTLE,
                    help="scenes with no warp (intro): first game frame a counted window may end at")
    ap.add_argument("--after-warp", type=int, default=180,
                    help="scenes with a warp: frames between the warp line's frame and the first counted window's start")
    ap.add_argument("--windows", type=int, default=3, help="windows counted per run")
    ap.add_argument("--timeout", type=float, default=300, help="seconds per run for the windows (after the connection)")
    ap.add_argument("--connect-timeout", type=float, default=120, help="seconds to retry the live log connection")
    ap.add_argument("--restart-wait", type=float, default=120, help="seconds to retry a refused restart (the title is still relaunching)")
    ap.add_argument("--attempts", type=int, default=2, help="restarts per run when it fails")
    ap.add_argument("--out", type=Path, default=OUT, help="folder for the table, the JSON and the logs")
    ap.add_argument("--dry-run", action="store_true", help="print the commands; touch nothing")
    args = ap.parse_args()
    if args.configs == "list":
        for name, sw in CONFIGS.items():
            print(f"{name:9} {sw or '(defaults)'}")
        print("aliases:  " + ", ".join(f"{k}={v}" for k, v in ALIASES.items()))
        return 0
    scenes = args.scenes.split(",")
    configs, bad_cfg = resolve(args.configs.split(","))
    bad = [s for s in scenes if s not in SCENES] + bad_cfg
    if bad:
        print(f"hw_baseline: unknown: {', '.join(bad)}", file=sys.stderr)
        return 2
    if not args.ip and not args.dry_run:
        print("hw_baseline: set N3DS_IP or pass --ip", file=sys.stderr)
        return 2
    args.ip = args.ip or "$N3DS_IP"
    first = aligned_settle(args.settle, WINDOW)
    last_frame = first + (args.windows - 1) * WINDOW
    if args.dry_run:
        print(f"# {len(scenes) * len(configs)} runs; {args.windows} windows starting {args.after_warp} frames after "
              f"the warp line (no warp: ending at frames {first}..{last_frame}); each run: restart, then attach to "
              "the live log")
        for scene in scenes:
            for cfg in configs:
                sw, restart, attach = commands(args, scene, cfg, "<id>", last_frame)
                print(f"\n# {scene} / {cfg}")
                print(shlex.join(restart).replace("'$N3DS_IP'", '"$N3DS_IP"'))
                print(shlex.join(attach).replace("'$N3DS_IP'", '"$N3DS_IP"'))
        return 0
    args.out.mkdir(parents=True, exist_ok=True)
    results = {}
    for scene in scenes:
        for cfg in configs:
            print(f"hw_baseline: {scene} / {cfg} ...", flush=True)
            rows, note = run_one(args, scene, cfg, last_frame, first)
            results[f"{scene}/{cfg}"] = {"rows": rows, "note": note}
            if rows:
                print(f"hw_baseline:   frame {mean(rows, 'frame'):.1f} ms, busy {mean(rows, 'busy'):.1f}, "
                      f"render {mean(rows, 'render'):.1f} ({len(rows)} windows)", flush=True)
            else:
                print(f"hw_baseline:   FAILED: {note}", flush=True)
            (args.out / "results.json").write_text(json.dumps(results, indent=1))
            (args.out / "baseline.md").write_text(table(results, configs, scenes) + "\n")
    print()
    print(table(results, configs, scenes))
    return 0 if all(r["rows"] for r in results.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
