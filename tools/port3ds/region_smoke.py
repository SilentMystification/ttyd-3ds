#!/usr/bin/env python3
"""Region smoke test: boot each region's dev build in Azahar and print a pass/fail table.

    tools/port3ds/region_smoke.py                      # JP and PAL (builds must exist)
    tools/port3ds/region_smoke.py --regions US,JP,PAL --build
    tools/port3ds/region_smoke.py --regions PAL --scenes title,lang_de,hz50

For each region it runs, one Azahar at a time, each run under a minute:
  title      boot to the title screen (mash A through the cards), frame 800
  field      map=gor_01 story=30, frame 800, shots at frames 780 to 785
  battle     map=gon_02 story=30 battle=1 btlauto=perfect
  fonttest   JP only: fonttest=sjis (draws slowly, so up to 120 s); needs the system font
  lang_de    PAL only: lang=de on gor_01 (German text)
  hz50       PAL only: hz=50 on gor_01 (log: "EURGB60: 50 Hz")
  wrongdisc  the build with another region's disc must stop with "This build is for" or "No disc image for"

The discs are found by header in iso/ (tools/port3ds/discfind.py), so any file name works.
A region whose disc is missing shows SKIP. Each region has its own Azahar profile in
build/region-smoke/<region>/ (the disc is linked in once). Shots are saved as PNG in
build/region-smoke/<region>/<scene>/ with the game and Azahar logs; open one per scene and
check the language and that there is no garbage.

Exit status: 0 when no scene failed, 1 otherwise.
"""

import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
TOOLS = REPO / "tools" / "port3ds"
OUT = REPO / "build" / "region-smoke"

sys.path.insert(0, str(TOOLS))
from PIL import Image  # noqa: E402

REGIONS = {
    "US": ("G8ME01", "game", []),
    "JP": ("G8MJ01", "game_jp", ["-DREGION=JP"]),
    "PAL": ("G8MP01", "game_pal", ["-DREGION=PAL"]),
}
WRONG_DISC = {"US": "JP", "JP": "US", "PAL": "US"}

# PAL boots about 250 frames later (the 50/60 Hz prompt; with hz=50 and 60 Hz the start-up ends at
# different frames), so its scenes run to a later frame.
SHIFT = {"US": 0, "JP": 0, "PAL": 250}


def scenes(region):
    """(name, regions, switches, run_azahar args, extra log regex that must match)"""
    d = SHIFT[region]
    # Direct boot: the warp comes at game frame about 140-250 (PAL later), so frames after the warp
    # (warprel) are used for the shots; the run stops at an absolute frame past warp + 120.
    f = 100
    field = f"map=gor_01 story=30 warprel mash=30 shotfrom={f} shots=1 shotmax=6"
    fa = ["--frames", str(450 + d)]
    return [
        ("title", "US JP PAL", "mash=30 shots=100 shotmax=%d" % (10 + d // 100), ["--frames", str(800 + d)], None),
        ("field", "US JP PAL", field, fa, None),
        ("battle", "US JP PAL", "map=gon_02 story=30 warprel battle=1 btlauto=perfect mash=30 shots=60 shotmax=8",
         ["--frames", str(800 + d)], None),
        ("fonttest", "JP", "fonttest=sjis mash=30 shotfrom=520 shots=1 shotmax=3", ["--frames", "540", "--long", "150"],
         r"fonttest: SJIS font loaded"),
        ("lang_de", "PAL", "lang=de " + field, fa, None),
        ("hz50", "PAL", "hz=50 " + field, fa, r"EURGB60: 50 Hz"),
    ]


def build_dir(region, dev=True):
    return REPO / "build" / "3ds" / (REGIONS[region][1] + ("-dev" if dev else ""))


def run_scene(region, scene, switches, args, extra, build, disc_version, profile, outdir, expect=None):
    outdir.mkdir(parents=True, exist_ok=True)
    sdmc = profile / "data" / "azahar-emu" / "sdmc" / "3ds" / "ttyd"
    shutil.rmtree(sdmc / "shots", ignore_errors=True)
    cmd = [sys.executable, str(TOOLS / "run_azahar.py"), "--build", str(build), "--disc-version", disc_version,
           "--switches", switches, "--profile", str(profile), "--last", str(outdir)] + ([] if ("--timeout" in args or "--long" in args) else ["--long", "150"]) + args
    if expect:
        cmd += ["--until", expect]
    r = subprocess.run(cmd, capture_output=True, text=True, cwd=REPO)
    tail = (r.stdout + r.stderr).strip().splitlines()
    note = tail[-1] if tail else ""
    log = outdir / "game_log.txt"
    text = log.read_text(errors="replace") if log.exists() else ""
    ok = r.returncode == 0
    if "[CRASH]" in text and not expect:
        ok = False
        note = "crash: " + next(l for l in text.splitlines() if "[CRASH]" in l)[:120]
    if ok and extra and not re.search(extra, text):
        ok = False
        note = f"log line missing: {extra}"
    shots = []
    for p in sorted((sdmc / "shots").glob("*.ppm")) if (sdmc / "shots").is_dir() else []:
        dest = outdir / (p.stem + ".png")
        try:
            Image.open(p).save(dest)
        except Exception:
            continue  # a shot cut off when the run ended
        shots.append(dest)
    return ok, note, shots, text


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--regions", default="JP,PAL", help="comma list of US, JP, PAL (default JP,PAL)")
    ap.add_argument("--scenes", default="", help="comma list of scene names (default: all that apply, with wrongdisc)")
    ap.add_argument("--build", action="store_true", help="build each region's dev build first (build.sh --dev --no-cia)")
    args = ap.parse_args()

    regions = [r.strip().upper() for r in args.regions.split(",") if r.strip()]
    for r in regions:
        if r not in REGIONS:
            sys.exit(f"unknown region {r}")
    want = [s for s in args.scenes.split(",") if s]
    rows = []
    for region in regions:
        version = REGIONS[region][0]
        if args.build:
            print(f"== build {region}", flush=True)
            b = subprocess.run([str(TOOLS / "build.sh"), "--dev", "--no-cia", "."] + REGIONS[region][2], cwd=REPO,
                               capture_output=True, text=True)
            if b.returncode != 0:
                print(b.stdout[-3000:], b.stderr[-3000:])
                rows.append((region, "build", "FAIL", "build.sh failed", ""))
                continue
        build = build_dir(region) / "ttyd.3dsx"
        if not build.exists():
            rows.append((region, "build", "FAIL", f"{build} missing (use --build)", ""))
            continue
        profile = OUT / region / "profile"
        for name, regs, switches, rargs, extra in scenes(region):
            if region not in regs.split() or (want and name not in want):
                continue
            print(f"== {region} {name}", flush=True)
            ok, note, shots, _ = run_scene(region, name, switches, rargs, extra, build, version, profile,
                                           OUT / region / name)
            rows.append((region, name, "PASS" if ok else "FAIL", note, str(shots[-1]) if shots else ""))
        if not want or "wrongdisc" in want:
            other = WRONG_DISC[region]
            print(f"== {region} wrongdisc ({REGIONS[other][0]} disc)", flush=True)
            ok, note, _, _ = run_scene(region, "wrongdisc", "", ["--timeout", "40"], None, build,
                                       REGIONS[other][0], OUT / region / "profile_wrong",
                                       OUT / region / "wrongdisc", expect="This build is for|No disc image for")
            rows.append((region, f"wrongdisc({other})", "PASS" if ok else "FAIL", note, ""))

    w = max([len(r[1]) for r in rows] + [5])
    print()
    print(f"{'region':6} {'scene':{w}} result  note / last shot")
    for region, scene, res, note, shot in rows:
        print(f"{region:6} {scene:{w}} {res:6}  {note}" + (f"\n{'':{7 + w + 8}}{shot}" if shot else ""))
    sys.exit(1 if any(r[2] == "FAIL" for r in rows) else 0)


if __name__ == "__main__":
    main()
