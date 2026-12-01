"""One boot, many measurements: the "scenes" and "liveab" step types of session.py (docs/PORT_3DS_TESTING.md,
"Scene list and live changes"). Kept in its own module so session.py changes stay small: Session inherits LiveMixin.

  {"id": "SC1", "type": "scenes", "scenes": "gor_01;pik_00;battle", "config": "D", "dwell": 300, "min_windows": 2}
      One launch, the game warps from scene to scene by itself (switches scenes= and scenedwell=); the windows are split
      per scene by the "scene K/N: up" log lines (hw_baseline.parse_scenes).

  {"id": "LV1", "type": "liveab", "scene": "gor_01", "config": "B", "key": "npcmemo", "a": 0, "b": 1,
   "windows": 3, "cycles": 2}
      One launch in the scene with key=A; every `windows` windows the tool sends `devupdate.py set key=<value>` (A, B, A, B
      ...: 2 * cycles phases). The game applies it at a frame boundary and logs "live: key=value at game frame F"; the
      windows are split per phase by those lines (hw_baseline.parse_live). Only the keys of the game's live allow-list
      (port3ds/game/test_live.c) are accepted; a refused key fails the step with the console's reason.

Both run over the game's own dev server (restart, log, set): no supervisor is needed; with one, a failed attempt is
recovered as for any run step."""
import json
import re
import time
from pathlib import Path

import hw_baseline

SCENES_DONE = r"scenes: done at game frame"


def fmt_mean(rows):
    m = hw_baseline.seg_mean(rows)
    return (f"{m['frame']:.1f} | {m['busy']:.1f} | {m['render']:.1f}" if m else "- | - | -")


class LiveMixin:
    def cfg_text(self, name):
        table = {**hw_baseline.CONFIGS, **self.doc.get("extra_configs", {})}
        by_lower = {k.lower(): k for k in table}
        by_lower.update({k.lower(): v for k, v in hw_baseline.ALIASES.items()})
        return table[by_lower.get(str(name).lower(), name)]

    def live_common(self, s):
        """The switch words every scene or live run has: story, config, extra, the window size, fastboot, livelog."""
        words = []
        story = s.get("story", 30)
        if story is not None:
            words.append(f"story={story}")
        words += [self.cfg_text(s.get("config", "D")), s.get("extra", ""), f"gxthreadstats={hw_baseline.WINDOW}", "fastboot",
                  "livelog"]
        return [w for w in words if w]

    # ---- scenes ----
    def scenes_run_step(self, s):
        scenes = s["scenes"] if isinstance(s["scenes"], str) else ";".join(s["scenes"])
        names = [x for x in scenes.split(";") if x]
        dwell = int(s.get("dwell", 300))
        words = [f"scenes={scenes}", f"scenedwell={dwell}", *self.live_common(s)]
        if any(x.startswith("battle") for x in names) and "btlauto=" not in " ".join(words):
            words.append("btlauto=perfect")
        keep = ("id", "phase", "title", "retries", "fail_on", "expect", "cia", "tag")
        return {**{k: v for k, v in s.items() if k in keep}, "type": "run", "kind": "scenes",
                "switches": " ".join(words), "until": SCENES_DONE,
                "timeout_s": s.get("timeout_s", 150 + len(names) * (dwell // 4 + 60)),
                "meta": {"scenes": names, "dwell": dwell, "settle": int(s.get("settle", 60)),
                         "min_windows": int(s.get("min_windows", 2))}}

    def live_verdict(self, s, r):
        """Scenes: every scene has at least min_windows windows. (Liveab does its own checks in do_liveab.)"""
        m = s["meta"]
        segs = hw_baseline.parse_scenes(r["text"], r["tag"], m["settle"])
        if len(segs) < len(m["scenes"]):
            return False, f"only {len(segs)} of {len(m['scenes'])} scenes came up"
        short = [g["label"] for g in segs if len(g["rows"]) < m["min_windows"]]
        if short:
            return False, f"fewer than {m['min_windows']} windows in: {', '.join(short)}"
        return True, ""

    def do_scenes(self, s):
        step = self.scenes_run_step(s)
        rec = self.do_run(step)
        rec["type"], rec["kind"] = "scenes", "scenes"
        log = Path(rec.get("log", ""))
        if log.is_file() and rec.get("tag"):
            segs = hw_baseline.parse_scenes(log.read_text(errors="replace"), rec["tag"], step["meta"]["settle"])
            out = Path(rec["dir"])
            (out / "scenes.json").write_text(json.dumps(segs, indent=1))
            head = ["| scene | mark frame | windows | frame ms | core-0 busy ms | render ms |", "|---|---|---|---|---|---|"]
            lines = [f"| {g['label']} | {g['mark']} | {len(g['rows'])} | {fmt_mean(g['rows'])} |" for g in segs]
            (out / "scenes.md").write_text("\n".join(head + lines) + "\n")
            rec["scenes"] = [{"label": g["label"], "windows": len(g["rows"]), **hw_baseline.seg_mean(g["rows"])} for g in segs]
            self.log(f"[{s['id']}] " + "; ".join(f"{g['label']}: {len(g['rows'])} windows, frame "
                                                  f"{hw_baseline.seg_mean(g['rows']).get('frame', 0):.1f} ms" for g in segs))
        return rec

    # ---- live A/B ----
    def live_launch(self, e, logf):
        """restart with the switches (retried while the title relaunches), then wait for this run's boot line.
        Returns (ok, text, why)."""
        end = self.now() + self.restart_wait
        while True:
            rc, out = self.devupdate(["restart", *e["switches"].split()], timeout=90)
            if rc == 0:
                break
            if self.now() >= end:
                return False, "", f"restart failed rc {rc}: {' '.join(out.split())[-120:]}"
            self.sleep(10)
        tag = re.search(r"hwb=(\S+)", e["switches"]).group(1)
        end = self.now() + e["start_timeout_s"]
        while self.now() < end:
            text = self.fetch_log(logf, fresh=True)
            if text is not None and f"hwb={tag}" in text:
                return True, text, ""
            self.sleep(min(e["poll_s"], 5))
        return False, "", "no new boot line"

    def do_liveab(self, s):
        key, a, b = s["key"], str(s["a"]), str(s["b"])
        wins = int(s.get("windows", 3))
        phases = [a if i % 2 == 0 else b for i in range(2 * int(s.get("cycles", 2)))]
        settle_first = int(s.get("settle", 120))
        dwell = 10 ** 6
        words = [f"scenes={s['scene']}", f"scenedwell={dwell}", *self.live_common(s)]
        words = [w for x in words for w in x.split() if not w.startswith(f"{key}=")] + [f"{key}={a}"]  # the config's own value yields
        if s["scene"].startswith("battle") and "btlauto=" not in " ".join(words):
            words.append("btlauto=perfect")
        step = {"id": s["id"], "switches": " ".join(words), "until": "", "tag": True,
                "timeout_s": s.get("timeout_s", 240 + len(phases) * (wins + 1) * 12)}
        e, tag, name = self.entry_for(step, 1)
        adir = self.out / "steps" / re.sub(r"[^A-Za-z0-9._-]", "_", s["id"]) / "attempt1"
        adir.mkdir(parents=True, exist_ok=True)
        logf = adir / "latest.log"
        rec = {"id": s["id"], "type": "liveab", "kind": "liveab", "phase": s.get("phase", ""), "title": s.get("title", ""),
               "meta": {}, "attempts": [], "manual": s.get("manual", ""), "tag": tag, "dir": str(adir), "log": str(logf),
               "result": "", "detail": ""}
        self.log(f"[{s['id']}] live A/B {key}: phases {'/'.join(phases)}, {wins} windows each: {e['switches']}")

        def finish(ok, why, text=""):
            if text:  # one last incremental fetch: the lines written since the previous poll
                last = self.fetch_log(logf, final=True)
                text = last if last is not None else text
            segs = hw_baseline.parse_live(text, tag, 0, settle_first) if text else []
            rec["segments"] = [{k: g[k] for k in ("label", "key", "value", "mark")} | {"windows": len(g["rows"]),
                                **hw_baseline.seg_mean(g["rows"])} for g in segs]
            head = ["| phase | value | mark frame | windows | frame ms | core-0 busy ms | render ms |", "|---|---|---|---|---|---|---|"]
            lines = [f"| {i} | {g['value'] if g['value'] is not None else a} | {g['mark']} | {len(g['rows'])} | "
                     f"{fmt_mean(g['rows'])} |" for i, g in enumerate(segs)]
            sums = []
            for val, tagname in ((a, "A"), (b, "B")):
                ms = [hw_baseline.seg_mean(g["rows"]) for i, g in enumerate(segs)
                      if (g["value"] if g["value"] is not None else a) == val and g["rows"]]
                if ms:
                    sums.append(f"| {tagname} ({key}={val}) mean of {len(ms)} phases | | | | "
                                f"{sum(m['frame'] for m in ms) / len(ms):.2f} | {sum(m['busy'] for m in ms) / len(ms):.2f} | "
                                f"{sum(m['render'] for m in ms) / len(ms):.2f} |")
            (adir / "liveab.md").write_text("\n".join(head + lines + sums) + "\n")
            (adir / "liveab.json").write_text(json.dumps(segs, indent=1))
            if text:
                logf.write_text(text)
            for ln in sums:
                self.log("  " + ln)
            rec.update(status="PASS" if ok else "FAIL", why="" if ok else why, result="until" if ok else "fail",
                       detail=why)
            rec["attempts"].append({"n": 1, "result": rec["result"], "detail": why, "ok": ok, "why": why, "tag": tag,
                                    "dir": str(adir)})
            self.log(f"[{s['id']}] {'PASS' if ok else 'FAIL'} {why}")
            return rec

        ok, text, why = self.live_launch(e, logf)
        if not ok:
            return finish(False, why)
        end = self.now() + e["timeout_s"]
        sent, sent_at = 0, self.now()
        last_len, last_change = len(text), self.now()
        while True:
            segs = hw_baseline.parse_live(text, tag, 0, settle_first)
            scope = text[text.rfind(f"hwb={tag}"):]
            if "[CRASH]" in scope:
                return finish(False, "[CRASH] in latest.log", text)
            n = len(segs)
            if n and len(segs[-1]["rows"]) >= wins:
                if n >= len(phases):
                    if all(len(g["rows"]) >= wins for g in segs):
                        return finish(True, "", text)
                    return finish(False, "a phase has too few windows", text)
                if n == sent + 1:
                    rc, out = self.devupdate(["set", f"{key}={phases[n]}"], timeout=60)
                    if rc != 0:
                        return finish(False, f"set {key}={phases[n]} refused: {' '.join(out.split())[-140:]}", text)
                    sent, sent_at = sent + 1, self.now()
            if sent >= n and self.now() - sent_at > 60 and sent > 0:
                return finish(False, f"no 'live: {key}=' line within 60 s of set number {sent}", text)
            if self.now() >= end:
                return finish(False, f"timeout after {e['timeout_s']} s with {n} of {len(phases)} phases", text)
            if self.now() - last_change >= self.stall_s:
                return finish(False, f"latest.log did not grow for {self.stall_s} s (hang?)", text)
            self.sleep(e["log_poll_s"])
            new = self.fetch_log(logf)
            if new is not None:
                text = new
                if len(text) != last_len:
                    last_len, last_change = len(text), self.now()
