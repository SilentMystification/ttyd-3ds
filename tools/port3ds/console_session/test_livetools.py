#!/usr/bin/env python3
"""Host tests of the scene and live log splitting (hw_baseline.parse_scenes / parse_live) and the `set` wire format.
    python3 tools/port3ds/console_session/test_livetools.py"""
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE))

import hw_baseline  # noqa: E402


def win(end, frame_us=30000):
    return f"gxthread 0 frame {end}: game us: frame {frame_us} busy 20000 fences 100 idle 5000 | render 9000"


def log(*lines):
    return "\n".join(["boot hwb=T1 switches \"scenes=a;b\""] + list(lines))


class Parse(unittest.TestCase):
    def test_scenes_split_and_settle(self):
        lines = ["scene 1/2: gor_01 at game frame 100", "scene 1/2: up at game frame 140"]
        lines += [win(e) for e in (181, 241, 301, 361)]
        lines += ["scene 2/2: pik_00 at game frame 400", "scene 2/2: up at game frame 450"]
        lines += [win(e, 40000) for e in (481, 541, 601)] + ["scenes: done at game frame 700"]
        segs = hw_baseline.parse_scenes(log(*lines), "T1", settle=60)
        self.assertEqual([g["label"] for g in segs], ["1/2 gor_01", "2/2 pik_00"])
        # a window counts when it starts >= up + 60: scene 1 from window end 261 (frames 201..): ends 301, 361 (241 starts at 181 < 200)
        self.assertEqual([r["end"] for r in segs[0]["rows"]], [301, 361])
        self.assertEqual([r["end"] for r in segs[1]["rows"]], [601])
        self.assertAlmostEqual(segs[1]["rows"][0]["frame"], 40.0)

    def test_scene_windows_never_cross(self):
        lines = ["scene 1/2: a at game frame 0", "scene 1/2: up at game frame 0", win(61), win(121),
                 "scene 2/2: b at game frame 130", "scene 2/2: up at game frame 150", win(181), win(241), win(301)]
        segs = hw_baseline.parse_scenes(log(*lines), "T1", settle=0)
        self.assertEqual([r["end"] for r in segs[0]["rows"]], [61, 121])
        self.assertEqual([r["end"] for r in segs[1]["rows"]], [241, 301])  # 181 started at 121 < 150

    def test_live_phases(self):
        lines = ["scene 1/1: gor_01 at game frame 50", "scene 1/1: up at game frame 90"]
        lines += [win(e) for e in (121, 181, 241, 301)]
        lines += ["live: npcmemo=1 at game frame 330"] + [win(e, 25000) for e in (361, 421, 481)]
        lines += ["live: npcmemo=0 at game frame 500"] + [win(e) for e in (541, 601)]
        segs = hw_baseline.parse_live(log(*lines), "T1")
        self.assertEqual([g["label"] for g in segs], ["start", "npcmemo=1", "npcmemo=0"])
        self.assertEqual([r["end"] for r in segs[0]["rows"]], [301])  # settle_first 120: end >= 90 + 120 + 60
        self.assertEqual([r["end"] for r in segs[1]["rows"]], [421, 481])  # 361 started at 301 < 330
        self.assertEqual([r["end"] for r in segs[2]["rows"]], [601])
        self.assertAlmostEqual(hw_baseline.seg_mean(segs[1]["rows"])["frame"], 25.0)

    def test_other_run_ignored(self):
        text = "boot hwb=OLD switches x\nscene 1/1: up at game frame 1\n" + win(61) + "\n" + log(
            "scene 1/1: a at game frame 5", "scene 1/1: up at game frame 9", win(121))
        segs = hw_baseline.parse_scenes(text, "T1", settle=0)
        self.assertEqual(len(segs), 1)
        self.assertEqual([r["end"] for r in segs[0]["rows"]], [121])


class Wire(unittest.TestCase):
    def test_set_command_header(self):
        import importlib.util
        spec = importlib.util.spec_from_file_location("devupdate", HERE.parents[2] / "libs/ctr-devkit/devupdate/devupdate.py")
        du = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(du)
        pkt = du.header("set", args=b"npcmemo=1")
        self.assertEqual(len(pkt), 64)
        self.assertEqual(int.from_bytes(pkt[6:8], "little"), 8)
        self.assertEqual(int.from_bytes(pkt[20:24], "little"), len(b"npcmemo=1"))


if __name__ == "__main__":
    unittest.main()
