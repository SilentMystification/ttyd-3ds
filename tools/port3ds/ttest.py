#!/usr/bin/env python3
"""ttest: the test procedures of the 3DS port, as profiles. Azahar first; the console through session manifests.

    tools/port3ds/ttest.py smoke                          # a few maps and one battle: the quick check of any change
    tools/port3ds/ttest.py map gor_01 [--path loop] [--frames 120]
    tools/port3ds/ttest.py path --list | --show gor_01    # the path library (tools/port3ds/paths/*.json)
    tools/port3ds/ttest.py maps --areas [--resume]        # one map of each area (gx_perf_ab.AREAS), load + path
    tools/port3ds/ttest.py maps --list                    # the maps of the disc
    tools/port3ds/ttest.py maps --all                     # every map (map_sweep.py; only for milestones)
    tools/port3ds/ttest.py battles --enemies kuriboo,nokonoko [--turns 6]
    tools/port3ds/ttest.py battles --list                 # every enemy kind, its moves and the battle that has it
    tools/port3ds/ttest.py battles --all                  # every enemy kind of the battle tables, every move forced
    tools/port3ds/ttest.py <profile> ... --console FILE   # the same runs as a session manifest (no Azahar run)

The owner's rules (docs/PORT_3DS_TESTING.md, "Test procedures"): most tests are a few seconds on one map (`map`); complex
scenes and battles get a little more; the whole map walk only before milestones. Every change goes to Azahar first, then
to the console once it is verified there.

Verdicts per run: ok, crash (a [CRASH] line or a hardware-fault line of Azahar), hang (no log growth: run_azahar's
stall), timeout, fail (the run ended without the expected lines). Results, logs and screenshots go to build/ttest/<profile>/
(results.json, <run>/game_log.txt, <run>/shots/*.png). Exit status 0 only when every run is ok.

Maps: `map=<id>` direct boot, the story and partner of the scene list (gx_perf_ab.SCENES, else story=30), `determ` when a
path runs (repeatable), `warprel` so the path and the shots count from the warp, `gxthreadstats=60` (one line every 60
frames: the run ends --frames frames after the warp). Shots every 60 frames after the warp.

Battles: battle=<setup indexes of the area's table> on a host map of the area, btlauto=perfect (Mario: jump, hammer and
partner moves in turn) and btlforce=1: each enemy action's first random draw sweeps the AI's choices, enemies keep their HP,
the battle ends after --turns turns (port3ds/game/test_battle.c). The game logs every move (`btlmove:`); the weapon address
is named from the ELF's symbols and compared with the weapons each unit's script uses (rels/*/src/unit/unit_*.c).
"""
import argparse
import glob
import json
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
from gx_perf_ab import AREAS, SCENES  # noqa: E402

PATHS = HERE / "paths"
OUT = ROOT / "build/ttest"
SDMC = ROOT / "build/azahar-profile/data/azahar-emu/sdmc"
DEFAULT_BUILD = ROOT / "build/3ds/game-dev/ttyd.3dsx"
SHOT_EVERY = 60
WARP = re.compile(r"warp: (\S+) [^\n]*\(switch\) at game frame (\d+)")

# Host map of each battle area: a map with an NPC to stand in for the enemy, and the story/partner that load it.
HOSTS = {
    "gor": "map=gor_01 story=30", "tik": "map=tik_01 story=30", "hei": "map=hei_01 story=30",
    "nok": "map=nok_00 story=25", "gon": "map=gon_02 story=30", "win": "map=win_00 story=30",
    "mri": "map=mri_04 story=90 party=5", "tou": "map=tou_03 story=132", "gra": "map=gra_06 story=192",
    "jin": "map=jin_04 story=199", "muj": "map=muj_00 story=231", "dou": "map=dou_00 story=242 party=3",
    "rsh": "map=rsh_01_a story=332", "eki": "map=eki_00 story=30", "bom": "map=bom_01 story=352",
    "aji": "map=aji_00 story=360", "moo": "map=moo_00 story=357", "las": "map=las_05 story=382",
    "jon": "map=jon_00 story=30", "pik": "map=pik_00 story=30",
}
# Mario's and the partner's menu keys per command-menu opening (test_battle.c btlmoves): Mario jump, partner move 1,
# Mario hammer, partner move 2; then again.
# sr: stick right, the next action of the wheel (Jump -> Hammer); sd: stick down, the next move of a list;
# w: one step (btlstep frames) without a key while a menu opens
BTLMOVES = ",".join(["a", "a", "w.w.sr.w.a.w.a", "w.a.w.w.sd.w.a"] * 6)  # 205 chars: btlmoves= takes 255
SMOKE_MAPS = [("gor_01", "loop"), ("nok_00", None), ("tik_01", None)]
SMOKE_BATTLE = ["kuriboo"]


# ---------------------------------------------------------------- paths

def load_path_file(m):
    p = PATHS / f"{m}.json"
    return json.loads(p.read_text()) if p.is_file() else None


def get_path(m, name):
    """The padscript of path `name` on map m: the map's own file, else the shared _default.json."""
    for src in (load_path_file(m), load_path_file("_default")):
        if src and name in src.get("paths", {}):
            return ",".join(src["paths"][name]["steps"])
    raise SystemExit(f"ttest: no path {name!r} for {m} (tools/port3ds/paths/{m}.json or _default.json)")


def default_path(m):
    src = load_path_file(m) or load_path_file("_default")
    return src.get("default")


def path_frames(script):
    n = 0
    for step in script.split(","):
        k = step.rsplit("*", 1)
        n += int(k[1]) if len(k) == 2 and k[1].isdigit() else 1
    return n


# ---------------------------------------------------------------- one Azahar run

def scene_switches(m):
    return SCENES.get(m) if m in SCENES and SCENES[m].startswith(f"map={m}") else f"map={m} story=30"


def run_game(name, switches, until, args, long_s, outdir):
    """One run_azahar.py; returns (verdict, detail, log text). Shots are copied to outdir/shots."""
    last = outdir / name
    shutil.rmtree(last, ignore_errors=True)
    last.mkdir(parents=True, exist_ok=True)
    shots = SDMC / "3ds/ttyd/shots"
    shutil.rmtree(shots, ignore_errors=True)
    cmd = [sys.executable, str(HERE / "run_azahar.py"), "--build", str(args.build), "--log", "3ds/ttyd/latest.log",
           "--switches", switches, "--until", until, "--stall", str(args.stall), "--last", str(last)]
    cmd += ["--long", str(long_s)] if long_s > 60 else ["--timeout", str(long_s)]
    t0 = time.monotonic()
    r = subprocess.run(cmd, capture_output=True, text=True)
    out = (r.stdout + r.stderr).strip().splitlines()
    tail = out[-1] if out else ""
    log = last / "game_log.txt"
    text = log.read_text(errors="replace") if log.exists() else ""
    crash = [ln for ln in text.splitlines() if "[CRASH]" in ln]
    if r.returncode == 0:
        verdict, detail = "ok", ""
    elif crash or "hardware-fault" in tail or "crash" in tail.lower():
        verdict, detail = "crash", (crash[:1] or [tail])[0]
    elif "stall" in tail:
        verdict, detail = "hang", tail
    elif "timeout" in tail:
        verdict, detail = "timeout", tail
    else:
        verdict, detail = "fail", tail
    if shots.is_dir():
        (last / "shots").mkdir(exist_ok=True)
        for ppm in sorted(shots.glob("*.ppm")):
            try:
                from PIL import Image
                Image.open(ppm).save(last / "shots" / (ppm.stem + ".png"))
            except Exception:
                shutil.copy(ppm, last / "shots" / ppm.name)
    (last / "run.txt").write_text(" ".join(cmd) + "\n" + "\n".join(out) + "\n")
    return verdict, detail.strip()[:200], text, time.monotonic() - t0


# ---------------------------------------------------------------- map runs

def map_plan(m, path, frames, args):
    """(switches, until regex, long) of one map run."""
    sw = scene_switches(m)
    script = None
    if path != "none":
        name = default_path(m) if path in (None, "default") else path
        if name:
            script = get_path(m, name)
            frames = max(frames, path_frames(script) + 30)
    extra = ["warprel", "gxthreadstats=60", f"shots={SHOT_EVERY}", f"shotmax={frames // SHOT_EVERY + 1}"]
    if script:
        extra.append(f"padscript={script}")
        if not args.no_determ:
            extra.append("determ")
    sw = " ".join([sw] + extra + ([args.switches] if args.switches else []))
    n = -(-frames // 60) + 1
    until = rf"warp: \S+ [^\n]*at game frame \d+(?:[\s\S]*?gxthread \d frame \d+:){{{n}}}"
    # a limit, not the run time: Azahar does 5-15 game frames/s when other instances share the machine
    return sw, until, 60 + (frames + 400) // 5, script


def do_map(m, args, outdir, path=None, frames=None):
    sw, until, long_s, script = map_plan(m, path, frames or args.frames, args)
    verdict, detail, text, secs = run_game(m, sw, until, args, max(long_s, args.long), outdir)
    wm = WARP.search(text)
    if verdict == "ok" and not wm:
        verdict, detail = "fail", "no warp line"
    shots = sorted(str(p.relative_to(ROOT)) for p in (outdir / m / "shots").glob("*")) if (outdir / m / "shots").is_dir() else []
    return {"verdict": verdict, "detail": detail, "warp_frame": int(wm.group(2)) if wm else None, "seconds": round(secs),
            "path": bool(script), "shots": shots, "log": str((outdir / m / "game_log.txt").relative_to(ROOT))}


# ---------------------------------------------------------------- battle tables (from the decomp sources)

def parse_units():
    """kind name (btl_un_X) -> {"file": first unit file, "weapons": set of weapon symbols its scripts use}."""
    units = {}
    for f in sorted(glob.glob(str(ROOT / "rels/*/src/unit/unit_*.c"))):
        t = Path(f).read_text(errors="replace")
        m = re.search(r'^BattleUnitKind (unit_\w+) = \{\s*\n\s*[^,\n]+,\s*\n\s*"(btl_un_\w+)"', t, re.M)
        if not m:
            continue
        sym, kind = m.groups()
        w = set(re.findall(r"PTR\(&(weapon_\w+)\)", t))
        e = units.setdefault(kind, {"sym": sym, "files": [], "weapons": set()})
        e["files"].append(str(Path(f).relative_to(ROOT)))
        e["weapons"] |= w
    return units


def parse_setups():
    """area -> list of (index, setup name, [unit symbols of alliance 1 over all its groups])."""
    areas = {}
    for f in sorted(glob.glob(str(ROOT / "rels/*/src/**/battle_database_*.c"), recursive=True)):
        t = Path(f).read_text(errors="replace")
        parties = {}
        for name, body in re.findall(r"^BattleUnitSetup (\w+)\[\] = \{(.*?)^\};", t, re.M | re.S):
            parties[name] = [u for u, al in re.findall(r"&(unit_\w+), // unitKindParams\s*\n\s*(\d+), // alliance", body)
                             if al == "1"]
        groups = {name: parties.get(p, []) for name, p in
                  re.findall(r"^BattleGroupSetup (\w+) = \{\s*\n\s*\d+, // numEnemies\s*\n\s*(\w+), // enemyData", t, re.M)}
        sels = {name: [groups.get(g, []) for g in re.findall(r"&(btlgrp_\w+)", body)]
                for name, body in re.findall(r"^NpcBattleSelect (\w+)\[\] = \{(.*?)^\};", t, re.M | re.S)}
        for tbl, body in re.findall(r"^NpcSetupBattleInfo btlsetup_(\w+)_tbl\[\] = \{(.*?)^\};", t, re.M | re.S):
            rows = []
            for i, (nm, sel) in enumerate(re.findall(r'\{\s*\n\s*"([^"]*)", // name.*?(\w+|NULL), // select', body, re.S)):
                rows.append((i, nm, sels.get(sel, [])))  # the setup's groups (the game draws one by weight)
            areas[tbl] = rows
    return areas


def enemy_index():
    """kind -> info, plus the first (area, setup) that has it (areas in HOSTS order)."""
    units = parse_units()
    sym2kind = {v["sym"]: k for k, v in units.items()}
    setups = parse_setups()
    where = {}
    for area in HOSTS:
        for i, nm, grps in setups.get(area, []):
            for g, us in enumerate(grps):
                for u in us:
                    k = sym2kind.get(u)
                    if k and k not in where:
                        where[k] = (area, f"{i}.{g}", nm)  # battle=<setup>.<group> (test_gallery.c)
    return units, setups, sym2kind, where


def elf_weapons(elf):
    """address -> weapon_* symbol name, from the ELF's .symtab (32-bit little-endian)."""
    data = Path(elf).read_bytes()
    shoff, = struct.unpack_from("<I", data, 0x20)
    shentsize, shnum = struct.unpack_from("<HH", data, 0x2E)
    secs = [struct.unpack_from("<IIIIIIIIII", data, shoff + i * shentsize) for i in range(shnum)]
    out = {}
    for s in secs:
        if s[1] != 2:  # SHT_SYMTAB
            continue
        strtab = secs[s[6]]
        for o in range(s[4], s[4] + s[5], 16):
            nm, val = struct.unpack_from("<II", data, o)
            end = data.index(b"\0", strtab[4] + nm)
            name = data[strtab[4] + nm:end].decode(errors="replace")
            if name.startswith(("weapon_", "marioWeapon", "marioDefaultWeapon", "partyWeapon")):
                out[val] = name
    return out


# ---------------------------------------------------------------- profiles

def cmd_map(args):
    outdir = OUT / "map"
    args.path = args.path or "none"  # `map` stands still unless a path is named; `maps` walks each map's default
    if args.console:
        sw, until, _, _ = map_plan(args.map, args.path, args.frames, args)
        return write_manifest(args.console, [step(f"M.{args.map}", f"map {args.map}", sw, until, [f"warp: {args.map} "], 120)],
                              f"one map: {args.map}")
    r = do_map(args.map, args, outdir, args.path)
    return report({args.map: r}, outdir)


def cmd_path(args):
    if args.show:
        src = load_path_file(args.show)
        print(json.dumps(src or load_path_file("_default"), indent=1))
        return 0
    for p in sorted(PATHS.glob("*.json")):
        src = json.loads(p.read_text())
        print(f"{p.stem:10} default {src.get('default')!s:6} " +
              ", ".join(f"{k} ({path_frames(','.join(v['steps']))} frames)" for k, v in src.get("paths", {}).items()))
    return 0


def maps_list(args):
    sys.path.insert(0, str(HERE))
    import discfind
    import map_sweep
    return [m for m in map_sweep.disc_maps(discfind.default_iso()) if not m.startswith("stg")]


def cmd_maps(args):
    if args.list:
        print(" ".join(maps_list(args)))
        return 0
    if args.all:
        if args.console:
            raise SystemExit("ttest: maps --all --console: use console_session/allmaps.json (gen_areas.py)")
        return subprocess.call([sys.executable, str(HERE / "map_sweep.py"), "--build", str(args.build), "--story", "30"])
    todo = args.maps.split(",") if args.maps else [m for m in AREAS if not m.startswith("btl_") and m not in ("battle",
                                                                                                        "walk", "pause", "prologue", "intro")]
    if args.console:
        steps = []
        for m in todo:
            sw, until, _, _ = map_plan(m, args.path, args.frames, args)
            steps.append(step(f"M.{m}", f"map {m}", sw, until, [f"warp: {m} "], 150))
        return write_manifest(args.console, steps, f"maps: {len(todo)} maps, load + path")
    outdir = OUT / "maps"
    res_file = outdir / "results.json"
    results = json.loads(res_file.read_text()) if args.resume and res_file.is_file() else {}
    for m in todo:
        if args.resume and results.get(m, {}).get("verdict") == "ok":
            continue
        results[m] = do_map(m, args, outdir, args.path)
        print_row(m, results[m])
        outdir.mkdir(parents=True, exist_ok=True)
        res_file.write_text(json.dumps(results, indent=1))
    return report(results, outdir, printed=True)


def battle_plan(area, idxs, args, turns):
    host = HOSTS[area]
    sw = (f"{host} battle={','.join(str(i) for i in idxs)} battlewait=30 btlauto=perfect btlmoves={BTLMOVES} "
          f"btlshots=90,600")
    if not args.no_force:
        sw += f" btlforce=1 btlturns={turns}"
    if args.switches:
        sw += " " + args.switches
    if len(idxs) > 1:
        until = r"battle: done"
    else:
        until = r"battle: end result|battle: \S+ is not in area|battle: no NPC|chose no group|has no battle setup table"
    # a limit: one battle turn is about 1000 game frames, 70-120 s in a loaded Azahar
    long_s = min(1800, 120 + len(idxs) * (60 + 120 * turns))
    return sw, until, long_s


def area_turns(args, kinds, units):
    """--turns, else enough turns for the kind with the most moves (one action per kind per turn, at least 2, at most 6)."""
    if args.turns:
        return args.turns
    return max(2, min(6, max((len(units[k]["weapons"]) for k in kinds), default=2)))


def cmd_battles(args):
    units, setups, sym2kind, where = enemy_index()
    kinds_all = sorted(k for k in where)
    if args.list:
        for k in kinds_all:
            a, i, nm = where[k]
            print(f"{k:32} {a} {i:3} {len(units[k]['weapons'])} moves: {' '.join(sorted(units[k]['weapons']))}")
        nos = sorted(set(units) - set(where))
        print(f"\n{len(kinds_all)} enemy kinds in the battle tables of {len(HOSTS)} areas; "
              f"{len(nos)} unit kinds in no table (spawned by others, partners, test units): {' '.join(nos)}")
        return 0
    if args.all:
        kinds = kinds_all
    elif args.enemies:
        kinds = []
        for e in args.enemies.split(","):
            k = e if e.startswith("btl_un_") else f"btl_un_{e}"
            if k not in where:
                raise SystemExit(f"ttest: {k} is in no battle table of {', '.join(HOSTS)} (battles --list)")
            kinds.append(k)
    else:
        raise SystemExit("ttest: battles needs --all, --enemies LIST or --list")
    # per area: setups that cover its kinds (the first setup of each kind, then drop setups another one covers)
    plan = {}
    for k in kinds:
        a, i, _ = where[k]
        plan.setdefault(a, [])
        if i not in plan[a]:
            plan[a].append(i)
    if args.console:
        steps = []
        for a, idxs in plan.items():
            sw, until, long_s = battle_plan(a, idxs, args, area_turns(args, [k for k in kinds if where[k][0] == a], units))
            steps.append(step(f"B.{a}", f"battles in {a}: {idxs}", sw, until, ["battle: start"], long_s + 120))
        return write_manifest(args.console, steps, f"battles: {len(kinds)} enemy kinds")
    outdir = OUT / "battles"
    res_file = outdir / "results.json"
    results = json.loads(res_file.read_text()) if args.resume and res_file.is_file() else {}
    names = elf_weapons(Path(args.build).with_suffix(".elf"))
    for a, idxs in plan.items():
        key = f"btl_{a}"
        if args.resume and results.get(key, {}).get("verdict") == "ok":
            continue
        turns = area_turns(args, [k for k in kinds if where[k][0] == a], units)
        sw, until, long_s = battle_plan(a, idxs, args, turns)
        verdict, detail, text, secs = run_game(key, sw, until, args, max(long_s, args.long), outdir)
        starts = len(re.findall(r"battle: start ", text))
        ends = len(re.findall(r"battle: end result", text))
        bad = re.findall(r"battle: (\S+ is not in area|no NPC.*|setup .* chose no group|area .* has no battle setup table)",
                         text)
        if verdict == "ok" and (ends < len(idxs) or bad):
            verdict, detail = "fail", f"{ends} of {len(idxs)} battles ended; {'; '.join(bad)[:150]}"
        seen = {}
        for kind, addr in re.findall(r"btlmove: unit \d+ (\S+) alliance 1 weapon ([0-9a-f]+)", text):
            seen.setdefault(kind, set()).add(names.get(int(addr, 16), addr))
        ours = sorted({names.get(int(x, 16), x) for x in
                       re.findall(r"btlmove: unit \d+ \S+ alliance 0 weapon ([0-9a-f]+)", text)})
        cover = {}
        for k in sorted({k for k in kinds if where[k][0] == a} | set(seen)):  # asked for, and any other enemy that acted
            exp = units.get(k, {}).get("weapons", set())
            got = seen.get(k, set())
            cover[k] = {"moves": sorted(got & exp), "missing": sorted(exp - got), "other": sorted(got - exp)}
        results[key] = {"verdict": verdict, "detail": detail, "seconds": round(secs), "setups": idxs, "battles": starts,
                        "turns": turns, "mario_side_moves": ours,
                        "coverage": cover, "log": str((outdir / key / "game_log.txt").relative_to(ROOT)),
                        "shots": sorted(str(p.relative_to(ROOT)) for p in (outdir / key / "shots").glob("*"))
                        if (outdir / key / "shots").is_dir() else []}
        print_row(key, results[key])
        print(f"    Mario's side: {' '.join(ours)}")
        for k, c in cover.items():
            n = len(c["moves"]) + len(c["missing"])
            print(f"    {k:28} {len(c['moves'])}/{n} moves: {' '.join(c['moves'])}" +
                  (f"; not seen: {' '.join(c['missing'])}" if c["missing"] else ""))
        outdir.mkdir(parents=True, exist_ok=True)
        res_file.write_text(json.dumps(results, indent=1))
    return report(results, outdir, printed=True)


def cmd_smoke(args):
    global OUT
    steps, results = [], {}
    outdir = OUT / "smoke"
    for m, path in SMOKE_MAPS:
        if args.console:
            sw, until, _, _ = map_plan(m, path or "none", args.frames, args)
            steps.append(step(f"M.{m}", f"map {m}", sw, until, [f"warp: {m} "], 120))
        else:
            results[m] = do_map(m, args, outdir, path or "none")
            print_row(m, results[m])
    args.enemies, args.all, args.list, args.resume = ",".join(SMOKE_BATTLE), False, False, False
    if args.console:
        _, _, _, where = enemy_index()
        a, i, _ = where["btl_un_" + SMOKE_BATTLE[0]]
        sw, until, long_s = battle_plan(a, [i], args, args.turns or 2)
        steps.append(step(f"B.{a}", f"battle {a} {i}", sw, until, ["battle: start"], long_s + 120))
        return write_manifest(args.console, steps, "smoke: a few maps and one battle")
    keep = OUT
    OUT = outdir.parent / "smoke-battle"
    rc = cmd_battles(args)
    OUT = keep
    b = json.loads((outdir.parent / "smoke-battle/battles/results.json").read_text())
    results.update(b)
    outdir.mkdir(parents=True, exist_ok=True)
    (outdir / "results.json").write_text(json.dumps(results, indent=1))
    return report(results, outdir) or rc


# ---------------------------------------------------------------- output

def print_row(name, r):
    print(f"{name:12} {r['verdict']:8} {r['seconds']:4d} s  {r.get('detail', '')}", flush=True)


def report(results, outdir, printed=False):
    outdir.mkdir(parents=True, exist_ok=True)
    (outdir / "results.json").write_text(json.dumps(results, indent=1))
    print(f"\n{'run':12} {'verdict':8} {'time':>6}  detail / shots")
    for k, r in results.items():
        shots = r.get("shots", [])
        print(f"{k:12} {r['verdict']:8} {r['seconds']:4d} s  {r.get('detail') or (shots[0] if shots else '')}")
        if r["verdict"] != "ok":
            print(f"{'':12} log: {r.get('log')}")
    bad = [k for k, r in results.items() if r["verdict"] != "ok"]
    print(f"ttest: {len(results) - len(bad)} of {len(results)} ok" + (f"; not ok: {', '.join(bad)}" if bad else "") +
          f"; results in {outdir.relative_to(ROOT)}/results.json")
    return 1 if bad else 0


def step(sid, title, switches, until, expect, timeout_s):
    return {"id": sid, "phase": "T", "title": title, "switches": f"{switches} fastboot livelog", "until": until,
            "expect": expect, "timeout_s": timeout_s, "retries": 0, "est_s": timeout_s // 2, "gate": {"step_ok": "H0"},
            "fail_on": ["\\[CRASH\\]", "GPU hang|fence wait for seq"]}


def write_manifest(path, steps, what):
    sys.path.insert(0, str(HERE / "console_session"))
    import gen_areas
    m = gen_areas.doc(f"OWNER-GATED: do not run without the owner's go. ttest.py {what}. No supervisor needed. Command: "
                      f"python3 tools/port3ds/console_session/session.py run --manifest {path} --ip 192.168.8.221 "
                      "--owner-go --no-supervisor. Generated by tools/port3ds/ttest.py.")
    m["steps"] = [gen_areas.H0] + steps
    Path(path).write_text(json.dumps(m, indent=2) + "\n")
    print(f"ttest: {len(steps)} steps (+ H0) in {path}; review: session.py commands --manifest {path}")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", type=Path, default=DEFAULT_BUILD, help="the .3dsx or .cia (default: the dev 3dsx)")
    sub = ap.add_subparsers(dest="profile", required=True)

    def common(p):
        p.add_argument("--frames", type=int, default=120, help="game frames after the warp (a path makes it longer)")
        p.add_argument("--switches", default="", help="more game switches for every run")
        p.add_argument("--no-determ", action="store_true", help="no determ with a path")
        p.add_argument("--stall", type=float, default=30, help="seconds without log growth that make a hang")
        p.add_argument("--long", type=float, default=0, help="seconds per run at least (default: from the run's length)")
        p.add_argument("--console", metavar="FILE", help="write a session manifest for the console instead of running Azahar")

    p = sub.add_parser("map", help="one map: direct boot, optional path, short dwell")
    p.add_argument("map")
    p.add_argument("--path", help="path name (tools/port3ds/paths/; default: none, stand still; `default`: the map's "
                   "default path)")
    common(p)
    p = sub.add_parser("path", help="the path library")
    p.add_argument("--list", action="store_true")
    p.add_argument("--show", metavar="MAP")
    p = sub.add_parser("maps", help="walk maps: load + short path each")
    g = p.add_mutually_exclusive_group(required=True)
    g.add_argument("--areas", action="store_true", help="one map of each area (gx_perf_ab.AREAS)")
    g.add_argument("--all", action="store_true", help="every map of the disc (map_sweep.py): milestones only")
    g.add_argument("--list", action="store_true")
    g.add_argument("--maps", help="comma-separated maps")
    p.add_argument("--path", help="path name for every map (default: each map's default; `none`)")
    p.add_argument("--resume", action="store_true", help="skip maps that are ok in the last results.json")
    common(p)
    p = sub.add_parser("battles", help="enter battles; every enemy move forced in turn")
    g = p.add_mutually_exclusive_group(required=True)
    g.add_argument("--all", action="store_true")
    g.add_argument("--enemies", help="comma-separated kinds (kuriboo or btl_un_kuriboo)")
    g.add_argument("--list", action="store_true")
    p.add_argument("--turns", type=int, default=0, help="battle turns per battle (btlturns; default: the most moves "
                   "of an enemy kind of the area, 2 to 6)")
    p.add_argument("--no-force", action="store_true", help="the enemies' own AI (no btlforce)")
    p.add_argument("--resume", action="store_true")
    common(p)
    p = sub.add_parser("smoke", help="a few maps and one battle (< 3 min)")
    p.add_argument("--turns", type=int, default=1, help="battle turns (1: Mario, the partner and each enemy act once)")
    p.add_argument("--no-force", action="store_true")
    common(p)
    args = ap.parse_args()
    args.build = args.build.resolve()
    return {"map": cmd_map, "path": cmd_path, "maps": cmd_maps, "battles": cmd_battles, "smoke": cmd_smoke}[args.profile](args)


if __name__ == "__main__":
    sys.exit(main())
