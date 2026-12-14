#!/usr/bin/env python3
"""Same-build A/B of GX switches over a set of scenes, in Azahar.

    tools/port3ds/gx_perf_ab.py --a "" --b "gxone=1 gxchunk=1" --scenes gor_01,hei_01
    tools/port3ds/gx_perf_ab.py --a "gxone=1 gxchunk=1" --b "gxone=1 gxchunk=1 gximmfl=1"

Base every A/B on today's defaults (D); the console configs are in hw_baseline.py.

Only `gxthreadstats=60` is passed: the expensive timers (mapcost=1, gametime=1, c3dcensus=1, fogcount=1) stay off so busy is clean.

Each run is one run_azahar.py (one Azahar at a time, through its slot lock) with
`<scene switches> <config> gxthreadstats=60`, stopped when the `gxthread N frame
<to + 1>:` line appears. The `gxthread` lines of the windows that end in
(from, to + 1] are averaged: frame, core-0 busy, fence wait and
render ms (render minus its vblank wait), and with gxsplit=1 the decode thread's ms on core 2 (dec) and the game
thread's sleeps in its waits (wait; `gxthread   split` line). Azahar's times are ratios between two
runs of one build, not console times (docs/archive/PORT_3DS_60FPS.md).

Windows are counted from the warp: the log line `warp: <map> ... at game frame W`
(map= goes straight to the map since the direct boot, W about 170-250 in Azahar;
it was 595 through the logos). --from and --to are frames AFTER the warp
(default 120 and 240); scripted input (`padscript`) starts at the warp too
(switch `warprel`). `--abs` keeps the old absolute windows (--from 721 --to 840,
the old scenes) for a build without the direct boot or an old log.

A run takes 10-40 s of wall time, more than run_azahar.py's 60 s default can
cover for slow scenes: --long is passed (default 100 s).
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

# Scenes with a map= warp. Input scripts count from the warp (`warprel`); the old absolute-frame forms are in
# ABS_SCENES (--abs), where the warp was at frame 595.
SCENES = {
    "gor_01": "map=gor_01 story=30",
    "gor_00": "map=gor_00 story=30",
    "gon_02": "map=gon_02 story=30",
    "aaa_00": "map=aaa_00",
    "tik_01": "map=tik_01 story=30",
    "hei_01": "map=hei_01 story=30",
    "jin_00": "map=jin_00 story=30",
    "battle": "map=gon_02 story=30 battle=1 btlauto=perfect",
    "eki_00": "map=eki_00 story=30",
    "usu_00": "map=usu_00 story=30",
    "pik_00": "map=pik_00 story=30",
    "win_00": "map=win_00 story=30",
    # Mario walks in the measured window (docs/PORT_3DS_60FPS_PATH.md, "Mario and partner hot spots")
    "walk": "map=gor_01 story=30 warprel padscript=wait*195" + ",cr*50,cl*50" * 4,
    "pause": "map=gor_01 story=30 warprel padscript=wait*105,start*3",
    # the new-game prologue on aaa_00 (room-to-map crossfade, page curl at ~3880-4120, logo/ocean ~4300-5100, ship ~6400-8300):
    # A from frame 1450, 3 frames of A every 60 (docs/PORT_3DS_TESTING.md, "Prologue scene")
    "prologue": "map=aaa_00,prologue warprel padscript=wait*855" + ",a*3,wait*57" * 100,
    "intro": "",  # no map: the boot and title as the player sees them (fastboot presses A through the logos)
}
# The "areas" list (--scenes areas): one map of each area of the game, with the story value and partner that load it
# (story points of tools/port3ds/story_points.json, the game's own story table; story=30 where the map loads at any
# story), then a battle in a few areas. Scene names are the map ids (battles: btl_<map>).
AREAS_SCENES = {
    "nok_00": "map=nok_00 story=25",                      # Petalburg
    "gon_01": "map=gon_01 story=34 party=2",              # Hooktail Castle
    "mri_04": "map=mri_04 story=90 party=5",              # The Great Tree
    "tou_05": "map=tou_05 story=129",                     # Glitzville
    "tou_03": "map=tou_03 story=132",                     # the Glitz Pit arena (the tou2 REL)
    "gra_06": "map=gra_06 story=192",                     # Twilight Trail
    "jin_04": "map=jin_04 story=199",                     # Creepy Steeple
    "muj_00": "map=muj_00 story=231",                     # Keelhaul Key
    "dou_00": "map=dou_00 story=242 party=3",             # Pirate's Grotto
    "rsh_01_a": "map=rsh_01_a story=332",                 # Excess Express
    "hom_00": "map=hom_00 story=309",                     # Riverside Station platform
    "bom_01": "map=bom_01 story=352",                     # Fahr Outpost
    "aji_00": "map=aji_00 story=360",                     # X-Naut Fortress
    "moo_00": "map=moo_00 story=357",                     # the Moon
    "las_05": "map=las_05 story=382",                     # Palace of Shadow
    "jon_00": "map=jon_00 story=30",                      # Pit of 100 Trials
    "kpa_00": "map=kpa_00 story=59 party=0",              # Bowser's castle
    "btl_hei_01": "map=hei_01 story=30 battle=1 btlauto=perfect",   # Petal Meadows battle
    "btl_tik_01": "map=tik_01 story=30 battle=1 btlauto=perfect",   # Rogueport Sewers battle
    "btl_win_00": "map=win_00 story=30 battle=1 btlauto=perfect",   # Boggly Woods battle
    "btl_usu_00": "map=usu_00 story=179 battle=1 btlauto=perfect",  # Twilight Town battle
    "btl_pik_00": "map=pik_00 story=30 battle=1 btlauto=perfect",   # Poshley Heights battle
}
SCENES.update(AREAS_SCENES)
AREAS = ["gor_01", "tik_01", "hei_01", "nok_00", "gon_01", "win_00", "mri_04", "tou_05", "tou_03", "usu_00", "gra_06",
         "jin_00", "jin_04", "muj_00", "dou_00", "pik_00", "rsh_01_a", "eki_00", "hom_00", "bom_01", "aji_00", "moo_00",
         "las_05", "jon_00", "kpa_00", "aaa_00",
         "battle", "btl_hei_01", "btl_tik_01", "btl_win_00", "btl_usu_00", "btl_pik_00"]
ABS_SCENES = dict(SCENES)
ABS_SCENES.update({
    "walk": "map=gor_01 story=30 padscript=wait*790" + ",cr*50,cl*50" * 4,
    "pause": "map=gor_01 story=30 padscript=wait*700,start*3",
    "prologue": "map=aaa_00,prologue padscript=wait*1450" + ",a*3,wait*57" * 100,
})
TEN = "gor_01,gon_02,aaa_00,tik_01,hei_01,jin_00,battle,eki_00,usu_00,pik_00"

LINE = re.compile(r"gxthread (\d) frame (\d+): game us: frame (\d+) busy (\d+) fences (\d+) idle (\d+) \| "
                  r"(?:translator \d+ \(copydisp \d+\) )?render (\d+)")  # the translator field since the core split
RENDER = re.compile(r"gxthread   render \(last frame\): (\d+) us, (\d+) of them")
# gxsplit=1 (docs/archive/PORT_3DS_CORESPLIT.md, S6): the line just after the gxthread line; busy = the decode thread on core 2
SPLIT = re.compile(r"gxthread   split frame (\d+): busy (\d+)(?: spin \d+)? wait (\d+) syncs (\d+) fences (\d+) full (\d+) sleeps (\d+) "
                   r"events (\d+) kb (\d+)(?: fullus (\d+) refkb (\d+))?")
WARP = re.compile(r"warp: \S+ [^\n]*\(switch\) at game frame (\d+)")
BATCH = re.compile(r"gxbatch frame (\d+): per frame (\d+) opens drawing (\d+) lists")


def run(scene, config, args, tag):
    last = ROOT / "build" / f"azahar-ab-{tag}"
    sw = f"{(ABS_SCENES if args.abs else SCENES)[scene]} {config} gxthreadstats=60".replace("  ", " ")
    if args.abs or not SCENES[scene]:
        until = rf"gxthread \d frame {args.to + 1}:"
    else:  # the warp line, then enough window lines to reach `to` frames past it
        until = rf"warp: \S+ [^\n]*at game frame \d+(?:[\s\S]*?gxthread \d frame \d+:){{{-(-(args.to + 1) // 60) + 1}}}"
    cmd = [str(ROOT / "tools/port3ds/run_azahar.py"), "--build", str(args.build), "--log", "3ds/ttyd/latest.log",
           "--switches", sw, "--until", until, "--long", str(args.long),
           "--last", str(last)]
    if args.allow_hw_faults:
        cmd.append("--allow-hw-faults")
    r = subprocess.run(cmd, capture_output=True, text=True)
    log = last / "game_log.txt"
    text = log.read_text(errors="replace") if log.exists() else ""
    rows, render, batch, split = [], [], [], []
    lines = text.splitlines()
    wm = WARP.search(text)
    off = 0 if args.abs or not SCENES[scene] or wm is None else int(wm.group(1))  # frames before the window origin
    for i, ln in enumerate(lines):
        m = LINE.search(ln)
        if m and off + args.frm < int(m.group(2)) <= off + args.to + 1:
            rows.append([int(x) for x in m.groups()[2:]])
            for nxt in lines[i + 1:i + 3]:
                rm = RENDER.search(nxt)
                if rm:
                    render.append(int(rm.group(1)) - int(rm.group(2)))
                sm = SPLIT.search(nxt)
                if sm:
                    split.append((int(sm.group(2)), int(sm.group(3)), int(sm.group(6)), int(sm.group(9)),
                                  int(sm.group(10) or 0), int(sm.group(11) or 0)))
        bm = BATCH.search(ln)
        if bm and off + args.frm < int(bm.group(1)) <= off + args.to + 1:
            batch.append((int(bm.group(2)), int(bm.group(3))))
    if not args.abs and SCENES[scene] and wm is None:
        return None, "no 'warp:' line in the log"
    if r.returncode != 0 or not rows:
        tail = (r.stdout + r.stderr).strip().splitlines()[-1:] or ["?"]
        return None, f"run failed ({tail[0]})"
    n = len(rows)
    avg = [sum(c) / n / 1000.0 for c in zip(*rows)]
    out = {"frame": avg[0], "busy": avg[1], "fence": avg[2],
           "render": (sum(render) / len(render) / 1000.0) if render else avg[4], "windows": n,
           "dec": sum(x[0] for x in split) / len(split) / 1000.0 if split else 0.0,
           "wait": sum(x[1] for x in split) / len(split) / 1000.0 if split else 0.0,
           # ring KB per frame, ring-full waits per frame, ms the game thread waited for ring room, KB sent by reference
           "kb": sum(x[3] for x in split) / len(split) if split else 0.0,
           "full": sum(x[2] for x in split) / len(split) if split else 0.0,
           "fullms": sum(x[4] for x in split) / len(split) / 1000.0 if split else 0.0,
           "refkb": sum(x[5] for x in split) / len(split) if split else 0.0}
    note = ""
    if batch:
        note = f"batches {batch[-1][0]} drawing {batch[-1][1]} lists/frame"
    return out, note


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", type=Path, default=ROOT / "build/3ds/game/ttyd.cia")
    ap.add_argument("--a", required=True, help="switches of configuration A (may be empty)")
    ap.add_argument("--b", default=None, help="switches of configuration B (omit to measure A alone)")
    ap.add_argument("--scenes", default=TEN, help=f"comma-separated, from: {', '.join(SCENES)}; `areas` is the "
                    "one-map-per-area list")
    ap.add_argument("--from", dest="frm", type=int, default=None,
                    help="windows after this many game frames past the warp count (default 120; with --abs: absolute frame 721)")
    ap.add_argument("--to", type=int, default=None,
                    help="last game frame measured, past the warp (default 240; with --abs: absolute frame 840)")
    ap.add_argument("--abs", action="store_true", help="absolute game frames and the old absolute-frame scenes (the warp was at 595)")
    ap.add_argument("--long", type=float, default=100, help="run_azahar.py limit per run in seconds")
    ap.add_argument("--allow-hw-faults", action="store_true",
                    help="pass --allow-hw-faults to run_azahar.py (Azahar fault lines do not fail a run)")
    ap.add_argument("--repeat", type=int, default=1, help="runs per cell (the minimum busy time is kept)")
    args = ap.parse_args()
    if args.frm is None:
        args.frm = 721 if args.abs else 120
    if args.to is None:
        args.to = 840 if args.abs else 240
    configs = [("A", args.a)] + ([("B", args.b)] if args.b is not None else [])
    print(f"A: '{args.a}'" + (f"\nB: '{args.b}'" if args.b is not None else ""))
    print(f"windows ending in frames {args.frm + 1}..{args.to + 1}{'' if args.abs else ' after the warp'}; ms per frame (Azahar)")
    print(f"{'scene':8} {'cfg':3} {'frame':>7} {'busy':>7} {'fence':>7} {'render':>7} {'dec':>7} {'wait':>7} {'ringKB':>7} {'full':>6} {'fullms':>7} {'refKB':>6}  note")
    bad = 0
    for scene in ",".join(AREAS if x == "areas" else x for x in args.scenes.split(",")).split(","):
        if scene not in SCENES:
            print(f"{scene}: unknown scene")
            bad = 1
            continue
        for name, cfg in configs:
            best, note = None, ""
            for k in range(args.repeat):
                res, n = run(scene, cfg, args, f"{name.lower()}")
                if res is not None and (best is None or res["busy"] < best["busy"]):
                    best, note = res, n
                elif res is None:
                    note = n
            if best is None:
                print(f"{scene:8} {name:3} {note}")
                bad = 1
                continue
            print(f"{scene:8} {name:3} {best['frame']:7.1f} {best['busy']:7.1f} {best['fence']:7.1f} "
                  f"{best['render']:7.1f} {best['dec']:7.1f} {best['wait']:7.1f} {best['kb']:7.0f} {best['full']:6.0f} "
                  f"{best['fullms']:7.2f} {best['refkb']:6.0f}  {note}", flush=True)
    return bad


if __name__ == "__main__":
    sys.exit(main())
