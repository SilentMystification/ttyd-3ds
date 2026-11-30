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
            f"translator 4000 (copydisp 100) render 9000\n[I] gxthread   render (last frame): 9500 us, 700 of them\n")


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
        for word in ("probesafe", "probe=qtm", "calibpmu", "texdt=2", "heaplog", "gpucore=1", "noqtm"):
            self.assertIn(word, sw)
        cfgs = {s["meta"]["config"] for s in self.steps if s.get("kind") == "baseline"}
        for c in ("D", "K", "I", "g1", "kg1", "parD", "allD", "old", "noqtm", "recheap"):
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

    def test_no_hazard_by_default(self):
        """gxthread=2 hangs the console GPU: no default step carries it; the hazard steps need --with-hazard."""
        for s in self.steps:
            self.assertNotIn("gxthread=2", s.get("switches", "").split(), s["id"])
        t2 = tempfile.TemporaryDirectory()
        s2 = S.Session(make_args(t2.name, with_hazard=True))
        hz = [s for s in s2.plan() if s.get("hazard")]
        self.assertTrue(hz and all("gxthread=2" in s["switches"].split() for s in hz))
        t2.cleanup()

    def test_unflagged_hazard_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            doc = json.loads((HERE / "manifest.json").read_text())
            doc["steps"] = [{"id": "Q", "phase": "D", "type": "baseline", "scenes": "gor_01", "configs": ["C3"]}]
            m = Path(tmp) / "m.json"
            m.write_text(json.dumps(doc))
            with self.assertRaises(SystemExit):
                S.Session(make_args(tmp, manifest=str(m))).plan()

    def test_smoke_manifest(self):
        with tempfile.TemporaryDirectory() as tmp:
            steps = S.Session(make_args(tmp, manifest=str(HERE / "smoke.json"))).plan()
        ids = [s["id"] for s in steps]
        self.assertEqual(ids[0], "S0")
        sm = [s for s in steps if s["id"].startswith("SM.")]
        self.assertEqual({(s["meta"]["scene"], s["meta"]["config"]) for s in sm},
                         {(sc, c) for sc in ("gor_01", "battle") for c in ("D", "P", "gpuplace", "efb608")})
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
        self.assertEqual(H.HAZARD, {"C3"})
        for name in ("g1", "parD", "allD", "front0", "vsh0", "gxvsh0", "trust0", "copy0", "gxcache0", "fence0", "lean1",
                     "sync1", "P", "KP", "gpustore", "gpuclean", "gpuplace", "gpuplacek", "gpuall", "efb608"):
            self.assertIn(name, H.CONFIGS)
            self.assertNotIn("gxthread", H.CONFIGS[name])
        self.assertNotIn("dlspread", H.CONFIGS["old"], "dlspread is 0 by default")
        self.assertEqual(H.resolve(["par", "ALL", "gpucore1"]), (["parD", "allD", "g1"], []))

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
        for want in (("B0", "D"), ("PC", "KP"), ("GC", "gpuclean"), ("GC", "gpustore"), ("HS", "vstrideold"), ("EB", "EV2"),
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
        self.assertLess(total, 3.5 * 3600)
        worst = sum(s.get("timeout_s", 300) * (s.get("retries", self.s.defaults["retries"]) + 1) for s in self.steps)
        self.assertLess(worst, 24 * 3600)

    def test_pause_scene_enters_after_the_console_warp(self):
        ns = [s for s in self.steps if s["id"].startswith("NS.pause_hw.")]
        self.assertEqual(len(ns), 2)
        self.assertIn("padscript=wait*900,start*3", ns[0]["switches"])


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
            body = boot(tag) + ("[E] GPU hang: fence wait for seq 33\n" if hang else "[I] gxthread 2 frame 901:\n")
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


if __name__ == "__main__":
    unittest.main(verbosity=1)
