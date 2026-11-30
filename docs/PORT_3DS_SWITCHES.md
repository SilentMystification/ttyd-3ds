# Temporary A/B switches

Rule: docs/AGENT_RULES.md, "Switch lifecycle". Every A/B switch is removed after its console test: the winner stays as
plain code, the loser is deleted.

| Switch | Added | A/B status | Decision | Removal |
|---|---|---|---|---|
| `pacing` (0 old, 1 new; default 0) | branch `pacing`, 2026-11-30 | Azahar sanity only; console A/B open (`hw_baseline.py --configs D,P,K,KP`) | - | Winner 1: delete `s_pacing` and the `!s_pacing` term in `render_record` (plat/gpu.c), keep `pace_before_present` unconditional, drop `P`/`KP` from hw_baseline.py. Winner 0: delete `pace_before_present`'s wait (keep the counters), `s_pacing`, `P`/`KP`. |
| `efbpack` (0 old, 1 packed D24S8, 2 packed D24; default 0) | branch `vrampack`, 2026-11-30 | Azahar: byte-identical EFB and screen shots against 0; console A/B open (`hw_baseline.py --configs D,E1,E2,VT,EV2`) | - | Winner 2 (or 1): make the packed layout plain code: delete `s_efbpack`, the `!s_efbpack` branches in `plat_gpu_init`, the separate `SCRATCH_BYTES` allocation, the `s_efbpack` test in `draw_rect_quad` and `present` (keep the packed side); keep `s_depth24` only if 2 wins (else drop it and the D24 branches in `capture_depth` and stereo.c `read_grid`/`s_depth_tex`); drop `E1`/`E2`/`VT`/`EV2` from hw_baseline.py; also delete `efb608` (below). Winner 0: delete `efb_pack_create`, `EFB_WIN_*`, `s_clip_y0/y1` (back to `REGION_H`), `s_win_m0/rows`, `s_depth24`, `s_scratch_in_screen`, the StereoInit fields `win_m0/win_rows/depth24`, the configs. |
| `efb608` (default 0) | 2026-11-29 (QTM.md "The EFB as 512x608") | Azahar: not byte-identical (13-660 pixels a frame); console A/B was approved | superseded by `efbpack` (same VRAM saved or more, identical picture) | Delete with the `efbpack` decision: `s_efb608`, `s_target_h`/`s_region_h`/`s_efb_xoff` back to constants, `VIEW_V0`, StereoInit `target_h`/`region_h`, the present's `k` scale, manifest item D6. |

`efbpack`: plat/gpu.c `efb_pack_create`. The EFB target keeps the 512x1024 geometry of 0 (same viewport, scissor, texel
coordinates), but only memory rows 312..935 (viewport rows 88..711: the 608 EFB rows, the black row each side the
bilinear copies read, rounded to tiles) are allocated; the declared rows around them are other VRAM that the GPU
never touches (draws scissored to the rows, the present scissored to the picture, clears clamped, copies, captures and
stereo read the window only). The copy scratch lives in the screen target's memory (cleared again after a strip copy).
2: depth D24 (stencil is never used). VRAM free at boot (Azahar): 1510 KB (0) -> 3678 KB (2), largest block 2112 KB.

`pacing`: plat/gpu.c, "Frame pacing". 0: C3D_FrameSync (next vblank of both screens) before the first record of each
frame. 1: no wait before the replay; one top-screen vblank wait before the present's C3D_FrameEnd, only while the last
swap is still pending. The `pace` log line and the HUD's `shown` / `lat` fields are Debug-mode counters, not switches.
