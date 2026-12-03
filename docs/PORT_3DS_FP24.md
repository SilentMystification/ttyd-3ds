# fp24 on the whole stack

Owner rule (2026-12-03): use float24 math throughout the whole stack to prevent seams.

The PICA200 vertex shader computes in float24 (1 sign, 7 exponent, 16 mantissa bits). A seam appears where one shared
vertex or edge is computed by two paths that round or order the work differently. This file lists the paths, the one
conversion rule and the rule for new code.

## The rule

1. One f32 -> f24 conversion: `pica_f24_val()` in `port3ds/plat/pica_enc.h` (value as float) and `pica_f24()` (the
   24-bit word). They agree bit for bit.
2. Rounding choice: truncate the mantissa from 23 to 16 bits (toward zero). Reason: it is what libctru `f32tof24`
   does, what citro3d uses for uniforms, and what the GPU's float32 uniform mode (config bit 31) and attribute fetch
   are taken to do. A different rule on the CPU would put the CPU value one f24 step away from the value the GPU
   keeps. `pica_f24_val` also flushes |v| < 2^-63 to signed zero and clamps |v| >= 2^64 (inf, NaN included) to
   exponent 127. It is idempotent.
   Not verified on the console: whether the hardware truncates or rounds in float32 uniform mode. If a console test
   shows rounding, change only `pica_f24` and `pica_f24_val` (and the libctru check in gpu.c).
3. Every uniform row goes through it: `vunif_u` in `plat/gpu.c` is the single choke point for the shader rows (the D
   path, the SP path, nmap/nanim/nspr, `gxcall` and the delta rows of `c2cut` all call `vsh_const_rows_m`,
   `vsh_light_rows`, `vsh_scales_rows`). It converts x y z w before the equal-row cache compares them, so the cache,
   the direct rows (`oh_rows_v`, float32 mode) and the citro3d rows hold the same words. Registers that need packed
   f24/f31 words (viewport, z scale, in `pica_enc.c`) use `pica_f24` and `pica_f31`.
4. One routine builds the clip rows (projection x position matrix): `vsh_part_clip` in `game/gx/gx_draw.c`. The full
   block (`vsh_prepare`) and the partial block use it; before, two copies of the same loop existed. The order is
   fixed: `clip[r][j] = p * m[r][j] + p' * m[2][j]` in f32, then f24 at upload.

## Audit

| # | Place | Precision | Two ways for one edge? |
|---|-------|-----------|------------------------|
| 1 | `plat/gpu.c` `vunif_u` (3065) | f32 in, now f24 (truncate) | No: single choke point. Before: cache compared f32 words, GPU truncated; equal after truncation but different f32 caused extra uploads only |
| 2 | `plat/gpu.c` `oh_rows_v` (4235), `C3D_UpdateUniforms` | f32 words, hardware converts (config bit 31) | No: both feed hardware the same f32 bits, now already f24-valued |
| 3 | `plat/gpu.c` rot0/rot1 (451, 2752, 3003), `stereo.c` 470 | 0 and +-1, exact | No |
| 4 | `plat/pica_enc.c` viewport, z scale | `pica_f24` / `pica_f31` words | No: same rule as 2 |
| 5 | `game/gx/gx_draw.c` `vsh_prepare`, `vsh_part_clip` | f32 premultiplied clip rows | Was two copies of one loop; now one |
| 6 | `game/gx/gx_draw.c` `xf_position` (CPU path) | f32 two-stage: eye = M v, clip = P eye | Yes, ULP-level: the shader path uses the premultiplied rows (one dp4 per component) |
| 7 | `gx_draw.c` `vsh_emu_vertex` | f32, emulates the shader (verify only) | Check only |
| 8 | `gx_draw.c` `vsh_pal_blocks` (matrix palette) | f32 rows; shader does eye (f24) then clip rows | Same order as shader; CPU twin is `vsh_emu_vertex` |
| 9 | `gx_vsh.c` streams (`exact_k`, `put_s16`) | s16 x 2^-k only where exact, else f32 | No: exact values are f24-exact (16 bits); `vscale` is a power of two |
| 10 | `gx_pipe.c` decode (121-123, 371-373) | int x 2^-frac, exact | No: one decoder for every list |
| 11 | `gx_nobj.c`, `gx_nspr.c`, `gx_plist.c`, `gx_dlcache.c`, `gx_split.c`, `gx_memo.c`, `gx_c2par.c` | build vertex bytes and index lists; no float math on positions | No: they route to 5 or 6 |
| 12 | `shaders/gx.v.pica` | f24: one `dp4` per clip component on the shader path; `dp4` with rot rows on the CPU path | CPU path v0 is f32 from 6, loaded as f24 by the attribute fetch |
| 13 | Texture matrices, lights | f32 rows via `vunif_u` | No |

Open item (6): the CPU path and the shader path can place the same world point one f24 step apart, because the CPU
path concatenates after the eye transform (the GameCube's order, kept for lighting, fog and the bounding box) and the
shader path before it. Both are single-rounded per stage, so the difference is at most a few ULP of f32, below the
f24 step for most positions. A draw that mixes the paths for one mesh is the only case that can show it; the route
(`gx_vsh.c`) decides per display list, not per vertex. If a seam appears at a CPU/shader boundary, build the clip rows
for the CPU path too (cache by pos matrix) and send `emu_dp4(clip, pos)` instead of the two-stage result.

## Rule for future code

- Any CPU code that computes a position (or a matrix, or a uniform) that meets GPU-computed geometry rounds its
  result through `pica_f24_val` (or writes it with `pica_f24`), and concatenates matrices in the shader-path order
  (`vsh_part_clip`: projection x position, f32, then f24).
- Stage 10 `plui` CPU-placed 2D quads: each quad corner is computed in f32, then rounded with `pica_f24_val`, in the
  same coordinate space and with the same viewport scale as the shader-drawn 2D elements, so two quads that share an
  edge share the same f24 words. Never place the corner as `x0 + w` in one quad and `x1` in its neighbour: compute
  each shared coordinate once and reuse it.
- New uniform rows go through `vunif` (never `C3D_FVUnifSet` for values that are not exact 0 / +-1).
- Do not add a second conversion function. If hardware shows another rule, change `pica_f24` and `pica_f24_val`.

## Azahar note

Azahar keeps uniform rows in f32 (no truncation), so rounding rows through `pica_f24_val` changes its output by
the f24 step the hardware also takes. Measured 2026-12-03, release CIA before vs after, `determ`, shots 185-190:
gor_01 and pik_00 differ in about 1.3 % of the pixels, 99.6 % of them by 2 or less per channel, the rest (7 to 12
pixels of 292k) are edge pixels. The new build is byte-identical to itself between runs. No seam was visible in the
shot content (gor_01 91.5 % non-background, 33754 colours; pik_00 72.9 %, 19651 colours).
