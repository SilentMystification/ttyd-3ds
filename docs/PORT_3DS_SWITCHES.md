# Temporary A/B switches

Rule: docs/AGENT_RULES.md, "Switch lifecycle". Every A/B switch is removed after its console test: the winner stays as
plain code, the loser is deleted.

| Switch | Added | A/B status | Decision | Removal |
|---|---|---|---|---|
| `pacing` (0 old, 1 new; default 0) | branch `pacing`, 2026-11-30 | Azahar sanity only; console A/B open (`hw_baseline.py --configs D,P,K,KP`) | - | Winner 1: delete `s_pacing` and the `!s_pacing` term in `render_record` (plat/gpu.c), keep `pace_before_present` unconditional, drop `P`/`KP` from hw_baseline.py. Winner 0: delete `pace_before_present`'s wait (keep the counters), `s_pacing`, `P`/`KP`. |

`pacing`: plat/gpu.c, "Frame pacing". 0: C3D_FrameSync (next vblank of both screens) before the first record of each
frame. 1: no wait before the replay; one top-screen vblank wait before the present's C3D_FrameEnd, only while the last
swap is still pending. The `pace` log line and the HUD's `shown` / `lat` fields are Debug-mode counters, not switches.
