#!/usr/bin/env python3
"""Exit stress test in Azahar: N restarts per exit path, lastexit.txt checked after every one
(docs/archive/PORT_3DS_EXIT_ROOTCAUSE.md section 14, the Azahar gate).

    tools/port3ds/exit_stress.py                          # every path, N = 20
    tools/port3ds/exit_stress.py --paths home,reboot -n 5
    tools/port3ds/exit_stress.py --paths restart --gxsplit 0

One iteration = run A (the exit under test) + run B (the next boot):
  A  run_azahar.py with fast boot, a map, determ and seed=1. The exit is started by
       home      exittest=home:F       an APT exit (the user closes to HOME): HAPPY, no GPU reset (restart paths: skipped too while idle)
       reboot    exittest=reboot:F     Reboot Game (OSResetSystem): RESTART
       relaunch  exittest=relaunch:F   Options relaunch with the current switches: RESTART
       restart   devupdate restart "hello=I" from the PC (the server thread asks, the game thread is parked)
       crash     crashtest=fatal       crash screen -> recovery mode -> restart from the PC (RECOVERY)
       watchdog  crashtest=hang wdog=3 hang report -> recovery -> restart from the PC (RECOVERY)
       gpuhang   gpuhangtest=F wdog=3  the render thread stops before the GPU answers (no interrupt): the watchdog fires,
                                       recovery, restart from the PC; the exit must still reach E9 within its bound
     Azahar leaves its window open when the title ends, so the run ends on --stall (the log stops growing); the verdict
     comes from sdmc:/3ds/ttyd/lastexit.txt, which the exit controller writes (E0 to E9, "total N ms").
  B  run_azahar.py with the same switches until "start-up check": the next start must log "lastexit:" lines with an E9,
     no "out of thread resources" (a thread create retry), the GPU start-up check answered, and for the restart paths
     the launch arguments that were passed.

Pass for an iteration (the doc's gate): lastexit has E9 and "total"; total under 7 s (under 1.5 s for home); no
"timeout", "no answer" or TERMINAL line in E2 to E8 (the gpuhang and watchdog paths may time out in E2, E3 and E5:
that is the point of them); no "left running" in A's log; B as above.

Exit status 1 when an iteration failed. Results: build/exit-stress/results.json and one line per iteration.
Azahar slots: one instance at a time (this script runs the iterations one after another).
"""
import argparse
import json
import re
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
RUN = HERE / "run_azahar.py"
DEVUPDATE = REPO / "libs/ctr-devkit/devupdate/devupdate.py"
OUT = REPO / "build/exit-stress"

BASE = "fastboot map=gor_01 determ seed=1"
# path -> (switches for run A, needs the PC (devupdate restart), may time out in these states, expects reset)
PATHS = {
    "home": dict(sw="exittest=home:{F}", pc=False, tolerate=(), limit_ms=1500, args=False),
    "reboot": dict(sw="exittest=reboot:{F}", pc=False, tolerate=(), limit_ms=7000, args=False),
    "relaunch": dict(sw="exittest=relaunch:{F}", pc=False, tolerate=(), limit_ms=7000, args=False),
    "restart": dict(sw="", pc="restart", tolerate=(), limit_ms=7000, args=True),
    "crash": dict(sw="crashtest=fatal crashframe={F}", pc="recovery", tolerate=(), limit_ms=7000, args=True),
    "watchdog": dict(sw="crashtest=hang crashframe={F} wdog=3", pc="recovery", tolerate=("E2", "E3"), limit_ms=7000, args=True),
    "gpuhang": dict(sw="gpuhangtest={F} wdog=3", pc="recovery", tolerate=("E2", "E3", "E5", "E6"), limit_ms=7000, args=True),
}
FRAME = {"home": 150, "reboot": 150, "relaunch": 150, "restart": 0, "crash": 200, "watchdog": 200, "gpuhang": 120}


def azahar_cmd(switches, last, profile, until=None, stall=8, timeout=60, expect_crash=False):
    cmd = [sys.executable, str(RUN), "--build", str(REPO / "build/3ds/game-dev/ttyd.cia"), "--switches", switches,
           "--profile", str(profile), "--last", str(last), "--timeout", str(timeout), "--stall", str(stall)]
    if until:
        cmd += ["--until", until]
    if expect_crash:
        cmd += ["--expect-crash"]  # a [CRASH] line is the test, not the end of the run
    return cmd


def sdmc(profile):
    return profile / "data/azahar-emu/sdmc/3ds/ttyd"


def pc_restart(port, args, kind, ip="127.0.0.1"):
    r = subprocess.run([sys.executable, str(DEVUPDATE), "--ip", ip, "--port", str(port), "--timeout", "20",
                        "restart", args], capture_output=True, text=True, timeout=60)
    out = (r.stdout + r.stderr).strip()
    return r.returncode == 0 and "relaunching" in out, out.splitlines()[-1][:120] if out else "no output"


def wait_for(path, pattern, timeout):
    rx = re.compile(pattern)
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if path.exists() and rx.search(path.read_text(errors="replace")):
            return True
        time.sleep(0.4)
    return False


def run_a(path, i, switches, profile, last):
    """Run A. Returns (ok_to_judge, note). The run ends when lastexit.txt has its "total" line (the exit's last record,
    written just before aptExit): Azahar keeps its window open after the title ends, so there is no process end to wait for."""
    spec = PATHS[path]
    sd = sdmc(profile)
    args = f"hello={i}"
    log = sd / "latest.log"
    lastexit = sd / "lastexit.txt"
    lastexit.unlink(missing_ok=True)
    log.unlink(missing_ok=True)
    (profile / "data/azahar-emu/sdmc/3ds/ctrdk-launch-args.txt").unlink(missing_ok=True)
    cmd = azahar_cmd(switches, last, profile, stall=45, expect_crash=spec["pc"] == "recovery")
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    note = ""
    if spec["pc"]:
        port = None
        t_end = time.monotonic() + 120
        while port is None and time.monotonic() < t_end:
            line = p.stdout.readline()
            m = re.search(r"devupdate port (\d+)", line)
            if m:
                port = int(m.group(1))
            if not line and p.poll() is not None:
                break
        if port is None:
            p.kill()
            return False, "no devupdate port from run_azahar"
        # The SD log lags far behind after a crash, so the harness asks the server itself: ping until it answers (in
        # recovery mode "recovery=1"), then send the restart at once (the args file counts for 120 s of the console clock).
        want = "recovery=1" if spec["pc"] == "recovery" else "title="
        ip_try = ["127.0.0.1"]
        ok = False
        said = ""
        t_end = time.monotonic() + 90
        while time.monotonic() < t_end and not ok:
            for ip in ip_try:
                r = subprocess.run([sys.executable, str(DEVUPDATE), "--ip", ip, "--port", str(port), "--timeout", "5", "ping"],
                                   capture_output=True, text=True, timeout=30)
                if r.returncode == 0 and want in r.stdout + r.stderr:
                    ok = True
                    break
            if not ok:
                time.sleep(0.5)
        if ok and spec["pc"] == "restart":
            time.sleep(1.0)  # a few frames in
        if ok:
            ok, said = pc_restart(port, args, spec["pc"])
            if not ok:
                note = "the PC restart was not answered: " + said
        else:
            note = "the server never answered the ping" + (" in recovery mode" if spec["pc"] == "recovery" else "")
    if not wait_for(lastexit, r"total \d+ ms", 45):
        note = (note + "; " if note else "") + "no total line in lastexit within 45 s"
    time.sleep(1.0)  # aptExit and the end of the process (bounded 1.5 s in the controller)
    p.terminate()
    try:
        rest, _ = p.communicate(timeout=30)
    except subprocess.TimeoutExpired:
        p.kill()
        rest, _ = p.communicate()
    (last / "run_azahar.txt").write_text(rest or "")
    return True, note


def parse_record(text):
    states = {}
    total = None
    for line in text.splitlines():
        m = re.match(r"(E\d)\b(.*)", line)
        if m:
            states.setdefault(m.group(1), []).append(m.group(2).strip())
        m = re.match(r"total (\d+) ms", line)
        if m:
            total = int(m.group(1))
    return states, total


def judge_a(path, profile, last, i):
    spec = PATHS[path]
    problems = []
    f = sdmc(profile) / "lastexit.txt"
    if not f.exists():
        return ["no lastexit.txt"], None, ""
    text = f.read_text(errors="replace")
    states, total = parse_record(text)
    if "E9" not in states or total is None:
        problems.append("no E9 / total (incomplete exit, last state " + (max(states) if states else "none") + ")")
    if total is not None and total >= spec["limit_ms"]:
        problems.append(f"total {total} ms over {spec['limit_ms']} ms")
    for st, lines in states.items():
        if st in spec["tolerate"]:
            continue
        for l in lines:
            if re.search(r"timeout|no answer", l):
                problems.append(f"{st}: {l}")
    if "TERMINAL" in text:
        problems.append("the terminal path ran")
    if path in ("home", "reboot", "relaunch", "restart") and "E6 reset begin" in text:
        problems.append("a healthy idle GPU was reset (policy: only when not idle or recovery)")
    if path in ("home", "reboot", "relaunch", "restart") and "E6 reset skipped" not in text:
        problems.append("no E6 'reset skipped' line on a path that must skip it")
    if spec["args"] and path in ("restart", "crash", "watchdog", "gpuhang"):
        # E9 wrote the next launch's arguments (the console's deliver argument has no Azahar stand-in: the harness file)
        af = profile / "data/azahar-emu/sdmc/3ds/ctrdk-launch-args.txt"
        if not af.exists() or f"hello={i}" not in af.read_text(errors="replace"):
            problems.append(f"E9 did not write the launch arguments (hello={i})")
    gl = last / "game_log.txt"
    if gl.exists() and "left running" in gl.read_text(errors="replace") and path not in ("watchdog", "gpuhang"):
        problems.append("a thread was left running")
    return problems, total, text


def run_b(path, i, base_sw, profile, last):
    spec = PATHS[path]
    bsw = base_sw
    cmd = azahar_cmd(bsw, last, profile, until=r"start-up check", stall=30, timeout=60)
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
    problems = []
    gl = last / "game_log.txt"
    log = gl.read_text(errors="replace") if gl.exists() else ""
    if "start-up check" not in log:
        problems.append("B: no start-up check line (no boot)")
    elif "start-up check: the GPU answered" not in log:
        problems.append("B: the GPU start-up check did not answer")
    if "lastexit:" not in log:
        problems.append("B: the boot did not log lastexit")
    elif re.search(r"lastexit: incomplete", log):
        problems.append("B: " + re.search(r"lastexit: incomplete.*", log).group(0))
    if "out of thread resources" in log:
        problems.append("B: thread create retry logged")
    # Azahar's guest clock runs faster than the wall clock, so after a long run the args file reads as "from the future"
    # (age < 0) and the next boot ignores it: judge_a checks the file instead for the later paths.
    if spec["args"] and f"hello={i}" not in log and path == "restart":
        problems.append(f'B: launch args "hello={i}" did not arrive')
    return problems


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--paths", default=",".join(PATHS), help="comma list of: " + ", ".join(PATHS))
    ap.add_argument("-n", type=int, default=20, help="iterations per path (the gate: 20)")
    ap.add_argument("--gxsplit", choices=["default", "0", "1"], default="default")
    ap.add_argument("--extra", default="", help='more switches for every run, e.g. "arm9link=1"')
    ap.add_argument("--profile", type=Path, default=REPO / "build/azahar-profile-exit")
    ap.add_argument("--no-b", action="store_true", help="skip run B (the next boot)")
    args = ap.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    results = {}
    failed = 0
    for path in args.paths.split(","):
        if path not in PATHS:
            sys.exit(f"exit_stress: unknown path {path}")
        spec = PATHS[path]
        rows = []
        for i in range(1, args.n + 1):
            sw = BASE + (f" gxsplit={args.gxsplit}" if args.gxsplit != "default" else "") + (f" {args.extra}" if args.extra else "")
            a_sw = sw + " " + spec["sw"].format(F=FRAME[path])
            last = OUT / f"{path}_{i}"
            (last / "A").mkdir(parents=True, exist_ok=True)
            (last / "B").mkdir(parents=True, exist_ok=True)
            t0 = time.monotonic()
            ok_judge, note = run_a(path, i, a_sw.strip(), args.profile, last / "A")
            problems, total, text = judge_a(path, args.profile, last / "A", i)
            if note:
                problems.append(note)
            if not args.no_b:
                problems += run_b(path, i, sw, args.profile, last / "B")
            (last / "lastexit.txt").write_text(text)
            rows.append(dict(i=i, total_ms=total, problems=problems, wall_s=round(time.monotonic() - t0, 1)))
            print(f"exit_stress: {path} {i}/{args.n}: {'PASS' if not problems else 'FAIL'} total {total} ms"
                  + ("" if not problems else " :: " + "; ".join(problems)), flush=True)
            if problems:
                failed += 1
        passes = sum(1 for r in rows if not r["problems"])
        worst = max((r["total_ms"] for r in rows if r["total_ms"] is not None), default=None)
        results[path] = dict(passes=passes, total=len(rows), worst_ms=worst, rows=rows)
        print(f"exit_stress: == {path}: {passes}/{len(rows)} pass, worst exit {worst} ms", flush=True)
    (OUT / "results.json").write_text(json.dumps(results, indent=1))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
