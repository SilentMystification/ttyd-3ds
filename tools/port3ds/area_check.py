#!/usr/bin/env python3
"""Load check of the "areas" scene list (gx_perf_ab.py: one map of each area, a battle in a few) in Azahar.

    tools/port3ds/area_check.py                       # every scene of the list, one Azahar at a time
    tools/port3ds/area_check.py --scenes nok_00,gon_01 --frames 120

Each scene is one run_azahar.py with its switches (map= warps straight to the map since the direct boot) and
gxthreadstats=60, stopped when the log shows the `warp:` line and then enough window lines to reach --frames game
frames past it. Result per scene: ok, crash (a [CRASH] line, or run_azahar failed on a fault), stall (no log growth)
or timeout; with the warp frame and the map the game reports at the end. Results: build/area-check/results.json.
"""
import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gx_perf_ab import AREAS, SCENES  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "build" / "area-check"
WARP = re.compile(r"warp: (\S+) [^\n]*\(switch\) at game frame (\d+)")


def check(scene, args):
    last = OUT / scene
    sw = f"{SCENES[scene]} gxthreadstats=60 {args.switches}".strip()
    n = -(-args.frames // 60) + 1  # window lines after the warp line
    until = rf"warp: \S+ [^\n]*at game frame \d+(?:[\s\S]*?gxthread \d frame \d+:){{{n}}}"
    cmd = [sys.executable, str(ROOT / "tools/port3ds/run_azahar.py"), "--build", str(args.build), "--log",
           "3ds/ttyd/latest.log", "--switches", sw, "--until", until, "--long", str(args.long), "--stall", "60",
           "--last", str(last)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    log = last / "game_log.txt"
    text = log.read_text(errors="replace") if log.exists() else ""
    wm = WARP.search(text)
    tail = (r.stdout + r.stderr).strip().splitlines()[-1:] or [""]
    crash = [ln for ln in text.splitlines() if "[CRASH]" in ln]
    if r.returncode == 0 and wm:
        res = "ok"
    elif crash or "fault" in tail[0].lower() or "crash" in tail[0].lower():
        res = "crash"
    elif "stall" in tail[0].lower():
        res = "stall"
    else:
        res = "timeout" if "timeout" in tail[0].lower() else "fail"
    return {"result": res, "warp_frame": int(wm.group(2)) if wm else None, "detail": (crash[:1] or tail)[0].strip()[:200]}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", type=Path, default=ROOT / "build/3ds/game-dev/ttyd.3dsx")
    ap.add_argument("--scenes", default="areas", help="comma-separated scene names (default: the areas list)")
    ap.add_argument("--frames", type=int, default=120, help="game frames to run past the warp")
    ap.add_argument("--switches", default="", help="more game switches for every scene")
    ap.add_argument("--long", type=float, default=100, help="run_azahar.py limit per run in seconds")
    args = ap.parse_args()
    scenes = [x for s in args.scenes.split(",") for x in (AREAS if s == "areas" else [s])]
    OUT.mkdir(parents=True, exist_ok=True)
    results = {}
    for sc in scenes:
        if sc not in SCENES:
            print(f"{sc}: unknown scene")
            continue
        results[sc] = check(sc, args)
        r = results[sc]
        print(f"{sc:10} {r['result']:8} warp at {r['warp_frame']}  {'' if r['result'] == 'ok' else r['detail']}", flush=True)
    (OUT / "results.json").write_text(json.dumps(results, indent=1, sort_keys=False))
    bad = [k for k, v in results.items() if v["result"] != "ok"]
    print(f"area_check: {len(results) - len(bad)} of {len(results)} ok" + (f"; not ok: {', '.join(bad)}" if bad else ""))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
