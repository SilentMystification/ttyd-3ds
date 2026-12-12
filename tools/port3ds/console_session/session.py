#!/usr/bin/env python3
"""The unattended console session (docs/PORT_3DS_CONSOLE_RUNBOOK.md, "Unattended session").

    session.py plan   [--only A,B,C]                       print the steps; touches nothing
    session.py run    --ip 192.168.8.221 --owner-go ...    run the manifest (the owner gates this: see below)
    session.py run    --ip 127.0.0.1 --port 5060 --sv-port 5061 --dry azahar    the dry run against Azahar + azsv.py
    session.py commands [--only ...]                       dry-run: print every devupdate command the run would send; sends nothing
    session.py export-loop OUT.json                        the static run steps as a plain `devupdate.py loop` manifest
    session.py prep                                        the PC builds the session needs (commands only; --build runs them)
    session.py run --manifest smoke.json --ip ... --owner-go   the short unattended smoke list (see smoke.json)

Every run step is one `devupdate.py loop` entry: the supervisor system module pushes, launches, watches the
heartbeat and fetches files; this driver adds what `loop` does not do: retries with switch changes, the
recovery policy, result checks (expect / fail_on), automatic searches (the gpudrawcut bisect), gates on earlier
results (QTM rows on the cb_qtm probe) and the hand-off to collect.py.

A run needs the owner's go for any address except loopback: pass --owner-go. Without it the driver refuses.

Recovery policy, per step:
  1. attempt fails (push/launch/no start/timeout/crash/ended, or an expect/fail_on check fails);
  2. `supervisor terminate --gpureset 2` (PM terminate, GPU reset), then the next attempt (the loop entry
     launches the game again; retry_drop removes switch words such as probefresh on attempt 2+);
  3. after the last attempt the step is recorded FAIL and the session goes on with the next step;
  4. when the supervisor stops answering (loop exit 2) the driver waits for it up to --sv-wait seconds (a reboot
     takes 60-90 s), asks it for `reboot` once, and ends the session with exit 2 and a resume state when it does not
     come back (`run --resume` continues with the first step without a result).
"""
import argparse
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
TOOLS = HERE.parent
DEVUPDATE = ROOT / "libs/ctr-devkit/devupdate/devupdate.py"
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(HERE))

import collect as collect_mod  # noqa: E402
import hw_baseline  # noqa: E402
from livetools import LiveMixin  # noqa: E402  (the "scenes" and "liveab" step types)

_spec = importlib.util.spec_from_file_location("devupdate", DEVUPDATE)
du = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(du)

LOOPBACK = ("127.0.0.1", "localhost", "::1")
DONE_STATES = ("PASS", "FAIL", "SKIP")
NOSV_SKIP = "SKIPPED(no supervisor)"
def tag_line_rx(tag):
    """A log line that carries this attempt's hwb tag and is not a dev server line. The game that restarts logs its
    own 'devupdate: relaunch requested (args "hwb=TAG ...")' line BEFORE it ends, so the OLD process's log holds the tag
    too (and every switch word): only the new process's boot line proves the new boot (q1205b hang paths: T3/T4 never
    followed the new process, T5 matched 'gpuhangtest' in that args line at once)."""
    return rf"(?m)^(?![^\n]*devupdate:)[^\n]*hwb={re.escape(tag)}\b"


LOST_RX = re.compile(r"\s*\[log: \d+ bytes lost\]")
INFRA = ("push failed", "launch failed", "no start", "pc suspended")
# A dead GPU (only a reboot revives it; the game process and its dev server may still answer).
GPU_DEAD = (r"the GPU did not finish a frame", r"gxsplit: the decode thread is stuck", r"HANG no P3D completion",
            r"\[GPU\][^\n]*(?:hang|dead|did not finish)",
            # the game's watchdog fired (no frame for 10 s): the render thread is stuck in the GPU
            r"watchdog: no frame for",
            # a crash report whose phase line shows the render thread busy
            r"\[CRASH\](?s:.*)render phase \d+ rec \d+ busy 1",
            # the game never printed its boot line, yet the dev server answers (the crash screen, or a dead GPU)
            r"no start: no new boot line")


def slept_s():
    """Seconds this PC spent suspended since boot (CLOCK_BOOTTIME counts a suspend, CLOCK_MONOTONIC does not). The
    session's timeouts use the monotonic clock, so a sleeping PC stops them: the console and the game go on."""
    try:
        return max(0.0, time.clock_gettime(time.CLOCK_BOOTTIME) - time.monotonic())
    except (AttributeError, OSError):
        return 0.0


def load_manifest(path):
    doc = json.loads(Path(path).read_text())
    doc.setdefault("vars", {})
    doc.setdefault("defaults", {})
    return doc


def expand(text, vars_):
    """{VAR} from the manifest's vars (also inside vars); unknown names stay as written."""
    for _ in range(3):
        text = re.sub(r"\{([A-Za-z0-9_]+)\}", lambda m: vars_.get(m.group(1), m.group(0)), text)
    return text


def cfg_switches(name, doc):
    table = {**hw_baseline.CONFIGS, **doc.get("extra_configs", {})}
    return table[name]


def needs_supervisor(s):
    """A step that calls a supervisor API (status, terminate, launch, reboot ...) or tests the supervisor itself."""
    argv = s.get("argv") or [""]
    return s.get("kind") == "supervisor" or s.get("side") == "sv" or argv[0] == "supervisor"


def baseline_runs(step, doc, settle, windows):
    """A baseline step -> its run steps (one per scene and config; "D#2" is a repeat of D). Step fields "settle" and
    "windows" override the command line's; "extra" adds switch words to every run. A scene with a map= switch is
    measured relative to the warp when the step or the manifest has "after_warp": N (frames between the log's
    `warp: ... at game frame W` and the first counted window's start); the run ends N/60 + 1 + windows window lines
    after the warp line, whatever W is. Without "after_warp": the absolute frames from settle."""
    settle, windows = step.get("settle", settle), step.get("windows", windows)
    scenes = expand(step["scenes"], doc["vars"]).split(",")
    first = hw_baseline.aligned_settle(settle, hw_baseline.WINDOW)
    last = first + (windows - 1) * hw_baseline.WINDOW
    by_lower = {k.lower(): k for k in {**hw_baseline.CONFIGS, **doc.get("extra_configs", {})}}
    by_lower.update(hw_baseline.ALIASES)
    scene_sw = {**hw_baseline.SCENES, **doc.get("extra_scenes", {})}  # a manifest may add scenes (console timing differs)
    out = []
    for scene in scenes:
        for raw in step["configs"]:
            cfg, _, rep = raw.partition("#")
            cfg = by_lower.get(cfg.lower(), cfg)
            after = step.get("after_warp", doc.get("after_warp"))
            rel = after is not None and "map=" in scene_sw[scene]
            # "no_stats": no gxthreadstats (the windows end on the vsync0 fps lines, so the step needs vsync=0 in
            # "extra"); "no_livelog": no live log socket. Both are for measuring the debug pipeline's own cost.
            win_rx = r"vsync0: 60 game frames" if step.get("no_stats") else r"gxthread \d frame \d+:"
            until = (rf"warp: \S+ [^\n]*at game frame \d+(?:[\s\S]*?{win_rx})"
                     rf"{{{-(-after // hw_baseline.WINDOW) + 1 + windows}}}") if rel else rf"gxthread \d frame {last}:"
            if step.get("no_stats") and not rel:
                raise SystemExit(f"step {step['id']}: no_stats needs a scene with map= and after_warp")
            sw = " ".join(w for w in (scene_sw[scene], cfg_switches(cfg, doc),
                                      expand(step.get("extra", ""), doc["vars"]),
                                      "" if step.get("no_stats") else f"gxthreadstats={hw_baseline.WINDOW}",
                                      "fastboot", "" if step.get("no_livelog") else "livelog") if w)
            sid = f"{step['id']}.{scene}.{cfg}" + (f"_r{rep}" if rep else "")
            out.append({**{k: v for k, v in step.items() if k not in ("type", "scenes", "configs", "extra", "settle",
                                                                        "windows", "no_stats", "no_livelog")},
                        "warp_fallback": ({"rx": win_rx, "n": -(-after // hw_baseline.WINDOW) + 1 + windows}
                                          if rel else None),
                        "id": sid, "type": "run", "kind": "baseline", "switches": sw,
                        "until": until, "timeout_s": step.get("timeout_s", 300),
                        "meta": {"group": step["id"], "scene": scene, "config": cfg, "repeat": int(rep or 1),
                                 "first": first, "windows": windows, **({"after_warp": after} if rel else {}),
                                 **({"no_stats": True} if step.get("no_stats") else {})}})
    return out


class Session(LiveMixin):
    def __init__(self, args):
        self.args = args
        self.raw_until = {}  # attempt tag -> the step's end pattern without the boot-line wrapper
        self._pushed = set()  # CIA (path, size, mtime) installed by this session: later steps restart, no push
        self.doc = load_manifest(args.manifest)
        self.defaults = {**self.doc["defaults"]}
        self.out = Path(args.out)
        self.out.mkdir(parents=True, exist_ok=True)
        self.logf = self.out / "session.log"
        self.state = self.out / "steps.json"
        self.records = json.loads(self.state.read_text()) if (args.resume and self.state.exists()) else []
        self.dry = None
        if args.dry:
            d = self.doc.get("dry", {})
            self.dry = {**d, **d.get(args.dry, {})}
            self.defaults.update(d.get("defaults", {}))
        cias = {k: str(ROOT / v) for k, v in self.doc.get("cias", {}).items()}
        for kv in args.cia or []:
            k, _, v = kv.partition("=")
            cias[k] = str(Path(v).resolve())
        self.vars = {**self.doc["vars"], "OUT": str(self.out / "fetched"), **cias}
        if "release" in cias:  # manifests with only a "dev" CIA have no release entry
            self.vars["release"] = cias["release"]
        self.live_port = int(getattr(args, "live_port", 0) or 0)  # the game's live log socket (0: range reads only)
        self.net = ["--ip", args.ip, "--port", str(args.port), "--timeout", "30"] + (
            ["--live-port", str(self.live_port)] if self.live_port else [])
        self.sv_net = [*self.net, "--sv-port", str(args.sv_port)]
        self.abort = None
        self.nosv = bool(getattr(args, "no_supervisor", False))
        self.unreach_s = getattr(args, "unreach_s", 180)
        self.hang_wait = getattr(args, "hang_wait", 60)
        self.stall_s = getattr(args, "stall_s", 90)
        self.restart_wait = getattr(args, "restart_wait", 120)
        self.hung_s = getattr(args, "hung_s", 90)
        self.nap_s = getattr(args, "nap_s", 30)
        self.now = time.monotonic
        self.sleep = time.sleep
        self.slept = slept_s  # the PC's suspend time so far (tests replace it)

    # ---- plumbing ----
    def log(self, text):
        line = f"{time.strftime('%H:%M:%S')} {text}"
        print(f"session: {text}", flush=True)
        with open(self.logf, "a") as f:
            f.write(line + "\n")

    def save(self):
        self.state.write_text(json.dumps(self.records, indent=1))

    def namespace(self, sv=False, timeout=30):
        return argparse.Namespace(ip=self.args.ip, port=self.args.sv_port if sv else self.args.port,
                                  sv_port=self.args.sv_port, token="", timeout=timeout)

    def devupdate(self, argv, timeout=120):
        """devupdate.py <argv> with the session's address; (rc, output)."""
        sub = ["--sv-port", str(self.args.sv_port)] if argv[0] in ("supervisor", "loop") else []
        cmd = [sys.executable, str(DEVUPDATE), *self.net, argv[0], *sub, *argv[1:]]
        try:
            r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
            return r.returncode, r.stdout + r.stderr
        except subprocess.TimeoutExpired:
            return 124, "timeout"

    def split_nosv(self, steps):
        """(steps that run, steps skipped) for --no-supervisor; without it nothing is skipped."""
        if not self.nosv:
            return steps, []
        return [s for s in steps if not needs_supervisor(s)], [s for s in steps if needs_supervisor(s)]

    def sv_alive(self, tries=3):
        return du.sv_ping(self.namespace(sv=True), tries=tries, timeout=10) is not None

    def find(self, sid):
        return next((r for r in reversed(self.records) if r["id"] == sid), None)

    # ---- planning ----
    def plan(self):
        steps = []
        settle, windows = self.args.settle, self.args.windows
        for s in self.doc["steps"]:
            if s.get("type") == "baseline":
                runs = baseline_runs(s, self.doc, settle, windows)
                for r in runs:
                    r["phase"] = s["phase"]
                if self.dry and s["id"] in self.dry.get("baseline", {}):
                    cut = self.dry["baseline"][s["id"]]
                    runs = [r for r in runs if r["meta"]["scene"] in cut["scenes"] and r["meta"]["config"] in cut["configs"]]
                steps += runs
            else:
                steps.append(dict(s))
        if self.dry:
            steps += [dict(x) for x in self.dry.get("extra_steps", [])]
            only = self.dry.get("only")
            if only:
                steps = [s for s in steps if s["id"] in only or s["id"].split(".")[0] in only]
                order = {i: n for n, i in enumerate(only)}
                steps.sort(key=lambda s: order.get(s["id"], order.get(s["id"].split(".")[0], 999)))
            for s in steps:
                s.update(self.dry.get("overrides", {}).get(s["id"], {}))
                s.update(self.dry.get("overrides", {}).get(s["id"].split(".")[0], {}) if "." in s["id"] else {})
        if self.args.only:
            want = set(self.args.only.split(","))
            steps = [s for s in steps if s["id"] in want or s.get("phase") in want or s["id"].split(".")[0] in want]
        if self.args.skip:
            skip = set(self.args.skip.split(","))
            steps = [s for s in steps if s["id"] not in skip and s["id"].split(".")[0] not in skip]
        if not self.args.with_destructive:
            steps = [s for s in steps if not s.get("destructive")]
        if not self.args.with_optional:
            steps = [s for s in steps if not s.get("optional")]
        return steps

    # ---- one loop entry ----
    def entry_for(self, s, attempt, extra_switches=""):
        d = {**self.defaults, **{k: v for k, v in s.items() if k in self.defaults or k in
                                 ("cia", "switches", "until", "frames", "timeout_s", "watch", "collect", "keep_watch")}}
        sw = expand(d.get("switches", ""), self.vars) + (" " + extra_switches if extra_switches else "")
        words = sw.split()
        if attempt > 1:
            drop = set(s.get("retry_drop", []))
            words = [w for w in words if w.split("=")[0] not in drop]
        if words and not any(w.startswith("resmode=") for w in words):
            words.append("resmode=0")  # GC Native unless the step names a resolution mode (options.txt never decides)
        if words and not any(w.startswith("seed=") for w in words):
            words.append("seed=1")  # fixed RNG seed: the map starts from the same RNG state in every run
        tag = f"{s['id']}-{attempt}"
        if s.get("tag", self.defaults.get("tag", True)):
            # first: the game's boot log line cuts the switch text at about 194 characters, so a tag at the end of a
            # long line (padscript, the B/SP configs) was lost and the loop saw "no new boot line"
            words.insert(0, f"hwb={tag}")
        until = d.get("until", "")
        if until and s.get("tag", self.defaults.get("tag", True)):
            # from the start of the boot line that carries this run's tag (the line itself may hold the pattern)
            # zero-width, so the loop's result detail stays empty (a multi-line match breaks results.tsv)
            self.raw_until[tag] = until
            until = rf"(?m)^(?![^\n]*devupdate:)(?=[^\n]*hwb={re.escape(tag)}\b)(?=[\s\S]*?(?:{until}))"
        name = re.sub(r"[^A-Za-z0-9._-]", "_", s["id"])[:40]
        scale = self.args.timeout_scale
        e = {k: v for k, v in d.items() if k in du.LOOP_DEFAULTS or k == "collect"}
        e.update(name=name, cia=str(self.vars[d["cia"]]) if d.get("cia") else "", switches=" ".join(words), until=until,
                 timeout_s=int(d.get("timeout_s", 300) * scale), frames=int(d.get("frames", 0)),
                 watch=int(d.get("watch", 0)), collect=list(d.get("collect", [])))
        for k in ("push_timeout_s", "start_timeout_s", "reboot_wait_s"):
            e[k] = int(e[k] * scale) if scale > 1 else e[k]
        return e, tag, name

    def run_loop(self, s, attempt, extra_switches=""):
        """One attempt as `devupdate.py loop`. Returns a dict: result, detail, rc, text, dir, tag."""
        if self.nosv or s.get("self_exit") or s.get("attach"):
            # self_exit / attach steps only use the game's own dev server (no supervisor)
            try:
                return self.run_direct(s, attempt, extra_switches)
            finally:
                self._stream = None
        e, tag, name = self.entry_for(s, attempt, extra_switches)
        adir = self.out / "steps" / re.sub(r"[^A-Za-z0-9._-]", "_", s["id"]) / f"attempt{attempt}"
        adir.mkdir(parents=True, exist_ok=True)
        man = adir / "loop-entry.json"
        man.write_text(json.dumps({"entries": [e]}, indent=1))
        loopdir = adir / "loop"
        cmd = [sys.executable, str(DEVUPDATE), *self.net, "loop", "--sv-port", str(self.args.sv_port), str(man), "--run", "r",
               "--out", str(loopdir)]
        budget = e["timeout_s"] + e["push_timeout_s"] * 2 + e["start_timeout_s"] * 3 + e["reboot_wait_s"] + 300
        self.log(f"[{s['id']}] attempt {attempt}: {e['switches']}" + (f"  (push {Path(e['cia']).name})" if e["cia"] else ""))
        try:
            r = subprocess.run(cmd, capture_output=True, text=True, timeout=budget)
            rc, out = r.returncode, r.stdout + r.stderr
        except subprocess.TimeoutExpired:
            rc, out = 124, "the loop runner did not end within its budget"
        (adir / "loop.stdout").write_text(out)
        res, detail = "no result", out.strip().splitlines()[-1:] and out.strip().splitlines()[-1]
        rows = (loopdir / "r/results.tsv").read_text().splitlines()[1:] if (loopdir / "r/results.tsv").exists() else []
        if rows:
            p = rows[-1].split("\t")
            res, detail = p[2], p[3]
        edir = loopdir / "r" / f"01_{name}"
        text = (edir / "latest.log").read_text(errors="replace") if (edir / "latest.log").exists() else ""
        crash = (edir / "crash.txt").read_text(errors="replace") if (edir / "crash.txt").exists() else ""
        if text:
            (adir / "latest.log").write_text(text)
        # collect_dirs: whole app folders (gpuprobe/*.bin, gpuhang/*, shots/*), supervisor first
        for d in s.get("collect_dirs", []):
            self.fetch_dir(d, adir / d)
        # the named files also go to the session's fetched/ (the newest probe table is a superset of the older)
        for f in s.get("collect", []):
            src = edir / f
            if src.exists():
                dst = self.out / "fetched" / f
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy(src, dst)
        for d in s.get("collect_dirs", []):
            if (adir / d).is_dir():
                shutil.copytree(adir / d, self.out / "fetched" / d, dirs_exist_ok=True)
        return {"result": res, "detail": detail or "", "rc": rc, "text": text, "crash": crash, "dir": str(adir),
                "tag": tag, "entry": e, "edir": str(edir)}

    # ---- no supervisor: everything over the game's own dev server (5050), FTP when 5050 is gone ----
    def reachable(self):
        """The dev server answers a ping, or (devupdate falls back by itself) FTP lists the game folder."""
        rc, _ = self.devupdate(["ping"], timeout=40)
        if rc == 0:
            return True
        rc, _ = self.devupdate(["files", "ls", "@/"], timeout=150)
        return rc == 0

    def wait_reach(self, limit):
        end = self.now() + limit
        while True:
            if self.reachable():
                return True
            if self.now() >= end:
                return False
            self.sleep(10)

    def fetch_log(self, dest, fresh=False, final=False):
        """latest.log into dest, fetching only what is new: the local copy is the offset (devupdate log --append).
        fresh=True drops the local copy first (a whole fetch: used until this run's boot line is seen, because an
        older run's log may be longer than the offset). The first call per file is always fresh. final=True keeps a
        last line that has no newline yet. Returns the text, or None if the console did not answer."""
        dest = Path(dest)
        dest.parent.mkdir(parents=True, exist_ok=True)
        text = self.fetch_log_feed(dest, fresh, final) if self.live_port else self.fetch_log_sub(dest, fresh, final)
        stream = getattr(self, "_stream", None)
        if stream is not None and text is not None and not fresh:
            # live.log of the step: whatever the poll got is appended at once and never cut, so the lines of a game
            # that hangs (or dies) mid-step stay on the PC; latest.log is replaced when the game restarts
            data = text.encode()
            with open(stream, "ab") as f:
                if len(data) < self._stream_len:
                    f.write(b"\n=== log restarted (new process) ===\n")
                    self._stream_len = 0
                f.write(data[self._stream_len:])
            self._stream_len = len(data)
        return text

    def fetch_log_sub(self, dest, fresh, final):
        """fetch_log through a devupdate.py subprocess (log --append): also answers over FTP when 5050 is gone."""
        seen = self.__dict__.setdefault("_log_seen", set())
        if fresh or str(dest) not in seen:
            dest.unlink(missing_ok=True)
            seen.add(str(dest))
        argv = ["log", "-o", str(dest), "--append"] + (["--partial"] if final else [])
        rc, _ = self.devupdate(argv, timeout=150)
        if rc == 0 and dest.exists():
            return dest.read_text(errors="replace")
        return None

    def fetch_log_feed(self, dest, fresh, final):
        """fetch_log with the live log socket: one connection for the run, the console pushes the lines and no poll
        goes out while it is up. A socket that is down, or a gap after a reconnect, is read with range reads of the
        RAM log (devupdate files get @/latest.log OFFSET). One feed per destination file, kept between calls."""
        feeds = self.__dict__.setdefault("_feeds", {})
        feed = feeds.get(str(dest))
        if feed is None:
            feed = feeds[str(dest)] = du.LogFeed(live_port=self.live_port)
            dest.unlink(missing_ok=True)
        elif fresh:
            feed.restart()
            dest.unlink(missing_ok=True)
        try:
            new = feed.poll(self.namespace(timeout=60), partial=final)
        except (RuntimeError, OSError):
            text = self.fetch_log_sub(dest, False, final)  # the dev server does not answer: FTP, if the console has it
            if text is not None:
                feed.data = dest.read_bytes()
            return text
        if feed.reset or new or not dest.exists():
            dest.write_bytes(feed.data)
        return feed.data.decode(errors="replace")

    def close_feeds(self):
        for f in self.__dict__.get("_feeds", {}).values():
            f.close()

    def collect_direct(self, e, edir, s):
        """latest.log (already there), crash.txt, the entry's collect paths and gpuhang/* over devupdate."""
        got = []
        crashed = "[CRASH]" in (edir / "latest.log").read_text(errors="replace") if (edir / "latest.log").exists() else False
        for remote in ["crash.txt", *(["crashlog.txt"] if crashed else []), *e.get("collect", [])]:
            rc, _ = self.devupdate(["files", "get", f"@/{remote}", "-o", str(edir / remote)], timeout=150)
            if rc == 0:
                got.append(remote)
        rc, out = self.devupdate(["files", "ls", "@/gpuhang"], timeout=150)
        if rc == 0:
            # only dumps not seen before (by name and size): old dumps stay on the SD card and are megabytes each
            seen = getattr(self, "_hang_seen", None)
            first = seen is None
            if first:
                seen = self._hang_seen = set()
            for line in out.splitlines():
                p = line.split(None, 2)
                if len(p) == 3 and p[0] == "-":
                    key = (p[2], p[1])
                    if key in seen:
                        continue
                    seen.add(key)
                    if first and getattr(self, "_hang_baseline", False):
                        continue
                    rc, _ = self.devupdate(["files", "get", f"@/gpuhang/{p[2]}", "-o", str(edir / "gpuhang" / p[2])], timeout=150)
                    if rc == 0:
                        got.append(f"gpuhang/{p[2]}")
        return got

    def proves_boot(self, tag):
        """The dev server's ping answer holds an "args" line: the launch switches of the running game. This
        attempt's hwb tag in it proves the new boot, whatever the RAM log kept."""
        rc, out = self.devupdate(["ping"], timeout=40)
        # devupdate.py prints each line of the server's answer as "console: <line>"
        lines = (l.removeprefix("console: ") for l in out.splitlines())
        return rc == 0 and any(l.startswith("args ") and f"hwb={tag}" in l.split() for l in lines)

    def hang_baseline(self):
        """Remember the dumps already on the card at the session start, so runs fetch only new ones."""
        self._hang_seen = set()
        rc, out = self.devupdate(["files", "ls", "@/gpuhang"], timeout=150)
        if rc == 0:
            for line in out.splitlines():
                p = line.split(None, 2)
                if len(p) == 3 and p[0] == "-":
                    self._hang_seen.add((p[2], p[1]))
        return len(self._hang_seen)

    def run_direct(self, s, attempt, extra_switches=""):
        """One attempt without the supervisor: `push` (H0-like steps with a CIA) or `restart <switches>`, then the
        game's latest.log until the pattern. Same result dict as run_loop. rc 2 = the console is unreachable."""
        e, tag, name = self.entry_for(s, attempt, extra_switches)
        adir = self.out / "steps" / re.sub(r"[^A-Za-z0-9._-]", "_", s["id"]) / f"attempt{attempt}"
        edir = adir / "direct"
        edir.mkdir(parents=True, exist_ok=True)
        attach = bool(s.get("attach"))  # no launch: read the game that is already running (the self-exit relaunch)
        tagged = bool(s.get("tag", self.defaults.get("tag", True))) and not attach
        logf = edir / "latest.log"
        self._stream = None
        nap0 = self.slept()

        def napped():
            """The PC was suspended during this attempt: the console went on, so the log and the timers mean nothing."""
            return self.slept() - nap0 >= self.nap_s
        self.log(f"[{s['id']}] attempt {attempt} (no supervisor): {e['switches']}" +
                 (f"  (push {Path(e['cia']).name})" if e["cia"] else ""))
        if e["frames"]:
            self.log("  note: no heartbeat without the supervisor; the 'frames' end is ignored, 'until' and the timeout end the run")

        def result(res, detail, rc=0, text="", crash=""):
            self.log(f"  direct run ends: {res}: {detail}")
            (adir / "loop.stdout").write_text(f"{res}: {detail}\n")
            return {"result": res, "detail": detail, "rc": rc, "text": text, "crash": crash, "dir": str(adir),
                    "tag": tag, "entry": e}

        # 1. install or relaunch. A CIA this session already installed is not sent again: a push while the game
        # runs pauses it mid-frame (devupdate's pause path), which has hung the GPU handoff on the console
        # (head_1204, p1204b); a restart with the new switches is enough.
        cia_key = None
        if attach:
            self.log("  attach: no restart; the game that runs now is read (its boot logged the last exit record)")
            e = {**e, "cia": ""}
        if e["cia"]:
            st = Path(e["cia"]).stat()
            cia_key = (str(Path(e["cia"]).resolve()), st.st_size, st.st_mtime_ns)
            if cia_key in self._pushed:
                self.log("  CIA already installed by this session: restart instead of push")
                e = {**e, "cia": ""}
        if e["cia"]:
            rc, out = self.devupdate(["push", e["cia"], "--switches", e["switches"]],
                                     timeout=e["push_timeout_s"] * 2 + 120)
            if rc != 0:
                self.log(f"  push failed rc {rc}: {' '.join(out.split())[-160:]}")
                return result("push failed", f"rc {rc}")
            self._pushed.add(cia_key)
            if "already installed" in out:
                # same build already on the console: devupdate skipped the install and relaunched with the new
                # switches, which is what this step wants (PASS)
                self.log("  already installed: install skipped, relaunched with the switches")
        elif not attach:
            end = self.now() + self.restart_wait
            # the previous game must answer again first: a restart sent while it still boots is lost
            while self.devupdate(["ping"], timeout=40)[0] != 0 and self.now() < end:
                self.sleep(5)
            while True:
                rc, out = self.devupdate(["restart", *e["switches"].split()], timeout=90)
                if rc == 0:
                    break
                if self.now() >= end:
                    self.log(f"  restart failed rc {rc}: {' '.join(out.split())[-160:]}")
                    if not self.reachable():
                        return result("unreachable", "restart: neither the dev server nor FTP answers", rc=2)
                    return result("launch failed", f"rc {rc}")
                self.sleep(10)  # the title may still be relaunching
        # 2. the new boot: the tagged boot line in latest.log, else a ping after a settle time
        end = self.now() + e["start_timeout_s"] + (e["push_timeout_s"] if e["cia"] else 0)
        if not tagged and not attach:
            self.sleep(e["fallback_settle_s"])
        started, text, boot_lost, polls = False, None, False, 0
        while self.now() < end:
            text = self.fetch_log(logf, fresh=True)
            polls += 1
            if napped():
                return result("pc suspended", f"the PC slept {self.slept() - nap0:.0f} s while the game was starting")
            if text is not None and (not tagged or re.search(tag_line_rx(tag), text)) and (not attach or text.strip()):
                started = True
                break
            # A game that logs a lot pushes its boot line out of the 128 KB RAM ring. Then the server's own answer
            # (the "args" line of a ping holds this attempt's hwb tag) proves the new boot.
            if tagged and text is not None and (LOST_RX.match(text) or polls >= 3) and self.proves_boot(tag):
                started, boot_lost = True, True
                break
            self.sleep(min(e["poll_s"], 2))
        if started:
            # from here every received chunk is also appended to live.log (the whole log so far first)
            (edir.parent / "live.log").write_text(text)
            self._stream = edir.parent / "live.log"
            self._stream_len = len(text.encode())
        if not started and tagged and self.proves_boot(tag):
            started, boot_lost = True, True
            if text is None:
                text = self.fetch_log(logf, fresh=True) or ""
        if boot_lost:
            self.log("  boot line not in the RAM log; the dev server's ping shows this attempt's tag: started")
        if not started:
            if not self.reachable():
                return result("unreachable", "no start and no answer", rc=2)
            if text and LOST_RX.match(text):
                # Lost lines and no proof of a new boot (an old game build has no "args" line in its ping).
                return result("no start", "boot line lost from the RAM log (fetched too late)")
            return result("no start", "no new boot line")
        # the append-only crash.txt is judged from here on: the previous game's last lines ("exiting the process" is
        # written after its crash.txt was fetched) must not count against this step
        self.refresh_crash_baseline()
        # 3. run until the pattern, a crash line, a stall (hang) or the timeout
        until = e["until"]
        if boot_lost and until:
            # the end pattern starts at the boot line; without that line it is the plain pattern
            until = self.raw_until.get(tag, until)
        pat = re.compile(until) if until else None
        wf = s.get("warp_fallback") if boot_lost else None
        end = self.now() + e["timeout_s"]
        last_len, last_change, misses = len(text), self.now(), 0
        res, detail = "timeout", f"{e['timeout_s']} s"
        down_since = None
        while True:
            scope = text[text.rfind(f"hwb={tag}"):] if tagged and f"hwb={tag}" in text else text
            if pat is not None and pat.search(text):
                res, detail = "until", pat.search(text).group(0)[:120]
                break
            if wf and "warp:" not in text and len(re.findall(wf["rx"], text)) >= wf["n"]:
                # the warp line was lost to the ring: the game's window lines past the warp say the run is done
                res, detail = "until", f"warp line lost; {wf['n']} window lines seen"
                break
            if "[CRASH]" in scope:
                res, detail = "crash", "[CRASH] in latest.log"
                break
            if self.now() >= end:
                if pat is not None and "warp:" in e["until"] and "warp:" not in scope:
                    detail += "; the log has no 'warp:' line (lines lost on the way: the end pattern needs it)"
                break
            if misses >= 3:
                res, detail = "hang", "the dev server stopped answering"
                break
            if self.now() - last_change >= self.stall_s:
                res, detail = "hang", f"latest.log did not grow for {self.stall_s} s"
                break
            self.sleep(e["log_poll_s"])
            new = self.fetch_log(logf)
            if napped():
                return result("pc suspended", f"the PC slept {self.slept() - nap0:.0f} s during the run")
            if new is None:
                misses += 1
                if misses >= 2:
                    # no answer twice: bounded check, then stop at once (do not wait for the game's own recovery)
                    down_since = down_since if down_since is not None else self.now()
                    if self.now() - down_since >= self.hung_s and not self.reachable():
                        return result("unreachable", f"no answer from the dev server or FTP for {self.hung_s} s", rc=2)
                continue
            misses, down_since, text = 0, None, new
            if len(text) != last_len:
                last_len, last_change = len(text), self.now()
        self_exited = False
        if res in ("until", "crash") and s.get("self_exit"):
            res, detail, text, self_exited = self.wait_self_exit(s, e, tag, logf, text, res, detail)
        # 4. a hang: give the game's own recovery (gpuhangrecover, watchdog, recovery mode) a bounded time
        rc = 0
        if res == "hang":
            end = self.now() + self.hang_wait
            while self.now() < end:
                rc_p, out = self.devupdate(["ping"], timeout=40)
                if rc_p == 0 and "recovery=1" in out:
                    self.log("  the game is in recovery mode (dev server up)")
                    break
                self.sleep(10)
            if not self.wait_reach(self.unreach_s):
                self.log(f"  console unreachable for more than {self.unreach_s} s")
                rc = 2
                res = "unreachable"
                detail += f"; no answer from the dev server or FTP for {self.unreach_s} s"
            else:
                new = self.fetch_log(logf, final=True)
                text = new if new is not None else text
        elif rc != 2 and not self_exited:
            # one last incremental fetch: the lines written since the previous poll
            new = self.fetch_log(logf, final=True)
            text = new if new is not None else text
        # 5. collect (supervisor-free)
        crash = ""
        if rc != 2:
            got = self.collect_direct(e, edir, s)
            if (edir / "crash.txt").exists():
                full = (edir / "crash.txt").read_text(errors="replace")
                # crash.txt on the console is an append-only history (it cannot be deleted over devupdate):
                # only the part added since the last fetch belongs to this attempt.
                prev = getattr(self, "_crash_prev", None)
                if prev is None:
                    crash = full  # no baseline: the session start fetch failed
                else:
                    crash = full[len(prev):] if full.startswith(prev) else full
                self._crash_prev = full
            self.log(f"  collected {len(got)} files: {' '.join(got) or 'none'}")
        if text:
            (adir / "latest.log").write_text(text)
        for d in s.get("collect_dirs", []):
            if d == "gpuhang":
                # collect_direct fetched only the new dumps; a whole-folder fetch takes every old dump again
                # (megabytes each over the dev server: over a minute per run while the game idles in the map)
                if (edir / d).is_dir():
                    shutil.copytree(edir / d, adir / d, dirs_exist_ok=True)
                continue
            if rc != 2:
                self.fetch_dir(d, adir / d)
        for f in s.get("collect", []):
            if (edir / f).exists():
                dst = self.out / "fetched" / f
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy(edir / f, dst)
        for d in s.get("collect_dirs", []):
            if (adir / d).is_dir():
                shutil.copytree(adir / d, self.out / "fetched" / d, dirs_exist_ok=True)
        return result(res, detail, rc=rc, text=text, crash=crash)

    def refresh_crash_baseline(self):
        """Re-read the console's append-only crash.txt as the baseline for this step. Called once this step's own boot
        is proved: the game of the step before is dead by then, so whatever it wrote late (its crash screen, 'exiting
        the process') is history. Only for a baseline that exists (no-supervisor sessions); a failed read keeps it."""
        if getattr(self, "_crash_prev", None) is None:
            return
        try:
            self._crash_prev = du.files_get(self.namespace(), "@/crash.txt").decode(errors="replace")
        except (RuntimeError, OSError):
            pass

    def wait_self_exit(self, s, e, tag, logf, text, res, detail):
        """A step with "self_exit": the trigger line is seen, now the game's OWN exit runs (hang wait, recovery wait,
        E0 to E9). No restart or kill goes out. Waits up to self_exit_s (default 60) until the game stops (the dev
        server stops answering, or a new boot replaced the log), then up to relaunch_s (default 45) for the relaunch
        with plain arguments (devupdate); no relaunch means the HOME Menu, which is fine too. The next step (attach)
        reads the relaunched game. Returns (res, detail, text, ended); text stays the log of the game that exited."""
        t0 = self.now()
        end = t0 + float(s.get("self_exit_s", 60))
        self.log(f"  self_exit: no restart; waiting up to {s.get('self_exit_s', 60)} s for the game to end by itself")
        down, ended = 0, False
        while self.now() < end:
            self.sleep(e["log_poll_s"])
            rc_p, _ = self.devupdate(["ping"], timeout=40)
            new = self.fetch_log(logf) if rc_p == 0 else None
            if new is not None:
                if f"hwb={tag}" in new:
                    text = new  # still the game of this step
                else:
                    ended = True  # the relaunch is already up: the old log is gone from the RAM log
                    break
            down = down + 1 if rc_p != 0 else 0
            if down >= 2:
                ended = True
                break
        if not ended:
            return "hang", f"{detail}; the game did not end by itself within {s.get('self_exit_s', 60)} s", text, False
        took = self.now() - t0
        back = False
        end = self.now() + float(s.get("relaunch_s", 45))
        while self.now() < end:
            if self.devupdate(["ping"], timeout=40)[0] == 0:
                back = True
                break
            self.sleep(3)
        self.log(f"  self_exit: the game ended after about {took:.0f} s; " +
                 ("relaunched, dev server answers" if back else "no relaunch (HOME Menu or console gone)"))
        return "until", f"{detail}; self exit after ~{took:.0f} s, " + ("relaunched" if back else "no relaunch"), text, True

    def fetch_dir(self, remote, dest):
        for a in ((self.namespace(),) if self.nosv else (self.namespace(sv=True, timeout=30), self.namespace())):
            try:
                items = du.files_ls(a, f"@/{remote}")
            except (RuntimeError, OSError):
                continue
            for is_dir, _, name in items:
                if is_dir:
                    continue
                try:
                    data = du.files_get(a, f"@/{remote}/{name}")
                except (RuntimeError, OSError):
                    continue
                dest.mkdir(parents=True, exist_ok=True)
                (dest / name).write_bytes(data)
            return

    # ---- verdicts ----
    def verdict(self, s, r):
        """(ok, why) for one attempt."""
        res, text = r["result"], r["text"]
        if r["rc"] == 2:
            return False, "console unreachable" if self.nosv else "supervisor gone"
        crash_ok = s.get("expect_crash")
        accept = s.get("accept_results") or ["until", "frames"] + (["crash", "ended"] if crash_ok else [])
        if res not in accept:
            return False, f"loop result {res}: {r['detail']}"
        scope = text
        if s.get("tag", self.defaults.get("tag", True)) and r["tag"]:
            i = text.rfind(f"hwb={r['tag']}")
            scope = text[i:] if i >= 0 else text
        scope = scope + "\n" + r["crash"]
        # expect lines may come from the previous game's exit (before the new boot's tag line): search the whole log
        full = text + "\n" + r["crash"]
        fails = [] if crash_ok else s.get("fail_on", self.defaults.get("fail_on", []))
        for rx in fails:
            m = re.search(rx, scope)
            if m:
                return False, f"fail_on matched: {m.group(0)[:80]}"
        for rx in s.get("expect", []):
            if not re.search(rx, full):
                return False, f"expected line missing: {rx}"
        # expect_files: {collected file: [regex, ...]}, for lines the game does not log (the supervisor's sv_state.txt)
        for name, rxs in s.get("expect_files", {}).items():
            p = Path(r["edir"]) / name if r.get("edir") else None
            body = p.read_text(errors="replace") if p is not None and p.exists() else None
            if body is None:
                return False, f"expected file not collected: {name}"
            for rx in rxs:
                if not re.search(rx, body, re.M):
                    return False, f"{name}: expected text missing: {rx}"
        if s.get("kind") == "scenes":
            return self.live_verdict(s, r)
        if s.get("kind") == "baseline":
            m = s["meta"]
            if m.get("no_stats"):  # no gxthread lines: the windows are the vsync0 fps lines
                rows = hw_baseline.parse_vsync0(text, r["tag"], m["windows"], m["after_warp"])
            else:
                rows = hw_baseline.parse(text, r["tag"], m["first"], m["windows"], m.get("after_warp"))
            if len(rows) < m["windows"]:
                return False, f"only {len(rows)} of {m['windows']} windows"
        return True, ""

    def gpu_reboot(self, why, text):
        """A failed attempt shows a dead GPU (GPU_DEAD signature in the failure text or the attempt's log) and the
        game's dev server (5050) still answers: send `devupdate reboot` (NS_RebootToTitle from the server thread, no
        GPU call on that path) and wait, bounded by --reboot-wait, until the game answers again. Only without the
        supervisor (a living supervisor does terminate + GPU reset itself). At most --max-gpu-reboots per session.
        Returns True when the console came back, False when no reboot was needed or it did not work (the caller goes
        on with its normal recovery)."""
        # Off unless --gpu-reboot: twice (2026-12-05) the console hung right after this reboot (NS_RebootToTitle).
        if (getattr(self.args, "no_gpu_reboot", False) or not getattr(self.args, "gpu_reboot", False)
                or (not self.nosv and self.sv_alive(tries=1))):
            return False
        hit = next((m.group(0) for rx in GPU_DEAD for m in [re.search(rx, f"{why}\n{text}")] if m), None)
        if hit is None:
            return False
        limit = getattr(self.args, "max_gpu_reboots", 5)
        done = self.__dict__.get("_gpu_reboots", 0)
        if done >= limit:
            self.log(f"  GPU dead ({hit!r}) but {done} reboots done already (--max-gpu-reboots {limit}): no reboot")
            return False
        rc, out = self.devupdate(["ping"], timeout=40)
        if rc != 0:
            self.log(f"  GPU dead ({hit!r}) and the dev server does not answer: no reboot command possible")
            return False
        self._gpu_reboots = done + 1
        wait = int(getattr(self.args, "reboot_wait", 150))
        self.log(f"  GPU dead ({hit!r}), dev server answers: `devupdate reboot` ({done + 1}/{limit}), waiting up to {wait} s")
        rc, out = self.devupdate(["reboot", "--wait", str(wait)], timeout=wait + 90)
        self.log(f"  reboot rc {rc}: {' '.join(out.split())[-200:]}")
        if rc == 0:
            self.log("  the console is back (game answers); next step goes on")
            return True
        return False

    def recover(self, why):
        """After a failed attempt: terminate the game with the GPU reset; the next attempt launches it again.
        Without the supervisor: nothing to terminate (the next attempt's restart relaunches the game); only check the
        console still answers."""
        if self.nosv:
            self.log(f"  recovery after: {why}: no supervisor; the next restart relaunches the game")
            if not self.wait_reach(self.unreach_s):
                self.abort = f"console unreachable for more than {self.unreach_s} s after: {why}"
                return False
            return True
        self.log(f"  recovery after: {why}: supervisor terminate --gpureset 2")
        rc, out = self.devupdate(["supervisor", "terminate", "--gpureset", "2"], timeout=60)
        self.log(f"  terminate rc {rc}: {' '.join(out.split())[:160]}")
        return rc == 0

    def wait_supervisor(self):
        if self.nosv:
            return False  # run_direct has already waited --unreach-s
        end = time.monotonic() + self.args.sv_wait
        asked = False
        while time.monotonic() < end:
            if self.sv_alive(tries=1):
                self.log("  supervisor answers again")
                return True
            if not asked and time.monotonic() > end - self.args.sv_wait * 0.6:
                asked = True
                self.log("  supervisor silent: asking for reboot (it may be gone; harmless if so)")
                self.devupdate(["supervisor", "reboot"], timeout=20)
            time.sleep(10)
        return False

    # ---- gates ----
    def gate_ok(self, g):
        if not g:
            return True, ""
        if "step_ok" in g:
            r = self.find(g["step_ok"])
            ok = bool(r and r["status"] == "PASS")
            return ok, f"step {g['step_ok']} is {r['status'] if r else 'not run'}"
        if "file" in g:
            ok = (ROOT / g["file"]).exists()
            return ok, f"{g['file']} {'exists' if ok else 'is missing'}"
        if "probe" in g:
            table = self.out / "fetched/gpuprobe.txt"
            if not table.exists():
                return False, "no gpuprobe.txt fetched yet"
            probe = collect_mod.parse_probe(table.read_text(errors="replace"))
            want = g.get("result", "OK")
            bad = [c for c in g["probe"] if probe.get(c, {}).get("result") != want]
            return not bad, ("probe " + ", ".join(f"{c}={probe.get(c, {}).get('result', 'absent')}" for c in g["probe"]))
        return True, ""

    # ---- steps ----
    def do_run(self, s):
        attempts = int(s.get("retries", self.defaults.get("retries", 1))) + 1
        rec = {"id": s["id"], "type": "run", "kind": s.get("kind", "run"), "phase": s.get("phase", ""),
               "title": s.get("title", ""), "meta": s.get("meta", {}), "attempts": [], "manual": s.get("manual", "")}
        back = False
        naps = 0
        n = 0
        while n < attempts:
            n += 1
            r = self.run_loop(s, n)
            if r["result"] == "pc suspended" and naps < 3:
                # the PC slept: nothing is known about the game. The same attempt again (it restarts the game).
                naps += 1
                self.log(f"[{s['id']}] attempt {n}: {r['detail']}; the attempt is repeated ({naps}/3)")
                n -= 1
                if not self.wait_reach(self.unreach_s):
                    self.abort = f"console unreachable for more than {self.unreach_s} s after the PC slept"
                    rec["status"], rec["why"] = "FAIL", self.abort
                    return rec
                continue
            ok, why = self.verdict(s, r)
            rec["attempts"].append({"n": n, "result": r["result"], "detail": r["detail"], "ok": ok, "why": why,
                                    "tag": r["tag"], "dir": r["dir"]})
            rec["tag"], rec["dir"], rec["result"], rec["detail"] = r["tag"], r["dir"], r["result"], r["detail"]
            rec["log"] = str(Path(r["dir"]) / "latest.log")
            self.log(f"[{s['id']}] attempt {n}: {'PASS' if ok else 'FAIL'}  loop {r['result']}  {why}")
            if ok:
                rec["status"], rec["why"] = "PASS", ""
                # A GPU probe that "passes" can still leave the GPU dead (2026-12-03: cmdprobe2 PASS, next steps
                # stuck at frame 5): its log shows the dead-GPU signature, so reboot then too.
                i = r["text"].rfind(f"hwb={r['tag']}")
                if "gpuprobe" in str(s.get("switches", "")) + str(r.get("text", ""))[:400]:
                    self.gpu_reboot("probe step done", (r["text"][i:] if i >= 0 else r["text"]) + "\n" + r["crash"])
                return rec
            rec["status"], rec["why"] = "FAIL", why
            if r["rc"] == 2:
                if not self.wait_supervisor():
                    self.abort = f"{'console unreachable' if self.nosv else 'supervisor gone'} during {s['id']}"
                    return rec
                continue
            i = r["text"].rfind(f"hwb={r['tag']}")
            back = self.gpu_reboot(why, (r["text"][i:] if i >= 0 else r["text"]) + "\n" + r["crash"])
            if n < attempts:
                if not back:
                    self.recover(why)
                if self.abort:
                    return rec
        if rec["status"] == "FAIL" and s.get("kind") != "probe" and not back:
            self.recover("last attempt of " + s["id"])  # leave the console in a known state for the next step
        return rec

    def do_cmd(self, s):
        argv = [expand(a, self.vars) for a in s["argv"]]
        Path(self.out / "fetched").mkdir(parents=True, exist_ok=True)
        self.log(f"[{s['id']}] devupdate {' '.join(argv)}")
        rc, out = self.devupdate(argv, timeout=int(s.get("timeout_s", 300)))
        adir = self.out / "steps" / s["id"]
        adir.mkdir(parents=True, exist_ok=True)
        (adir / "output.txt").write_text(out)
        ok = rc == s.get("expect_rc", 0) and (not s.get("expect_out") or re.search(s["expect_out"], out) is not None)
        why = "" if ok else f"rc {rc}, output: {' '.join(out.split())[:160]}"
        if ok and s.get("wait_sv_s"):
            time.sleep(15)
            ok = self.sv_wait_back(int(s["wait_sv_s"]))
            why = "" if ok else "supervisor did not answer after the reboot"
        self.log(f"[{s['id']}] {'PASS' if ok else 'FAIL'} {why}")
        return {"id": s["id"], "type": "cmd", "kind": s.get("kind", "cmd"), "phase": s.get("phase", ""),
                "title": s.get("title", ""), "status": "PASS" if ok else "FAIL", "why": why, "result": f"rc {rc}",
                "detail": ' '.join(out.split())[:300], "dir": str(adir), "manual": s.get("manual", ""), "attempts": []}

    def sv_wait_back(self, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if self.sv_alive(tries=1):
                return True
            time.sleep(10)
        return False

    # ---- the hang bisect ----
    def do_bisect(self, s):
        base = expand(s["base"], self.vars)
        draws = int(s.get("draws", 586))
        rec = {"id": s["id"], "type": "bisect", "kind": "bisect", "phase": s.get("phase", ""), "title": s.get("title", ""),
               "attempts": [], "manual": s.get("manual", "")}
        table = []
        n_run = [0]
        step_t = {**s, "switches": base, "tag": True, "retries": 1, "fail_on": [], "expect": [],
                  "accept_results": ["until", "crash", "ended", "timeout"]}

        def probe(label, extra, k=None):
            """True = hang, False = no hang, None = the run could not be made."""
            n_run[0] += 1
            sub = {**step_t, "id": f"{s['id']}.{n_run[0]:02d}_{label}"}
            for attempt in (1, 2):
                r = self.run_loop(sub, attempt, extra)
                if r["result"] in INFRA or r["rc"] == 2 or not r["text"]:
                    self.log(f"  bisect run {label}: no usable run ({r['result']}), attempt {attempt}")
                    if r["rc"] == 2 and not self.wait_supervisor():
                        self.abort = f"{'console unreachable' if self.nosv else 'supervisor gone'} during the bisect"
                        return None
                    self.recover("bisect run")
                    continue
                scope = r["text"][r["text"].rfind(f"hwb={r['tag']}"):] if f"hwb={r['tag']}" in r["text"] else r["text"]
                hang = bool(re.search(s["hang_regex"], scope) or "no more resets" in scope or "[CRASH]" in scope
                            or r["result"] in ("crash", "hang"))
                n = len(re.findall(s["hang_regex"], scope))
                table.append({"label": label, "extra": extra, "k": k, "hang": hang, "hang_lines": n, "result": r["result"],
                              "log": str(Path(r["dir"]) / "latest.log")})
                self.log(f"  bisect {label:<16} {extra or '(full record)':<22} -> {'HANG' if hang else 'no hang'} ({n} hang lines)")
                if hang:
                    self.recover("a hang left the game in a bad state")
                return hang
            return None

        verdict = {"status": "", "culprit": None, "confirmed": False}
        h = probe("C1_repro", "")
        if h is None:
            verdict["status"] = "aborted: no usable run"
        elif not h:
            verdict["status"] = "no hang on the full record: no repro, nothing to bisect"
        else:
            sus_found = None
            for sd in s.get("suspects", []):
                hs = probe(f"C2_skip{sd}", f"gpudrawskip={sd}")
                if hs is False:
                    sus_found = sd
                    break
                if hs is None:
                    break
            if sus_found is not None:
                a = probe(f"C2_cut{sus_found}", f"gpudrawcut={sus_found}")
                b = probe(f"C2_cut{sus_found + 1}", f"gpudrawcut={sus_found + 1}")
                if a is False and b is True:
                    verdict.update(status="culprit found (suspect)", culprit=sus_found, confirmed=True)
            if verdict["culprit"] is None and self.abort is None:
                lo, hi = 0, draws  # lo: no hang (no draws), hi: hang (the full record)
                aborted = False
                while hi - lo > 1:
                    mid = (lo + hi) // 2
                    hm = probe(f"C3_cut{mid}", f"gpudrawcut={mid}", mid)
                    if hm is None:
                        aborted = True
                        break
                    lo, hi = (lo, mid) if hm else (mid, hi)
                if aborted:
                    verdict["status"] = "aborted: no usable run"
                else:
                    sk = probe(f"C3_skip{hi - 1}", f"gpudrawskip={hi - 1}")
                    verdict["culprit"] = hi - 1
                    verdict["confirmed"] = sk is False
                    verdict["status"] = ("culprit found" if sk is False else
                                         "smallest hanging cut found, but skipping that draw does not remove the hang: "
                                         "not monotone or two draws involved; read the table")
        # the full-record repro's hang files (gpuhang/*) came through collect_dirs of probe()
        verdict["table"] = table
        verdict["runs"] = n_run[0]
        adir = self.out / "steps" / s["id"]
        adir.mkdir(parents=True, exist_ok=True)
        (adir / "bisect.json").write_text(json.dumps(verdict, indent=1))
        self.log(f"[{s['id']}] bisect: {verdict['status']}" + (f" draw {verdict['culprit']}" if verdict["culprit"] is not None else ""))
        rec.update(status="PASS" if verdict["culprit"] is not None or "no repro" in verdict["status"] else "FAIL",
                   why=verdict["status"], result=verdict["status"], detail=f"{n_run[0]} runs", dir=str(adir))
        return rec

    def run(self):
        steps = self.plan()
        done = ({r["id"] for r in self.records if r["status"] in DONE_STATES or r["status"].startswith("SKIPPED")}
                if self.args.resume else set())
        if not self.args.resume:
            self.records = []
        self.log(f"{len(steps)} steps, session dir {self.out}")
        if self.nosv:
            self.log("no supervisor: every run uses the game's dev server (push / restart / log); supervisor steps are skipped")
            if not self.wait_reach(0):
                self.log("STOP: neither the dev server nor FTP answers: start TTYD (or ftpd) on the console, or check the address")
                return 2
            # baseline of the console's append-only crash.txt: only entries added after this are judged
            try:
                self._crash_prev = du.files_get(self.namespace(), "@/crash.txt").decode(errors="replace")
            except (RuntimeError, OSError):
                self._crash_prev = ""
            self.log(f"crash.txt baseline: {len(self._crash_prev)} bytes of earlier history ignored")
            self.log(f"gpuhang baseline: {self.hang_baseline()} dumps already on the card are not fetched again")
        elif not self.sv_alive():
            self.log("STOP: the supervisor does not answer (one-time setup not done, or the address is wrong)")
            return 2
        for s in steps:
            if s["id"] in done:
                continue
            if self.nosv and needs_supervisor(s):
                rec = {"id": s["id"], "type": s.get("type", "run"), "kind": s.get("kind", ""), "phase": s.get("phase", ""),
                       "title": s.get("title", ""), "status": NOSV_SKIP, "why": "needs the supervisor", "attempts": []}
                self.log(f"[{s['id']}] {NOSV_SKIP}")
                self.records.append(rec)
                self.save()
                continue
            ok, why = self.gate_ok(s.get("gate"))
            need = [self.vars.get(s["cia"])] if s.get("cia") else []
            miss = [p for p in need if p and not Path(p).exists()]
            if not ok or miss:
                rec = {"id": s["id"], "type": s.get("type", "run"), "kind": s.get("kind", ""), "phase": s.get("phase", ""),
                       "title": s.get("title", ""), "status": "SKIP", "why": why if not ok else f"CIA missing: {miss[0]}",
                       "attempts": []}
                self.log(f"[{s['id']}] SKIP: {rec['why']}")
            else:
                t = s.get("type", "run")
                rec = (self.do_cmd(s) if t == "cmd" else self.do_bisect(s) if t == "bisect" else self.do_scenes(s) if t == "scenes"
                       else self.do_liveab(s) if t == "liveab" else self.do_run(s))
            self.records.append(rec)
            self.save()
            if self.abort:
                if self.nosv:
                    self.log(f"STOP: console hung: owner power cycle needed ({self.abort}). Hold POWER, start TTYD from "
                             "the HOME Menu.")
                self.log(f"STOP: {self.abort}; state in {self.state}; continue with: session.py run --resume --out {self.out}"
                         + (" --no-supervisor" if self.nosv else ""))
                # the steps that ran are worth a report even when the session stops
                try:
                    collect_mod.collect(self.out, self.out / "results", self.doc, ROOT)
                    self.log(f"partial results: {self.out / 'results'}")
                except Exception as e:  # the stop itself must not fail on a half-filled folder
                    self.log(f"partial results not written: {e}")
                return 2
        counts = {k: sum(1 for r in self.records if r["status"] == k) for k in DONE_STATES}
        self.log(f"done: {counts}")
        for r in self.records:
            print(f"  {r['status']:<5} {r['id']:<22} {r.get('why', '')[:90]}")
        skipped = [r["id"] for r in self.records if r["status"].startswith("SKIPPED")]
        if skipped:
            self.log(f"{NOSV_SKIP}: {', '.join(skipped)}")
        collect_mod.collect(self.out, self.out / "results", self.doc, ROOT)
        self.log(f"results: {self.out / 'results'}")
        return 1 if counts["FAIL"] else 0


def print_commands(s, out=print):
    """The dry-run mode: every devupdate.py command line `run` would send, in order, without contacting anything.
    Retry attempts (switch words dropped by retry_drop), the recovery call and the bisect's first run are listed too."""
    steps = s.plan()
    out(f"# {len(steps)} steps; address {s.args.ip}; nothing is sent by this command")
    if s.nosv:
        out(f"devupdate.py {' '.join(s.net)} ping    # precheck (no supervisor; FTP when 5050 is gone)")
    else:
        out(f"devupdate.py {' '.join(s.net)} supervisor --sv-port {s.args.sv_port} ping    # precheck (exit 2 if silent)")
    for st in steps:
        out(f"\n## {st['id']}  [{st.get('phase', '')}] {st.get('title', '')}")
        if s.nosv and needs_supervisor(st):
            out(f"# {NOSV_SKIP}")
            continue
        if s.nosv and st.get("type", "run") == "run":
            for n in range(1, int(st.get("retries", s.defaults.get("retries", 1))) + 2):
                e, _, _ = s.entry_for(st, n)
                out(f"devupdate.py {' '.join(s.net)} " + (f"push {Path(e['cia']).name} --switches '{e['switches']}'" if e["cia"]
                                                          else f"restart {e['switches']}"))
                out(f"devupdate.py {' '.join(s.net)} log -o <dir>/latest.log    # polled until /{e['until']}/ or {e['timeout_s']} s")
            continue
        g = st.get("gate")
        if g:
            out(f"# gate (checked from earlier results): {json.dumps(g)}")
        t = st.get("type", "run")
        if t in ("scenes", "liveab"):
            out(f"# one launch ({t}): {st.get('scenes') or st.get('scene')}" + (f", {st['key']} {st['a']}/{st['b']} live" if t == "liveab" else ""))
            out(f"devupdate.py {' '.join(s.net)} restart <switches>    # then: log polled" + ("; set key=value between phases" if t == "liveab" else ""))
            continue
        if t == "cmd":
            argv = [expand(a, s.vars) for a in st["argv"]]
            sub = f" --sv-port {s.args.sv_port}" if argv[0] in ("supervisor", "loop") else ""
            out(f"devupdate.py {' '.join(s.net)} {argv[0]}{sub} {' '.join(argv[1:])}")
            continue
        if t == "bisect":
            out(f"# automatic search; every run is a loop entry on base switches: {expand(st['base'], s.vars)}")
            out(f"#   C1 full record; suspects {st.get('suspects')} via gpudrawskip=N (no hang => suspect, confirm with cut N/N+1);")
            out(f"#   else binary search on gpudrawcut=K over 0..{st.get('draws', 586)}; hang = /{st['hang_regex']}/, 'no more resets' or [CRASH];")
            out("#   then confirm with gpudrawskip=<draw>; after a hang: supervisor terminate --gpureset 2")
            e, _, _ = s.entry_for({**st, "switches": expand(st["base"], s.vars), "id": "C.01_C1_repro"}, 1)
            out(f"# run 1 entry: {json.dumps(e)}")
            continue
        n_try = int(st.get("retries", s.defaults.get("retries", 1))) + 1
        for n in range(1, n_try + 1):
            e, _, _ = s.entry_for(st, n)
            keep = {k: e[k] for k in ("name", "cia", "switches", "until", "timeout_s") if e.get(k)}
            out(f"# attempt {n}: {json.dumps(keep)}")
            if st.get("attach"):
                out(f"devupdate.py {' '.join(s.net)} log -o <dir>/latest.log    # attach: NO restart; the relaunched game is read until /{e['until']}/")
            elif st.get("self_exit"):
                out(f"devupdate.py {' '.join(s.net)} restart <switches>    # then log polled until /{e['until']}/; then NO restart: "
                    f"ping until the game ends by itself (<= {st.get('self_exit_s', 60)} s) and is relaunched (<= {st.get('relaunch_s', 45)} s); live.log kept")
            else:
                out(f"devupdate.py {' '.join(s.net)} loop --sv-port {s.args.sv_port} <entry-json> --run r --out <dir>")
            if n < n_try:
                out(f"#   on failure: devupdate.py {' '.join(s.net)} supervisor --sv-port {s.args.sv_port} terminate --gpureset 2")
    out("\n# silent supervisor: wait --sv-wait s, `supervisor reboot` once, then exit 2 with a --resume state")
    return 0


def export_loop(args):
    s = Session(args)
    entries = []
    for st in s.plan():
        if st.get("type") in ("cmd", "bisect"):
            continue
        e, _, _ = s.entry_for(st, 1)
        entries.append({k: v for k, v in e.items() if v not in ("", 0, [], None) or k in ("name", "switches")})
    Path(args.output).write_text(json.dumps({"defaults": {k: v for k, v in s.defaults.items() if k in du.LOOP_DEFAULTS},
                                             "entries": entries}, indent=1))
    print(f"session: {len(entries)} loop entries -> {args.output}")
    return 0


def prep(args):
    cmds = ["tools/port3ds/build.sh --dev                       # build/3ds/game-dev/ttyd.cia (probe, calib, hang tests)",
            "tools/port3ds/build.sh                             # build/3ds/game/ttyd.cia (release: all timing)",
            "tools/port3ds/build.sh --retail                    # build/3ds/game-retail/ttyd.cia (retail cell 3)",
            "tools/port3ds/build.sh libs/ctr-devkit/supervisor  # build/3ds/supervisor/ctrdk-supervisor.cia (one-time install)",
            "# deterministic CIA (E2, optional; no ccache):",
            "tools/port3ds/build.sh --dev . -DTTYD_CIA_DETERMINISTIC=ON && cp build/3ds/game-dev/ttyd.cia build/ttyd_det_a.cia "
            "&& rm build/3ds/game-dev/ttyd.cia",
            "tools/port3ds/build.sh --dev . -DTTYD_CIA_DETERMINISTIC=ON && cmp build/3ds/game-dev/ttyd.cia build/ttyd_det_a.cia && echo identical",
            "tools/port3ds/build.sh --dev . -DTTYD_CIA_DETERMINISTIC=OFF   # reset the build cache"]
    print("\n".join(cmds))
    if args.build:
        for c in cmds:
            if c.startswith("tools/"):
                subprocess.run(c.split("#")[0], shell=True, cwd=ROOT, check=False)
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["plan", "commands", "run", "export-loop", "prep"])
    ap.add_argument("output", nargs="?", help="export-loop: the manifest file to write")
    ap.add_argument("--manifest", default=str(HERE / "manifest.json"))
    ap.add_argument("--ip", default=os.environ.get("N3DS_IP", "127.0.0.1"))
    ap.add_argument("--port", type=int, default=5050, help="devupdate port (Azahar session: its own)")
    ap.add_argument("--sv-port", type=int, default=du.SV_PORT)
    ap.add_argument("--out", default=None, help="the session folder (default build/console-session/<time>)")
    ap.add_argument("--only", help="comma list of step ids or phases (A,B,C,D,G,E,R,Z)")
    ap.add_argument("--skip", help="comma list of step ids to leave out")
    ap.add_argument("--resume", action="store_true", help="continue a session folder: skip steps that have a result")
    ap.add_argument("--owner-go", action="store_true", help="the owner said go: required for any address but loopback")
    ap.add_argument("--with-destructive", action="store_true", help="also the supervisor reboot (H5)")
    ap.add_argument("--with-optional", action="store_true")
    ap.add_argument("--dry", choices=["azahar", "fake"], help="the dry-run profile of the manifest (azahar: Azahar + azsv.py; "
                    "fake: fakegame.py + azsv.py, host only)")
    ap.add_argument("--cia", action="append", metavar="KEY=PATH", help="use this file for a CIA key of the manifest (dev, release, retail, det)")
    ap.add_argument("--timeout-scale", type=float, default=1.0, help="multiply every timeout (Azahar is slower)")
    ap.add_argument("--settle", type=int, default=hw_baseline.DEFAULT_SETTLE)
    ap.add_argument("--windows", type=int, default=3)
    ap.add_argument("--sv-wait", type=int, default=240, help="seconds to wait for a silent supervisor before the session stops")
    ap.add_argument("--live-port", type=int, default=17492,
                    help="the game's live log port: the log is followed from the socket, range reads of the RAM log fill "
                         "gaps (0: range reads only)")
    ap.add_argument("--no-supervisor", action="store_true", help="the supervisor is not installed (port 5051 silent): every "
                    "run uses the game's dev server (push / restart / log; FTP when 5050 is gone); steps that need the "
                    "supervisor are skipped (listed at the end)")
    ap.add_argument("--unreach-s", type=int, default=180, help="no-supervisor: stop the session when neither the dev "
                    "server nor FTP answers for this long (the console needs a power cycle; continue with --resume)")
    ap.add_argument("--hung-s", type=int, default=90, help="no-supervisor: stop the session when the console gives no "
                    "answer (dev server, FTP) for this long during a run, without waiting for the game's recovery")
    ap.add_argument("--nap-s", type=int, default=30, help="a PC suspend longer than this inside an attempt repeats the attempt")
    ap.add_argument("--no-inhibit", action="store_true", help="do not hold a systemd sleep and lid-switch inhibitor while running")
    ap.add_argument("--gpu-reboot", action="store_true", help="send `devupdate reboot` after a dead-GPU failure "
                    "(off by default: the console hung after it twice)")
    ap.add_argument("--no-gpu-reboot", action="store_true", help="kept for old command lines (the default is no reboot)")
    ap.add_argument("--reboot-wait", type=int, default=150, help="seconds to wait for the game after a dead-GPU `devupdate reboot`")
    ap.add_argument("--max-gpu-reboots", type=int, default=5, help="most dead-GPU reboots in one session")
    ap.add_argument("--hang-wait", type=int, default=60, help="no-supervisor: seconds to wait for the game's own hang "
                    "recovery (recovery mode keeps the dev server up) before the logs are pulled")
    ap.add_argument("--stall-s", type=int, default=90, help="no-supervisor: latest.log not growing for this long = hang")
    ap.add_argument("--restart-wait", type=int, default=120, help="no-supervisor: seconds to retry a refused restart")
    ap.add_argument("--build", action="store_true", help="prep: run the builds")
    args = ap.parse_args()
    if args.cmd == "prep":
        return prep(args)
    if args.cmd == "run" and args.ip not in LOOPBACK and not args.owner_go:
        print("session: refusing to contact", args.ip, "without --owner-go (every console push needs the owner's go)")
        return 2
    if args.cmd == "run" and args.ip not in LOOPBACK and not args.no_inhibit and not os.environ.get("TTYD_SESSION_INHIBITED"):
        # A suspended PC stops the session while the console and the game go on (2026-12-05: 4.7 h asleep, the game was
        # restarted and its boot line was gone from the RAM log). Run under a sleep + lid-switch inhibitor.
        inh = shutil.which("systemd-inhibit")
        if inh:
            os.environ["TTYD_SESSION_INHIBITED"] = "1"
            try:
                os.execv(inh, [inh, "--what=sleep:handle-lid-switch", "--who=console session",
                               "--why=unattended console session", "--mode=block", sys.executable, *sys.argv])
            except OSError:
                pass  # no inhibitor: the nap check still repeats an attempt
    args.out = args.out or str(ROOT / "build/console-session" / time.strftime("%Y%m%d-%H%M%S"))
    if args.dry:
        args.settle, args.windows = 61, 2
    if args.cmd == "export-loop":
        return export_loop(args)
    s = Session(args)
    if args.cmd == "commands":
        return print_commands(s)
    if args.cmd == "plan":
        total = 0
        run_steps, skipped = s.split_nosv(s.plan())
        for st in s.plan():
            est = st.get("est_s")  # optional: the manifest's console-time estimate for this step, in seconds
            if st in skipped:
                print(f"{st['id']:<24} {st.get('phase', ''):<2} {st.get('type', 'run'):<7} {NOSV_SKIP}")
                continue
            total += est or 0
            print(f"{st['id']:<24} {st.get('phase', ''):<2} {st.get('type', 'run'):<7} "
                  f"{(str(round(est / 60, 1)) + 'm') if est else '':<6} "
                  f"{('push ' + st['cia'] + '; ') if st.get('cia') else ''}"
                  f"{expand(st.get('switches', ' '.join(st.get('argv', []))), s.vars)[:110]}")
        if s.nosv:
            print(f"{len(run_steps)} steps run, {len(skipped)} skipped ({NOSV_SKIP}): {', '.join(x['id'] for x in skipped)}")
        if total:
            print(f"estimated console time: {total / 60:.0f} min ({total / 3600:.1f} h)")
        return 0
    return s.run()


if __name__ == "__main__":
    sys.exit(main())
