#!/usr/bin/env python3
"""Offline tests of the console session runner (session.py) and the collector (collect.py).

    python3 -I tools/port3ds/console_session/test_console_session.py        (no console, no emulator, no network)

Synthetic logs only. The driver's process calls (devupdate loop, supervisor terminate) are replaced by fakes, so
nothing is ever sent anywhere. The bisect is proven against a made-up GPU whose hang has a known culprit draw.
"""
import argparse
import io
import json
import re
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))

import collect  # noqa: E402
import session as S  # noqa: E402


def make_args(out, **kw):
    a = dict(manifest=str(HERE / "manifest.json"), ip="127.0.0.1", port=5050, sv_port=5051, out=str(out), only=None,
             skip=None, resume=False, owner_go=False, with_destructive=False, with_optional=False, dry=None, cia=None,
             timeout_scale=1.0, settle=781 - 120, windows=3, sv_wait=1)
    a.update(kw)
    return argparse.Namespace(**a)


def boot(tag, sw=""):
    return f"[I] boot: switches {sw} hwb={tag}\n"


def window(gx, fr, frame=33400, busy=20000):
    return (f"[I] gxthread {gx} frame {fr}: game us: frame {frame} busy {busy} fences 500 idle 3000 | "
            f"render 9000\n[I] gxthread   render (last frame): 9500 us, 700 of them\n")


class Fake(S.Session):
    """A Session whose console calls are scripted. script(step_id, attempt, extra) -> (result, text, rc)."""

    def __init__(self, args, script):
        super().__init__(args)
        self.script = script
        self.calls = []
        self.recoveries = []
        self.sv_ok = True

    def run_loop(self, s, attempt, extra_switches=""):
        e, tag, _ = self.entry_for(s, attempt, extra_switches)
        self.calls.append((s["id"], attempt, e["switches"]))
        res, body, rc = self.script(s["id"], attempt, e["switches"], tag)
        return {"result": res, "detail": "", "rc": rc, "text": body, "crash": "", "dir": str(self.out / "x" / s["id"]),
                "tag": tag, "entry": e}

    def recover(self, why):
        self.recoveries.append(why)
        return True

    def sv_alive(self, tries=3):
        return self.sv_ok

    def wait_supervisor(self):
        return self.sv_ok


class ManifestTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.s = S.Session(make_args(self.tmp.name))
        self.doc = self.s.doc
        self.steps = self.s.plan()

    def tearDown(self):
        self.tmp.cleanup()

    def test_ids_unique_and_regexes_compile(self):
        ids = [s["id"] for s in self.steps]
        self.assertEqual(len(ids), len(set(ids)))
        for s in self.steps:
            for rx in s.get("expect", []) + s.get("fail_on", []) + [s.get("until", ""), s.get("hang_regex", "")]:
                re.compile(rx or "x")

    def test_every_runbook_part_is_covered(self):
        ids = {s["id"] for s in self.steps}
        for want in ("A1", "A2a", "A2b", "A2c", "A3a", "A3b", "B2", "B3", "C", "D1v", "D1j", "D3v1", "D3e0", "D3e1", "D4a",
                     "E1a", "G0.", "G10."):
            self.assertTrue(any(i == want or i.startswith(want) for i in ids), want)
        sw = " ".join(s.get("switches", "") for s in self.steps)
        for word in ("probesafe", "probe=qtm", "calibpmu", "texdt=2", "heaplog", "noqtm"):
            self.assertIn(word, sw)
        cfgs = {s["meta"]["config"] for s in self.steps if s.get("kind") == "baseline"}
        for c in ("D", "K", "I", "parD", "old", "noqtm", "recheap"):
            self.assertIn(c, cfgs)
        self.assertTrue(any(s["id"].endswith("_r2") for s in self.steps), "D repeat for the noise figure")

    def test_every_step_has_timeout_and_a_check(self):
        for s in self.steps:
            if s.get("type", "run") != "run":
                continue
            self.assertTrue(s.get("until") or s.get("frames") or s.get("expect"), s["id"])
            self.assertGreater(s.get("timeout_s", self.s.defaults["timeout_s"]), 0)

    def test_gates_point_at_earlier_steps(self):
        seen = set()
        for s in self.steps:
            g = s.get("gate") or {}
            if "step_ok" in g:
                self.assertIn(g["step_ok"], seen, s["id"])
            seen.add(s["id"])

    def test_qtm_rows_gated_on_probe(self):
        gated = {c for s in self.steps if s.get("phase") == "G" for c in (s.get("gate") or {}).get("probe", [])}
        self.assertTrue({"cb_qtm", "ib_qtm"} <= gated, gated)

    def test_no_removed_switches(self):
        """The record path (gxthread, gxpipeline, ...) is deleted (batch R2): no step may carry its switches."""
        for s in self.steps:
            for w in s.get("switches", "").split():
                self.assertFalse(w.startswith(("gxthread=", "gxpipeline")), (s["id"], w))

    def test_smoke_manifest(self):
        with tempfile.TemporaryDirectory() as tmp:
            steps = S.Session(make_args(tmp, manifest=str(HERE / "smoke.json"))).plan()
        ids = [s["id"] for s in steps]
        self.assertEqual(ids[0], "S0")
        sm = [s for s in steps if s["id"].startswith("SM.")]
        self.assertEqual({(s["meta"]["scene"], s["meta"]["config"]) for s in sm},
                         {(sc, c) for sc in ("gor_01", "battle") for c in ("D", "K", "gpuplace", "efb608")})
        hr = [s for s in steps if s["id"].startswith("HR.")]
        self.assertEqual(len(hr), 5)
        for s in sm + hr:
            self.assertIn("frame 1201:", s["until"])
            self.assertEqual(s["meta"]["first"] + (s["meta"]["windows"] - 1) * 60, 1201)
            self.assertIn("vramstats=60", s["switches"].split())
            self.assertTrue(any("GPU hang" in rx for rx in s["fail_on"]))
            self.assertNotIn("gxthread=2", s["switches"].split())
        self.assertTrue(all(s.get("retries") == 0 for s in hr), "a hang is the result, not a reason to retry")

    def test_hw_baseline_configs(self):
        import hw_baseline as H
        self.assertNotIn("C3", H.CONFIGS)
        self.assertFalse(hasattr(H, "HAZARD"))
        for name in ("parD", "front0", "vsh0", "gxvsh0", "trust0", "copy0", "gxcache0", "fence0", "lean1",
                     "sync1", "gpustore", "gpuclean", "gpuplace", "gpuplacek", "gpuall", "efb608"):
            self.assertIn(name, H.CONFIGS)
            self.assertNotIn("gxthread", H.CONFIGS[name])
        self.assertNotIn("dlspread", H.CONFIGS["old"], "dlspread is 0 by default")
        self.assertEqual(H.resolve(["par"]), (["parD"], []))

    def test_destructive_and_optional_off_by_default(self):
        self.assertFalse([s for s in self.steps if s.get("destructive") or s.get("optional")])
        t2 = tempfile.TemporaryDirectory()
        s2 = S.Session(make_args(t2.name, with_destructive=True, with_optional=True))
        self.assertTrue(any(s.get("destructive") for s in s2.plan()))
        t2.cleanup()

    def test_only_filter(self):
        t2 = tempfile.TemporaryDirectory()
        s2 = S.Session(make_args(t2.name, only="B"))
        self.assertTrue(s2.plan() and all(s["phase"] == "B" for s in s2.plan()))
        t2.cleanup()

    def test_entry_tag_and_retry_drop(self):
        st = next(s for s in self.steps if s["id"] == "A2a")
        e1, tag1, _ = self.s.entry_for(st, 1)
        e2, tag2, _ = self.s.entry_for(st, 2)
        self.assertIn("probefresh", e1["switches"])
        self.assertNotIn("probefresh", e2["switches"], "a retry resumes the journal")
        self.assertNotEqual(tag1, tag2)
        st = next(s for s in self.steps if s["id"].startswith("D1.gor_01.K"))
        e, tag, _ = self.s.entry_for(st, 1)
        self.assertIn(f"hwb={tag}", e["switches"])
        self.assertIn(re.escape(tag), e["until"])

    def test_commands_dry_run_prints_everything_and_sends_nothing(self):
        buf = io.StringIO()
        with redirect_stdout(buf):
            S.print_commands(self.s)
        text = buf.getvalue()
        self.assertIn("nothing is sent", text)
        for s in self.steps:
            self.assertIn(f"## {s['id']} ", text)
        self.assertIn("supervisor --sv-port 5051 terminate --gpureset 2", text)
        self.assertIn("gpudrawcut", text)

    def test_export_loop_is_plain_loop_manifest(self):
        out = Path(self.tmp.name) / "loop.json"
        a = make_args(self.tmp.name)
        a.output = str(out)
        with redirect_stdout(io.StringIO()):
            S.export_loop(a)
        doc = json.loads(out.read_text())
        self.assertTrue(doc["entries"] and all("name" in e and "switches" in e for e in doc["entries"]))


class NextManifestTests(unittest.TestCase):
    """next.json: the one console session of docs/CONSOLE_SESSION_NEXT.md."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.s = S.Session(make_args(self.tmp.name, manifest=str(HERE / "next.json"), with_destructive=True))
        self.steps = self.s.plan()

    def tearDown(self):
        self.tmp.cleanup()

    def test_order_and_coverage(self):
        ids = [s["id"] for s in self.steps]
        self.assertEqual(ids[0], "H0")
        self.assertEqual(ids[-1], "X5", "the reboot is last: it restarts the console")
        self.assertEqual(len(ids), len(set(ids)))
        groups = []
        for i in ids:
            g = i.split(".")[0]
            if g not in groups:
                groups.append(g)
        for a, b in (("B0", "PC"), ("PC", "GC"), ("GC", "HS"), ("HS", "EB"), ("EB", "NM"), ("HS", "GS"), ("NP", "NF"), ("NF", "HF"), ("HF", "BE")):
            self.assertLess(groups.index(a), groups.index(b), (a, b))
        cfgs = {(s["meta"]["group"], s["meta"]["config"]) for s in self.steps if s.get("kind") == "baseline"}
        for want in (("B0", "D"), ("PC", "K"), ("GC", "gpuclean"), ("GC", "gpustore"), ("HS", "vstrideold"), ("EB", "EV2"),
                     ("VTB", "vramtable"), ("NS", "nspr"), ("SA", "sincos"), ("NM", "Knmap"), ("NP", "Nmemo"),
                     ("GS", "KS"), ("GS", "IS"), ("GP", "KPS"), ("NF", "Nfast"), ("HF", "Nhit"), ("BE", "best")):
            self.assertIn(want, cfgs)
        hs = [s for s in self.steps if s["id"].startswith("HS.")]
        self.assertEqual(len(hs), 10)
        for s in hs:
            self.assertIn("gpuhangloc=32", s["switches"].split())
            self.assertIn("gpudump=820", s["switches"].split())

    def test_bounded_and_safe(self):
        for s in self.steps:
            if s["id"] != "H0":
                self.assertEqual(s.get("gate"), {"step_ok": "H0"}, s["id"])
            self.assertNotIn("gxthread=2", s.get("switches", "").split(), s["id"])
            self.assertTrue(s.get("est_s"), s["id"])
            if s.get("type", "run") != "cmd":
                self.assertGreater(s.get("timeout_s", self.s.defaults["timeout_s"]), 0)
                self.assertLessEqual(s.get("timeout_s", self.s.defaults["timeout_s"]), 480, s["id"])
        for s in self.steps:
            if s["id"].startswith(("HS.", "PRO", "NM.", "NP.", "VTB.", "GS.", "GP.", "NF.", "HF.", "BE.")):
                self.assertEqual(s.get("retries"), 0, s["id"])
        self.assertTrue(next(s for s in self.steps if s["id"] == "X5").get("destructive"))

    def test_switch_text_fits_the_devupdate_limit(self):
        for s in self.steps:
            e, _, _ = self.s.entry_for(s, 1)
            self.assertLess(len(e["switches"]), 0x2F0, s["id"])

    def test_total_estimate(self):
        total = sum(s["est_s"] for s in self.steps)
        self.assertLess(total, 3.75 * 3600)
        worst = sum(s.get("timeout_s", 300) * (s.get("retries", self.s.defaults["retries"]) + 1) for s in self.steps)
        self.assertLess(worst, 24 * 3600)

    def test_pause_scene_enters_after_the_console_warp(self):
        ns = [s for s in self.steps if s["id"].startswith("NS.pause_hw.")]
        self.assertEqual(len(ns), 2)
        self.assertIn("padscript=wait*100,start*3", ns[0]["switches"])


class VerdictAndRecoveryTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.tmp.cleanup()

    def sess(self, script, **kw):
        return Fake(make_args(self.tmp.name, **kw), script)

    def test_pass_when_expected_line_present(self):
        f = self.sess(lambda i, n, sw, tag: ("until", boot(tag) + "[I] CALIB DONE\n", 0))
        st = {"id": "T", "expect": ["CALIB DONE"], "switches": "calib", "retries": 1}
        rec = f.do_run(st)
        self.assertEqual(rec["status"], "PASS")
        self.assertEqual(f.recoveries, [])

    def test_missing_expected_line_retries_with_recovery_then_passes(self):
        def script(i, n, sw, tag):
            return ("until", boot(tag) + ("[I] CALIB DONE\n" if n == 2 else ""), 0)
        f = self.sess(script)
        rec = f.do_run({"id": "T", "expect": ["CALIB DONE"], "switches": "calib", "retries": 2})
        self.assertEqual((rec["status"], len(rec["attempts"])), ("PASS", 2))
        self.assertEqual(len(f.recoveries), 1)

    def test_crash_fails_after_last_attempt_and_session_state_recovered(self):
        f = self.sess(lambda i, n, sw, tag: ("crash", boot(tag) + "[CRASH] data abort\n", 0))
        rec = f.do_run({"id": "T", "switches": "x", "until": "never", "retries": 1})
        self.assertEqual(rec["status"], "FAIL")
        self.assertEqual(len(rec["attempts"]), 2)
        self.assertGreaterEqual(len(f.recoveries), 2, "between attempts and after the last")

    def test_crash_baseline_is_refreshed_at_the_new_boot(self):
        # the previous game writes "[CRASH] exiting the process" to crash.txt after the session fetched it; the next
        # step must not judge that tail (charz_1207: Z1 failed on the tail of Z0)
        with tempfile.TemporaryDirectory() as tmp:
            sess = S.Session(make_args(tmp))
            du = S.du
            real = du.files_get
            try:
                sess._crash_prev = "[CRASH] old\n"
                du.files_get = lambda ns, path: b"[CRASH] old\n[CRASH] exiting the process\n"
                sess.namespace = lambda **k: None
                sess.refresh_crash_baseline()
                self.assertEqual(sess._crash_prev, "[CRASH] old\n[CRASH] exiting the process\n")
                def boom(ns, path):
                    raise OSError("down")
                du.files_get = boom
                sess.refresh_crash_baseline()  # a failed read keeps the baseline
                self.assertTrue(sess._crash_prev.endswith("exiting the process\n"))
                sess._crash_prev = None  # no baseline (supervisor session): untouched
                sess.refresh_crash_baseline()
                self.assertIsNone(sess._crash_prev)
            finally:
                du.files_get = real

    def test_charz_shots_count_from_the_warp(self):
        doc = json.loads((Path(__file__).parent / "charz.json").read_text())
        step = doc["steps"][0]
        scene = doc["extra_scenes"][step["scenes"]]
        self.assertIn("warprel", scene)
        for c in step["configs"]:
            self.assertIn("shotfrom=", doc["extra_configs"][c])
        self.assertGreaterEqual(doc["after_warp"], 180 + 7 * 6)

    def test_expected_crash_step_passes(self):
        f = self.sess(lambda i, n, sw, tag: ("crash", boot(tag) + "[W] no more resets\n[CRASH] gpu\n", 0))
        rec = f.do_run({"id": "B3", "switches": "x", "until": "no more resets", "expect": ["no more resets"],
                        "expect_crash": True})
        self.assertEqual(rec["status"], "PASS")

    def test_fail_on_only_sees_this_runs_text(self):
        # an earlier run's [CRASH] above this run's boot line must not fail this run
        body = "[CRASH] old run\n" + boot("T-1") + "[I] ok\n"
        f = self.sess(lambda i, n, sw, tag: ("until", body, 0))
        rec = f.do_run({"id": "T", "switches": "x", "until": "ok"})
        self.assertEqual(rec["status"], "PASS")

    def test_supervisor_gone_aborts_and_resume_skips_done(self):
        f = self.sess(lambda i, n, sw, tag: ("no result", "", 2))
        f.sv_ok = False
        rec = f.do_run({"id": "T", "switches": "x", "until": "ok", "retries": 2})
        self.assertEqual(rec["status"], "FAIL")
        self.assertIn("supervisor gone", f.abort)

    def test_baseline_needs_all_windows(self):
        meta = {"first": 781, "windows": 3, "scene": "gor_01", "config": "D", "group": "A4", "repeat": 1}
        st = {"id": "A4.gor_01.D", "kind": "baseline", "meta": meta, "switches": "map=gor_01", "until": "gxthread"}
        two = lambda i, n, sw, tag: ("until", boot(tag, "map=gor_01") + window(2, 781) + window(2, 841), 0)  # noqa: E731
        self.assertEqual(self.sess(two).do_run({**st, "retries": 0})["status"], "FAIL")
        three = lambda i, n, sw, tag: ("until", boot(tag, "map=gor_01") + window(2, 781) + window(2, 841) + window(2, 901), 0)  # noqa: E731
        self.assertEqual(self.sess(three).do_run({**st, "retries": 0})["status"], "PASS")

    def test_baseline_no_stats_counts_vsync0_windows(self):
        # dbgcost steps C and D (no gxthreadstats): the windows are the "vsync0: 60 game frames" lines after the warp
        # (a trimmed log of the console run dbgcost1202, step DCC; it reported "only 0 of 2 windows" before)
        text = (HERE / "testdata" / "dbgcost_vsync0.log").read_text()
        tag = "DCC.gor_01.D-1"
        meta = {"first": 781, "windows": 2, "after_warp": 240, "no_stats": True, "scene": "gor_01", "config": "D",
                "group": "DCC", "repeat": 1}
        st = {"id": "DCC.gor_01.D", "kind": "baseline", "meta": meta, "switches": "map=gor_01", "until": "vsync0"}
        rows = S.hw_baseline.parse_vsync0(text, tag, 2, 240)
        self.assertEqual(len(rows), 2)
        # the settle windows (5 after the warp) are skipped: the first counted line is the 6th vsync0 line after it
        after = [ln for ln in text.splitlines() if "vsync0:" in ln][1:]
        self.assertIn(f"{rows[0]['ms']} ms", after[5])
        ok = lambda i, n, sw, t: ("until", text, 0)  # noqa: E731
        self.assertEqual(self.sess(ok).do_run({**st, "retries": 0})["status"], "PASS")
        meta2 = {**meta, "windows": 9}
        self.assertEqual(self.sess(ok).do_run({**st, "meta": meta2, "retries": 0})["status"], "FAIL")

    def test_gate_probe_and_step_ok(self):
        f = self.sess(lambda *a: ("until", "", 0))
        fetched = Path(self.tmp.name) / "fetched"
        fetched.mkdir()
        (fetched / "gpuprobe.txt").write_text(
            "case           group     dng  expected                         result     ms  note\n"
            "cb_qtm         qtm       3    OK                                OK          5  \n"
            "ib_qtm         qtm       3    OK                                WRONG       5  bad\n")
        self.assertTrue(f.gate_ok({"probe": ["cb_qtm"]})[0])
        self.assertFalse(f.gate_ok({"probe": ["cb_qtm", "ib_qtm"]})[0])
        f.records.append({"id": "A2b", "status": "PASS"})
        self.assertTrue(f.gate_ok({"step_ok": "A2b"})[0])
        self.assertFalse(f.gate_ok({"step_ok": "A9"})[0])

    def test_refuses_remote_without_owner_go(self):
        import subprocess
        r = subprocess.run([sys.executable, "-I", str(HERE / "session.py"), "run", "--ip", "192.168.8.221",
                            "--out", self.tmp.name], capture_output=True, text=True)
        self.assertEqual(r.returncode, 2)
        self.assertIn("without --owner-go", r.stdout)


class NoSvConsole(S.Session):
    """A Session on a made-up console without the supervisor: devupdate calls (ping, push, restart, log, files) are
    answered from a small state machine on a virtual clock. mode(tag) -> "ok", "hang" (log stops, dev server stays up in
    recovery mode), "gone" (dev server dies for good) or "gone_back" (dies, returns 40 s after the launch)."""

    def __init__(self, args, mode, ftp=False):
        super().__init__(args)
        self.t, self.mode, self.ftp = 0.0, mode, ftp
        self.now, self.sleep = (lambda: self.t), self._adv
        self.cmds, self.launched, self.cur = [], 0.0, ("", "ok")
        self.up = True
        self.fetched = []  # bytes moved by each log fetch

    def _adv(self, x):
        self.t += x

    def _state(self):
        dt = self.t - self.launched
        tag, m = self.cur
        up = self.up
        if m == "gone" and dt >= 5:
            up = False
        if m == "gone_back" and 5 <= dt < 40:
            up = False
        return dt, tag, m, up

    def _log(self):
        dt, tag, m, _ = self._state()
        if not tag:
            return ""
        if m in ("lost", "lostwarp", "oldproc"):
            # a chatty game: the boot line left the RAM ring, only the tail is left
            text = "[log: 93021 bytes lost]\n"
            if m == "lostwarp":
                text += "".join(window(0, 60 * i) for i in range(1, 1 + max(0, int((dt - 5) // 3))))
            elif dt >= 20:
                text += "[I] RUN DONE\n"
            return text if tag else ""
        text = boot(tag, "x")
        if m in ("ok", "gone_back") and dt >= 20:
            text += "[I] RUN DONE\n"
        elif m == "hang" and dt >= 2:
            text += "[W] gpu: fence wait for seq 9 (hung)\n"
        elif m in ("gone", "gone_back") and dt >= 2:
            text += "[I] some line\n"
        return text

    def sv_alive(self, tries=3):
        raise AssertionError("the supervisor must not be contacted with --no-supervisor")

    def devupdate(self, argv, timeout=120):
        self.cmds.append(argv)
        assert argv[0] != "supervisor", argv
        dt, tag, m, up = self._state()
        c = argv[0]
        files_ok = up or self.ftp
        if c == "ping":
            args = "hwb=OLD-1 x" if m == "oldproc" else f"hwb={tag} x"
            return (0, f"pong recovery={1 if m == 'hang' else 0}\nargs {args}\ndone") if up else (1, "no answer")
        if c in ("push", "restart"):
            if not up:
                return 1, "connection refused"
            sw = argv[argv.index("--switches") + 1] if c == "push" else " ".join(argv[1:])
            mt = re.search(r"hwb=(\S+)", sw)
            self.launched, self.cur = self.t, (mt.group(1) if mt else "", self.mode(mt.group(1) if mt else ""))
            return 0, "done"
        if c == "log":
            if not files_ok:
                return 1, "no answer"
            Path(argv[2]).parent.mkdir(parents=True, exist_ok=True)
            full = self._log()
            if "--append" in argv:  # like devupdate log --append: only the bytes after the local copy
                p = Path(argv[2])
                have = p.read_bytes() if p.exists() else b""
                data = full.encode()
                if len(data) < len(have):
                    have = b""  # the console's file is smaller: recreated
                new = data[len(have):]
                if "--partial" not in argv:
                    new = new[:new.rfind(b"\n") + 1]
                p.write_bytes(have + new)
                self.fetched.append(len(new))
                return 0, f"(+{len(new)} bytes)"
            Path(argv[2]).write_text(full)
            self.fetched.append(len(full))
            return 0, "ok"
        if c == "files" and argv[1] == "ls":
            if not files_ok:
                return 1, "no answer"
            return (0, "-        10 hang_f1.bin\n") if argv[2] == "@/gpuhang" and m == "hang" else (0, "") if argv[2] == "@/gpuhang" else (0, "d 0 x")
        if c == "files" and argv[1] == "get":
            if not files_ok or "crash" in argv[2] and m != "hang":
                return 1, "no such file"
            Path(argv[-1]).parent.mkdir(parents=True, exist_ok=True)
            Path(argv[-1]).write_text("data")
            return 0, "ok"
        return 1, "unknown"


def nosv_manifest(tmp, steps):
    p = Path(tmp) / "m.json"
    p.write_text(json.dumps({"format": 1, "defaults": {"timeout_s": 60, "poll_s": 1, "log_poll_s": 5, "retries": 0,
                                                       "tag": True, "fail_on": ["\\[CRASH\\]"], "start_timeout_s": 30,
                                                       "push_timeout_s": 120, "reboot_wait_s": 90, "fallback_settle_s": 0},
                             "cias": {"dev": "x.cia", "release": "x.cia"}, "steps": steps}))
    return str(p)


class NoSupervisorTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        (Path(self.tmp.name) / "game.cia").write_bytes(b"cia")
        self.steps = [
            {"id": "H0", "phase": "S", "cia": "dev", "switches": "devupdate", "until": "RUN DONE", "est_s": 60},
            {"id": "X1", "phase": "X", "type": "cmd", "kind": "supervisor", "argv": ["supervisor", "status"], "est_s": 20},
            {"id": "X3", "phase": "X", "kind": "supervisor", "switches": "fastboot", "until": "RUN DONE"},
            {"id": "R1", "phase": "A", "switches": "map=a", "until": "RUN DONE", "expect": ["RUN DONE"], "est_s": 90,
             "gate": {"step_ok": "H0"}},
            {"id": "R2", "phase": "A", "switches": "map=b", "until": "RUN DONE", "est_s": 90},
            {"id": "R3", "phase": "A", "switches": "map=c", "until": "RUN DONE", "est_s": 90},
            {"id": "X5", "phase": "Z", "type": "cmd", "kind": "supervisor", "argv": ["supervisor", "reboot"], "destructive": True},
        ]

    def tearDown(self):
        self.tmp.cleanup()

    def sess(self, mode, resume=False, ftp=False, **kw):
        a = make_args(Path(self.tmp.name) / "out", manifest=nosv_manifest(self.tmp.name, self.steps), no_supervisor=True,
                      with_destructive=True, unreach_s=100, hang_wait=20, stall_s=30, restart_wait=20, resume=resume,
                      cia=[f"dev={Path(self.tmp.name) / 'game.cia'}", f"release={Path(self.tmp.name) / 'game.cia'}"], **kw)
        return NoSvConsole(a, mode, ftp)

    def test_full_flow_uses_push_restart_log_and_skips_supervisor_steps(self):
        s = self.sess(lambda tag: "ok")
        self.assertEqual(s.run(), 0)
        st = {r["id"]: r["status"] for r in s.records}
        self.assertEqual(st, {"H0": "PASS", "X1": S.NOSV_SKIP, "X3": S.NOSV_SKIP, "R1": "PASS", "R2": "PASS", "R3": "PASS",
                              "X5": S.NOSV_SKIP})
        verbs = [c[0] for c in s.cmds]
        self.assertEqual(verbs.count("push"), 1)
        self.assertEqual(verbs.count("restart"), 3)
        self.assertNotIn("supervisor", verbs)
        self.assertTrue(any("hwb=R2-1" in " ".join(c) for c in s.cmds if c[0] == "restart"))
        self.assertTrue((Path(self.tmp.name) / "out/results/report.md").exists())

    def test_self_exit_sends_no_restart_and_attach_reads_the_running_game(self):
        s = self.sess(lambda tag: "gone_back")
        trig = {"id": "T1", "phase": "T", "switches": "map=a", "until": "boot:", "timeout_s": 60, "expect_crash": True,
                "self_exit": True, "self_exit_s": 45, "relaunch_s": 45}
        chk = {"id": "C1", "phase": "C", "switches": "map=a", "until": "boot:", "timeout_s": 60, "attach": True,
               "tag": False}
        rec = s.do_run(trig)
        self.assertEqual(rec["status"], "PASS", rec)
        self.assertIn("self exit", rec["detail"])
        verbs = [c[0] for c in s.cmds]
        self.assertEqual(verbs.count("restart"), 1, "only the launch of T1, nothing after the trigger line")
        self.assertIn("boot:", (Path(rec["dir"]) / "live.log").read_text())
        rec2 = s.do_run(chk)
        self.assertEqual(rec2["status"], "PASS", rec2)
        self.assertEqual([c[0] for c in s.cmds].count("restart"), 1, "attach does not restart the game")

    def test_self_exit_fails_when_the_game_keeps_running(self):
        s = self.sess(lambda tag: "ok")
        rec = s.do_run({"id": "T1", "phase": "T", "switches": "map=a", "until": "boot:", "timeout_s": 60,
                        "self_exit": True, "self_exit_s": 20})
        self.assertEqual(rec["status"], "FAIL", rec)
        self.assertIn("did not end by itself", rec["detail"])

    def test_lost_boot_line_is_proved_by_the_ping_args(self):
        s = self.sess(lambda tag: "lost")
        rec = s.do_run({**self.steps[3], "timeout_s": 60})
        self.assertEqual(rec["status"], "PASS", rec)
        self.assertEqual([c[0] for c in s.cmds].count("restart"), 1, "no second attempt")
        self.assertNotIn("reboot", [c[0] for c in s.cmds])
        self.assertIn("RUN DONE", (Path(rec["dir"]) / "latest.log").read_text())

    def test_gameprof_window_header_proves_the_boot(self):
        # gameprof repeats " hwb=TAG" in every window header: a ring that lost the boot line still shows the new run
        tag = "GPSUB_I.gor_01.GA-1"
        win = ("[log: 134051 bytes lost]\n#940 [GAMEPROF]  sysDummyDraw us 127 in camDraw\n"
               "#990 [GAMEPROF] 120 frames: frame 33000 us, 804.000 cycles/us [imiss stall_ibuf] hwb=" + tag + "\n")
        self.assertIsNotNone(re.search(S.tag_line_rx(tag), win))
        self.assertIsNone(re.search(S.tag_line_rx("GPSUB_I.gor_01.GA-2"), win))
        self.assertIsNone(re.search(S.tag_line_rx(tag), win.replace(" hwb=" + tag, "")))

    def test_lost_boot_line_and_old_process_is_no_start(self):
        s = self.sess(lambda tag: "oldproc")
        rec = s.do_run({**self.steps[3], "timeout_s": 60})
        self.assertNotEqual(rec["status"], "PASS")
        self.assertIn("no start", " ".join(a["result"] for a in rec["attempts"]))

    def test_lost_warp_line_ends_on_the_window_lines(self):
        s = self.sess(lambda tag: "lostwarp")
        step = {"id": "B1", "phase": "A", "switches": "map=a", "est_s": 90, "timeout_s": 300,
                "until": r"warp: \S+ [^\n]*at game frame \d+(?:[\s\S]*?gxthread \d frame \d+:){4}",
                "warp_fallback": {"rx": r"gxthread \d frame \d+:", "n": 4}}
        rec = s.do_run(step)
        self.assertEqual(rec["status"], "PASS", rec)
        self.assertLess(s.t, 120, "did not wait for the 300 s timeout")
        self.assertIn("warp line lost", " ".join(a["detail"] for a in rec["attempts"]))

    def test_log_polls_move_only_new_bytes(self):
        s = self.sess(lambda tag: "ok")
        rec = s.do_run({**self.steps[3], "timeout_s": 60})
        self.assertEqual(rec["status"], "PASS")
        text = (Path(rec["dir"]) / "latest.log").read_text()
        self.assertIn("RUN DONE", text)
        # one whole fetch (the boot line wait); every later poll moved only what was new, so the total is the file once
        self.assertEqual(sum(s.fetched), len(text.encode()))
        self.assertGreater(len(s.fetched), 3, "several polls happened")

    def test_pc_suspend_repeats_the_attempt_and_is_no_gpu_failure(self):
        s = self.sess(lambda tag: "ok")
        calls = [0]

        def slept():  # the PC sleeps during the first attempt (between its 2nd and 3rd look at the clock)
            calls[0] += 1
            return 0.0 if calls[0] <= 2 else 100.0

        s.slept = slept
        rec = s.do_run({**self.steps[3], "timeout_s": 60})
        self.assertEqual(rec["status"], "PASS")
        self.assertEqual(len(rec["attempts"]), 1, "the suspended attempt is not counted")
        self.assertEqual([c[0] for c in s.cmds].count("restart"), 2)
        self.assertNotIn("reboot", [c[0] for c in s.cmds])

    def test_hang_waits_for_recovery_pulls_logs_and_goes_on(self):
        s = self.sess(lambda tag: "hang" if tag == "R2-1" else "ok")
        self.assertEqual(s.run(), 1)
        st = {r["id"]: r for r in s.records}
        self.assertEqual(st["R2"]["status"], "FAIL")
        self.assertEqual(st["R2"]["result"], "hang")
        self.assertEqual(st["R3"]["status"], "PASS")
        self.assertTrue((Path(st["R2"]["dir"]) / "direct/gpuhang/hang_f1.bin").exists(), "the dump came over devupdate")
        self.assertIsNone(s.abort)

    def test_hang_with_dev_server_gone_pulls_logs_over_ftp(self):
        s = self.sess(lambda tag: "gone" if tag == "R1-1" else "ok", ftp=True)
        rec = s.do_run({**self.steps[3], "timeout_s": 60})
        self.assertEqual((rec["status"], rec["result"]), ("FAIL", "hang"))
        self.assertIn("some line", (Path(rec["dir"]) / "latest.log").read_text())
        self.assertIsNone(s.abort)

    def test_dev_server_back_after_the_game_restarts_itself(self):
        # the dev server is gone for 35 s (watchdog relaunch): a hang, but the console comes back: no abort, logs pulled
        s = self.sess(lambda tag: "gone_back")
        rec = s.do_run({**self.steps[3], "timeout_s": 120, "expect": []})
        self.assertEqual((rec["status"], rec["result"]), ("FAIL", "hang"))
        self.assertIsNone(s.abort)
        self.assertTrue((Path(rec["dir"]) / "latest.log").exists())

    def test_unreachable_stops_cleanly_and_resume_continues(self):
        s = self.sess(lambda tag: "gone" if tag == "R2-1" else "ok")
        self.assertEqual(s.run(), 2)
        self.assertIn("console unreachable", s.abort)
        done = {r["id"]: r["status"] for r in s.records}
        self.assertEqual(done["R1"], "PASS")
        self.assertNotIn("R3", done)
        self.assertGreaterEqual(s.t, 100, "waited the bounded time before giving up")
        log = (Path(self.tmp.name) / "out/session.log").read_text()
        self.assertIn("console hung: owner power cycle needed", log)
        self.assertIn("--resume", log)
        self.assertIn("--no-supervisor", log)
        # power cycle, resume: finished steps are not run again
        s2 = self.sess(lambda tag: "ok", resume=True)
        self.assertEqual(s2.run(), 1)  # R2 stays FAIL from the hang record
        again = [c for c in s2.cmds if c[0] in ("push", "restart")]
        self.assertFalse(any("R1" in " ".join(c) for c in again))
        self.assertEqual({r["id"]: r["status"] for r in s2.records}["R3"], "PASS")

    def test_console_down_at_start_stops(self):
        s = self.sess(lambda tag: "ok")
        s.up = False
        self.assertEqual(s.run(), 2)
        self.assertEqual(s.records, [])

    def test_plan_lists_skipped_steps_and_estimate(self):
        r = subprocess.run([sys.executable, "-I", str(HERE / "session.py"), "plan", "--manifest", str(HERE / "next.json"),
                            "--no-supervisor", "--with-destructive", "--out", self.tmp.name], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        for sid in ("X1", "X2", "X3", "X4", "X4p", "X5"):
            self.assertRegex(r.stdout, rf"(?m)^{sid}\s.*SKIPPED\(no supervisor\)")
        self.assertRegex(r.stdout, r"(?m)^H0\s+S\s+run\s+2\.0m")
        self.assertIn("skipped (SKIPPED(no supervisor)): X1, X2, X3, X4, X4p, X5", r.stdout)
        self.assertIn("estimated console time", r.stdout)

    def test_dry_fake_without_supervisor(self):
        """fakegame.py alone (no azsv.py): push, restart, log and files over its dev server."""
        import socket
        import subprocess as sp
        import time
        sock = socket.socket()
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
        sock.close()
        sys.path.insert(0, str(HERE))
        import dryrun
        dryrun.fake_cia(Path(self.tmp.name) / "fake.cia")
        g = sp.Popen([sys.executable, str(HERE / "fakegame.py"), "--port", str(port)], stdout=sp.DEVNULL, stderr=sp.STDOUT)
        try:
            self.assertTrue(dryrun.wait_port(port, 15))
            steps = [{"id": "H0", "phase": "S", "cia": "dev", "switches": "devupdate", "until": "updated from", "timeout_s": 30},
                     {"id": "X1", "phase": "X", "type": "cmd", "kind": "supervisor", "argv": ["supervisor", "status"]},
                     {"id": "G1", "phase": "A", "switches": "map=gor_01 gxthreadstats=60", "until": "gxthread \\d frame 61:",
                      "expect": ["gxthread \\d frame 61:"], "timeout_s": 30, "gate": {"step_ok": "H0"}}]
            a = make_args(Path(self.tmp.name) / "fout", manifest=nosv_manifest(self.tmp.name, steps), no_supervisor=True,
                          port=port, sv_port=1, unreach_s=20, hang_wait=2, stall_s=20, restart_wait=10,
                          cia=[f"dev={Path(self.tmp.name) / 'fake.cia'}", f"release={Path(self.tmp.name) / 'fake.cia'}"])
            s = S.Session(a)
            t0 = time.monotonic()
            self.assertEqual(s.run(), 0)
            st = {r["id"]: r["status"] for r in s.records}
            self.assertEqual(st, {"H0": "PASS", "X1": S.NOSV_SKIP, "G1": "PASS"})
            self.assertLess(time.monotonic() - t0, 120)
        finally:
            g.terminate()


class BisectTests(unittest.TestCase):
    """A made-up GPU: the full record hangs; a cut hangs when it includes the culprit draw; skipping it removes the hang."""

    def run_bisect(self, culprit, nonmonotone=False):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)

        def script(i, n, sw, tag):
            cut = re.search(r"gpudrawcut=(\d+)", sw)
            skip = re.search(r"gpudrawskip=(\d+)", sw)
            if culprit is None:
                hang = False
            elif skip:
                hang = int(skip.group(1)) != culprit
            elif cut:
                hang = int(cut.group(1)) > culprit
            else:
                hang = True
            body = boot(tag) + ("[E] GPU hang: fence wait for seq 33\n" if hang else "[I] gxthread 0 frame 901:\n")
            return ("until", body, 0)

        f = Fake(make_args(tmp.name), script)
        st = next(s for s in f.doc["steps"] if s.get("type") == "bisect")
        rec = f.do_bisect(st)
        v = json.loads((Path(rec["dir"]) / "bisect.json").read_text())
        return rec, v, f

    def test_suspect_found_first(self):
        rec, v, f = self.run_bisect(535)
        self.assertEqual((rec["status"], v["culprit"], v["confirmed"]), ("PASS", 535, True))
        self.assertLessEqual(v["runs"], 5, "C1, skip 535, cut 535, cut 536")

    def test_second_suspect(self):
        _, v, _ = self.run_bisect(207)
        self.assertEqual((v["culprit"], v["confirmed"]), (207, True))

    def test_binary_search_when_suspects_wrong(self):
        rec, v, f = self.run_bisect(300)
        self.assertEqual((v["culprit"], v["confirmed"]), (300, True))
        self.assertLessEqual(v["runs"], 2 + 2 + 10 + 2)  # C1, two suspects, ~log2(586) cuts, confirm
        cuts = [int(m.group(1)) for _, _, sw in f.calls for m in [re.search(r"gpudrawcut=(\d+)", sw)] if m]
        self.assertTrue(all(0 < c < 586 for c in cuts))

    def test_no_repro_is_reported_not_failed(self):
        rec, v, _ = self.run_bisect(None)
        self.assertIn("no repro", v["status"])
        self.assertEqual(rec["status"], "PASS")
        self.assertEqual(v["runs"], 1)


SYN_PROBE = """case           group     dng  expected                         result     ms  note
cb_qtm         qtm       3    OK                                OK          5
ib_qtm         qtm       3    OK                                WRONG       7  differs from Azahar
vb_basic       vtx       1    OK                                HANG        0  hang
skipped        misc      1    OK                                -           0
"""
SYN_CALIB = """[memory]
read_seq_16K          1000 ops      1.00 ms       1.00 ns/op      4,000.00 MB/s
read_seq_256K         1000 ops      2.00 ms       2.00 ns/op      2,000.00 MB/s
[branch]
branch_sorted_16K     1000 ops      1.00 ms       1.00 ns/op
branch_random_16K     1000 ops      5.00 ms       5.00 ns/op
"""
SYN_PMU = "branch_random_16K  cycles/op 12.5 dmiss/op 0.10 imiss/op 0.01\n"


class TagLineTests(unittest.TestCase):
    def test_the_old_process_relaunch_line_is_not_a_boot_line(self):
        old = '#136 devupdate: relaunch requested (this title, args "hwb=T3-1 fastboot hangtest=slow:120")\n'
        new = '#2 TTYD 3DS v0, switches "hwb=T3-1 fastboot hangtest=slow:120"\n'
        self.assertIsNone(re.search(S.tag_line_rx("T3-1"), old))
        self.assertIsNotNone(re.search(S.tag_line_rx("T3-1"), old + new))


class ConsoleLogFormatTests(unittest.TestCase):
    """The console log of 2026-12-01: the boot line holds 256 characters (the tag at the end of a long switch list was
    cut) and the gxthread line has a translator field before render."""
    LINE = ("#9 gxthread 0 frame {f}: game us: frame 36289 busy 26814 fences 0 idle 9475 | translator 0 (copydisp 0) "
            "render 15385 (core 2 42%) | rec 0\n")

    def test_tag_goes_first(self):
        s = {"id": "SP.gor_01w.best", "type": "run", "switches": "map=gor_01 padscript=" + "wait*50," * 40 + " fastboot"}
        e, tag, _ = Fake(make_args(tempfile.mkdtemp()), None).entry_for(s, 1)
        self.assertEqual(e["switches"].split()[0], f"hwb={tag}")

    def test_cut_tag_and_translator_field(self):
        cut = ('#2 TTYD 3DS, switches "map=gon_02 story=30 battle=1 hwb=SP.battle.#3 boot: argc 0\n'
               "#5 warp: gon_02  (switch) at game frame 567\n")
        text = cut + "".join(self.LINE.format(f=f) for f in range(61, 1200, 60))
        rows = S.hw_baseline.parse(text, "SP.battle.best-1", 781, 3, 180)
        self.assertEqual([r["end"] for r in rows], [841, 901, 961])
        rows = S.hw_baseline.parse(text.replace("hwb=SP.battle.#3", "hwb=SP.battle.best-1"), "SP.battle.best-1", 781, 3, 180)
        self.assertEqual(len(rows), 3)


class CollectorTests(unittest.TestCase):
    def test_parsers(self):
        p = collect.parse_probe(SYN_PROBE)
        self.assertEqual(p["cb_qtm"]["result"], "OK")
        self.assertEqual(p["ib_qtm"]["result"], "WRONG")
        self.assertEqual(p["vb_basic"]["result"], "HANG")
        self.assertEqual(p["skipped"]["result"], "-")
        c = collect.parse_calib(SYN_CALIB)
        self.assertEqual(c["read_seq_256K"]["ns"], 2.0)
        self.assertEqual(c["branch_random_16K"]["group"], "branch")
        self.assertEqual(collect.parse_pmu(SYN_PMU)["branch_random_16K"]["cycles"], 12.5)

    def make_session(self, tmp):
        root = Path(tmp)
        (root / "fetched").mkdir()
        (root / "fetched/gpuprobe.txt").write_text(SYN_PROBE)
        (root / "fetched/calib.txt").write_text(SYN_CALIB)
        (root / "fetched/calib_pmu.txt").write_text(SYN_PMU)
        recs = []
        for cfg, base in (("D", 33000), ("K", 30000), ("D", 33500)):
            rid = f"A4.gor_01.{cfg}"
            tag = f"{rid}-1"
            log = root / f"{rid}_{base}.log"
            log.write_text(boot(tag, "map=gor_01") + window(2, 781, base, 20000) + window(2, 841, base, 20000)
                           + window(2, 901, base, 20000))
            recs.append({"id": rid + ("_r2" if base == 33500 else ""), "type": "run", "kind": "baseline", "phase": "A",
                         "status": "PASS", "tag": tag, "log": str(log), "attempts": [{"n": 1}],
                         "meta": {"group": "A4", "scene": "gor_01", "config": cfg, "repeat": 2 if base == 33500 else 1,
                                  "first": 781, "windows": 3}})
        bd = root / "steps/C"
        bd.mkdir(parents=True)
        (bd / "bisect.json").write_text(json.dumps({
            "status": "culprit found (suspect)", "culprit": 535, "confirmed": True, "runs": 4,
            "table": [{"label": "C1_repro", "extra": "", "k": None, "hang": True, "hang_lines": 2, "result": "until", "log": ""}]}))
        recs.append({"id": "C", "type": "bisect", "kind": "bisect", "phase": "C", "status": "PASS", "dir": str(bd),
                     "attempts": []})
        recs.append({"id": "G8", "type": "run", "kind": "", "phase": "G", "status": "SKIP", "why": "probe ib_qtm=WRONG",
                     "attempts": []})
        recs.append({"id": "E1b", "type": "run", "kind": "updater", "phase": "E", "status": "FAIL", "why": "no 'updated from'",
                     "attempts": [], "manual": "look at the updater screen"})
        (root / "steps.json").write_text(json.dumps(recs))
        return root

    def test_collect_writes_report_and_patches_without_touching_docs(self):
        repo = Path(__file__).resolve().parents[3]
        docs_before = {p: p.read_bytes() for p in (repo / "docs").glob("PORT_3DS_*.md")}
        with tempfile.TemporaryDirectory() as tmp:
            root = self.make_session(tmp)
            doc = json.loads((HERE / "manifest.json").read_text())
            res = collect.collect(root, root / "results", doc, repo)
            report = (res / "report.md").read_text()
            data = json.loads((res / "results.json").read_text())
            self.assertIn("ib_qtm", report)
            self.assertIn("WRONG", report)
            self.assertIn("culprit draw **535**", report)
            self.assertIn("branch_random_16K", report)
            self.assertIn("Still manual", report)
            self.assertIn("look at the updater screen", report)
            self.assertEqual(data["bisect"]["culprit"], 535)
            self.assertEqual(data["steps"]["G8"], "SKIP")
            self.assertTrue((res / "baseline.md").is_file())
            patches = {p.name for p in (res / "patches").glob("*.patch")}
            self.assertIn("PORT_3DS_TESTING.patch", patches)
            for p in (res / "patches").glob("*.patch"):
                self.assertIn("--- a/docs/", p.read_text())
            # the D rows: both D runs appear, the noise is in the report
            self.assertIn("| K |", (res / "baseline.md").read_text())
            self.assertIn("Runs: hang lines, pace, VRAM", report)
        for p, b in docs_before.items():
            self.assertEqual(p.read_bytes(), b, f"{p.name} was modified")

    def test_flat_read_rows_warn(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = self.make_session(tmp)
            flat = "[memory]\n" + "".join(f"{n}  1000 ops 1.00 ms 1.00 ns/op 1.00 MB/s\n" for n in
                                          ("read_seq_16K", "read_seq_256K", "read_seq_1M", "read_seq_16M"))
            (root / "fetched/calib.txt").write_text(flat)
            res = collect.collect(root, root / "results", json.loads((HERE / "manifest.json").read_text()),
                                  Path(__file__).resolve().parents[3])
            self.assertIn("read rows are flat", (res / "report.md").read_text())

    def test_empty_session_still_reports(self):
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "steps.json").write_text("[]")
            res = collect.collect(tmp, Path(tmp) / "results", json.loads((HERE / "manifest.json").read_text()),
                                  Path(__file__).resolve().parents[3])
            self.assertIn("No gpuprobe.txt fetched", (res / "report.md").read_text())


class GpuRebootTests(unittest.TestCase):
    """A dead-GPU failure with a live dev server sends `devupdate reboot`; anything else does not."""

    def make(self, tmp, answers, **kw):
        kw.setdefault("gpu_reboot", True)
        s = S.Session(make_args(tmp, **kw))
        s.nosv = True
        s.sent = []

        def dev(argv, timeout=120):
            s.sent.append(argv)
            return answers.get(argv[0], (0, "ok"))

        s.devupdate = dev
        return s

    def test_signature_with_live_server_reboots(self):
        with tempfile.TemporaryDirectory() as tmp:
            s = self.make(tmp, {})
            self.assertTrue(s.gpu_reboot("fail_on matched", "x\nthe GPU did not finish a frame\n"))
            self.assertEqual([a[0] for a in s.sent], ["ping", "reboot"])
            self.assertIn("devupdate reboot", (Path(tmp) / "session.log").read_text())

    def test_each_signature(self):
        for text in ("gxsplit: the decode thread is stuck", "HANG no P3D completion", "the GPU did not finish a frame"):
            with tempfile.TemporaryDirectory() as tmp:
                self.assertTrue(self.make(tmp, {}).gpu_reboot("", text), text)

    def test_watchdog_crash_and_no_start_reboot(self):
        for why, text in (("", "[CRASH] watchdog: no frame for 10 s\n"),
                          ("", "[CRASH] x\ngpu: render phase 0 rec 1 busy 1 done 0 game frame 1 last gpu call frame_end\n"),
                          ("loop result no start: no new boot line", "")):
            with tempfile.TemporaryDirectory() as tmp:
                s = self.make(tmp, {})
                self.assertTrue(s.gpu_reboot(why, text), (why, text))
                self.assertEqual([a[0] for a in s.sent], ["ping", "reboot"])

    def test_crash_without_busy_render_does_not_reboot(self):
        with tempfile.TemporaryDirectory() as tmp:
            s = self.make(tmp, {})
            self.assertFalse(s.gpu_reboot("", "[CRASH] x\ngpu: render phase 0 rec 1 busy 0 done 0\n"))
            self.assertEqual(s.sent, [])

    def test_other_failures_do_not_reboot(self):
        with tempfile.TemporaryDirectory() as tmp:
            s = self.make(tmp, {})
            self.assertFalse(s.gpu_reboot("expected line missing", "[CRASH] data abort\n"))
            self.assertEqual(s.sent, [])

    def test_dead_server_no_reboot_command(self):
        with tempfile.TemporaryDirectory() as tmp:
            s = self.make(tmp, {"ping": (2, "no connection")})
            self.assertFalse(s.gpu_reboot("", "the GPU did not finish a frame"))
            self.assertEqual([a[0] for a in s.sent], ["ping"])

    def test_reboot_that_fails_and_the_cap(self):
        with tempfile.TemporaryDirectory() as tmp:
            s = self.make(tmp, {"reboot": (3, "no answer")}, max_gpu_reboots=1)
            self.assertFalse(s.gpu_reboot("", "the GPU did not finish a frame"))
            self.assertFalse(s.gpu_reboot("", "the GPU did not finish a frame"))
            self.assertEqual([a[0] for a in s.sent].count("reboot"), 1)

    def test_default_is_no_reboot(self):
        with tempfile.TemporaryDirectory() as tmp:
            s = self.make(tmp, {}, gpu_reboot=False)
            self.assertFalse(s.gpu_reboot("", "the GPU did not finish a frame"))
            self.assertEqual(s.sent, [])

    def test_switch_off(self):
        with tempfile.TemporaryDirectory() as tmp:
            s = self.make(tmp, {}, no_gpu_reboot=True)
            self.assertFalse(s.gpu_reboot("", "the GPU did not finish a frame"))
            self.assertEqual(s.sent, [])


class RebootWaitTests(unittest.TestCase):
    """devupdate.py reboot_wait: the old server must go away first, then the game must answer again."""

    def test_waits_for_gone_then_back(self):
        du = S.du
        seq = iter([("pong",), None, ("pong2",)])
        real = du.wait_ping
        du.wait_ping = lambda args, seconds: (lambda r: r[0] if r else None)(next(seq))
        try:
            with redirect_stdout(io.StringIO()):
                self.assertEqual(du.reboot_wait(argparse.Namespace(), 30), "pong2")
        finally:
            du.wait_ping = real


if __name__ == "__main__":
    unittest.main(verbosity=1)
