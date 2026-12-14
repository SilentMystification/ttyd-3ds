# GPU cost of the native path against D (branch `gpucostN`, 2026-12-01)

Status: analysis from console logs and code. No single cause is proven; no fix was built (Azahar does not model PICA cost,
so a fix cannot be checked without the console). The console manifest `tools/port3ds/console_session/gpucostN.json`
(8 runs) separates the causes.

## 1. Evidence (gor_01, steady frames >= 1080, ms per frame, `gpu` field of the `gxthread 0 frame` line)

| Run | Config | GPU | Source |
|---|---|---|---|
| KH.gor_01.D | defaults | 32.0 | build #1001 |
| VTB.gor_01.D | defaults | 32.3 | #1001 |
| KH.gor_01.K | gxone gxchunk | 35.6 | #1001 |
| KH.gor_01.Kheld | K + gxckheld | 35.4 | #1001 |
| GS.gor_01.I | K + gximmfl | 35.8 | #1001 |
| NF.gor_01.N / BE.gor_01.N | N | 39.8 / 39.1 | #1001 |
| BE.gor_01.best, SP.gor_01.best | N + nmapfast npcmemo hitfast gxsubmit | 39.5 / 40.2 | #1001, #1028 |
| SP.gor_01.SP | best + gxsplit=1 | 41.0 / 43.1 | #1001, #1028 |
| RM SR1 / SR2 / SR3 | SP at resmode 1 / 2 / 3 (800x480 / 304x240 / 400x240) | 47.6 / 30.3 / 38.7 | #1028 |
| KH.battle.D / K / Kheld | | 25.4 / 28.8 / 29.2 | #1001 |
| BE.battle.N / best | | 29.5 / 29.6 | #1001 |
| VTB.gor_01.vramtable (D) | textures in VRAM | 29.7 | #1001 |

Counters per frame, gor_01 (same scene state):

| Counter | D | K / N |
|---|---|---|
| PICA draws | 563 | 563 (K, 312 merged); 561 (N, 186 merged) |
| Class blocks sent (tev / tex / pix) | 43 / 346 / 175 | 43 / 360 / 176 |
| Layout blocks | 73 | 24 per draw + 245 chunk heads (K); 199 of these removed by gxckheld |
| Frame list words | not logged | 70 140 (K), 54 247 (Kheld), 69 800 (N) |
| Command lists | 1 | 3 lists + 1 citro3d split, 3 FB flushes, 2 marks |
| Data-cache cleans | 3 calls, 81 554 B | 3 calls, 81 554 B |
| Native draws | - | nmap 229 (13 740 / 60 frames), nobj 46, sprites 33 |
| Draw packet | citro3d template, 30 words | the same template (`direct_init`) |

## 2. What the data rules out

1. More draws or merging lost: draws 563 vs 561. Not the cause.
2. More state words: Kheld removes 16 K words, 199 layout blocks, 928 scale-row writes per frame. GPU 35.6 -> 35.4. Command-word volume and
   attribute-buffer reconfiguration are not the cost.
3. Vertex format and stride: D and N use the same vsh stream builder (`gx_vsh.c`, `plat_vsh_layout_n`, short4 position, same stride).
4. Draw packet, early depth, index format: same template, same citro3d context (`early 0 1 0`).
5. Class-block counts: equal within 4 %.
6. Command-list submit by core 0 or core 2: GS (gxsubmit) and SP (gxsplit) do not lower GPU; SP raises it by 1.5-3 ms.
7. Pixel work in the probe: 4.7 ns per pixel flat, 3.8 without depth, no difference for blend or depth test (gpuprobe_cost.txt, build #964).
   608x480 is 1.4 ms per full layer.

## 3. Ranked causes (hypotheses; est. = estimate)

| Rank | Cause | Evidence | GPU (est.) |
|---|---|---|---|
| 1 | **K layer: a constant about 3.5 ms per frame, independent of scene size.** gor_01 +3.6, battle +3.4 (battle has half the chunk uses). Candidates: per-list end (`pica_enc_list_end`: FRAMEBUFFER_FLUSH, FRAMEBUFFER_INVALIDATE, EARLYDEPTH_CLEAR, FINALIZE) at 3 list ends + 1 citro3d split against D's 1; 2 stereo marks (fog LUT and all uniform rows, `flushes 3`); GX queue entries (list, flush) each with a GSP interrupt round trip. Word counts do not matter (section 2.2). `stereo=0` (master toggle, SWITCHES.md) removes the stereo marks and every stereo resource: console A/B `K` vs `K stereo=0` isolates the stereo share of this constant. | Same delta in two scenes; gxckheld and gxsubmit leave it. `ck_submit` calls `GX_ProcessCommandList(..., 0)` per run. | +3.0 to +3.6 |
| 2 | **nmap native parts (gor_01 only): +3.8 ms from I to N, but only +0.7 in battle.** gor_01 has 229 native map draws per frame, battle few. Candidates: retained mesh arena (512 KB, 13 440 mesh hits) read by the GPU from linear memory where D's per-frame ring is also linear (so a difference only in texture cache order or index/vertex locality); the 186 merged draws against 312 (K) change the draw order into longer runs per texture; nanim and nspr add 46 + 33 draws. Not separable from the logs: I -> N adds four switches. | I 35.8, N 39.4 (gor_01); battle I 28.9 -> N 29.5 | +3.8 (gor_01) |
| 3 | **Fill rate dominates and is the same on both paths.** SR2 (304x240, 4 times fewer pixels than the default 608x480) costs 30.3 against N 39-43: the floor of the N path at low resolution is about 28-30 ms, so the scene has about 10-13 ms of fill at 608x480 and a large non-fill floor. D at resmode 2 is not measured, so the native path's floor against D's floor is open. | RM data only | open |
| 4 | gxsplit raises GPU 1.5-3 ms (SP 41-43 against best 39.5-40). The GPU runs while core 2 builds lists, or the lists are submitted later. | SP vs best, 3 runs each | +1.5 to +3 |
| 5 | Textures in VRAM: -2.5 ms in D (vramtable). Not an N-vs-D cause, but a free gain on both. | VTB | -2.5 |

## 4. Console measurement (`tools/port3ds/console_session/gpucostN.json`, 8 runs, gor_01, after_warp 240, 2 windows)

| Run | Config | Decides |
|---|---|---|
| D | defaults | reference |
| gcK | gxone gxchunk | rank 1 (K constant) |
| gcI | K + gximmfl | gximmfl share |
| gcN | I + nmap nanim nspr gxfifo | rank 2 (I -> N) |
| gcD2 | D + resmode=2 | floor of D at 304x240 (rank 3) |
| gcN2 | N + resmode=2 | floor of N at 304x240; N2 - D2 is the non-fill gap |
| gcDp | D + gpuprof=32 | pass table of D |
| gcNp | N + gpuprof=32 | pass table of N; per render target / depth / blend / texture class gap |

Read: `gpu` of the `gxthread` line (steady windows), the `gpuprof:` pass tables, and the `gxonehop`/`gxchunk`/`pace` lines.
Rules: if N2 - D2 is about equal to N - D, the gap is per frame or per draw (rank 1/2), not fill. If the gpuprof pass table
shows the gap in one texture class or render target, look at texture format and placement for the native draws. If
gcK - D stays 3.5 ms, the next code step is a K frame with one list and no marks (the clear as a fixed block, `gxstereo=1`;
docs/archive/PORT_3DS_KSLOW.md section 6), and a `gpuprobe` case for the cost of a list end (FB flush + invalidate + early-depth clear)
and of a mark.

## 5. Texture formats on the PICA path (code reading, 2026-12-02; nothing here is implemented yet)

Console fact (gor_01, `gpuprof`): the first 32 draws of a frame cost 7.4-8.4 ms; their largest texture is 512x512 RGB8 in
linear memory. This section says where such a texture comes from. Nothing was measured for it: the numbers come from the
cost probe (section 6) and from `texfmtlog=1`.

### 5.1 How a GC texture becomes a PICA texture (`port3ds/game/gx/gx_tex.c`)

The converter does not map format to format. Every texture is first decoded to RGBA8 (`gx_tex_decode_rgba8`; a CI texture
goes through its TLUT), then `pick_format_ex` looks at the **texels** and takes the smallest PICA format that holds them
exactly (switch `tex16=0`, the default). The texture is then tiled in that format (`tile_level`, or the transfer engine with
`texdt`), put in linear memory by `plat_gpu_tex_create_begin`, and moved to VRAM only by the `vramtex` / `vramtable` tier.
Texture size is rounded up to a power of two (`pow2`, 8..1024). EFB copies (`GXCopyTex`) are render targets of their own
(RGBA8 / RGB565 / RGB5A1 / RGBA4, `plat/gpu.c` `tex_init_*`), not part of this table.

Decision order in `pick_format_ex` (defaults: `texcompact=0`, `texetc1=0`, `tex16=0`):

1. grey texel set (R = G = B everywhere) -> **LA8** (16 bits). With `texcompact=1`: L4 / LA4 when every channel is a
   multiple of 17 and there is no mip chain; L8 when also fully opaque.
2. opaque, every colour exactly representable in 5-6-5 (by GX's own widening or by PICA bit replication) -> **RGB565**;
   otherwise **RGB8** (24 bits), or RGBA4 with `texcompact` when every channel is a multiple of 17.
3. alpha only 0 or 255 (cut-out), colours exact in 5-5-5 -> **RGBA5551**; otherwise **RGBA8**.
4. any other alpha -> **RGBA8** (RGBA4 with `texcompact` when every channel is a multiple of 17).
5. `texetc1=1`: not grey, no mip chain, opaque or cut-out, power-of-two 64..512 -> **ETC1** / **ETC1A4** (checked before 2-4).

### 5.2 Mapping by GC source format

| GC format | Decode (alpha) | PICA format by default | Why | PICA bits/texel (GC bits) |
|---|---|---|---|---|
| I4 | grey, alpha = I | LA8 (LA4 / L4 with `texcompact=1` when n x 17) | alpha equals intensity, so it is never opaque: L8 is not reachable | 16 (4) |
| I8 | grey, alpha = I | LA8 | same | 16 (8) |
| IA4 | grey + 4-bit alpha | LA8 (LA4 with `texcompact=1`) | grey | 16 (8) |
| IA8 | grey + 8-bit alpha | LA8 | grey | 16 (16) |
| RGB565 | opaque | RGB565 | exact | 16 (16) |
| RGB5A3, opaque texels (555) | opaque | RGB8 in most textures, RGB565 when every green is a 6-bit value | a 5-bit green widened by `n * 255 / 31` is rarely a 6-bit value, so `fit6` fails and `tex16=0` goes up to RGB8 | 24 (16) |
| RGB5A3, 3-bit alpha texels | partial alpha | RGBA8 (RGBA4 with `texcompact=1` if n x 17) | alpha `n * 255 / 7` is not 4-bit exact | 32 (16) |
| RGBA8 | any alpha | RGB565 / RGB8 if opaque, RGBA5551 / RGBA8 if cut-out, else RGBA8 | content decides | 16-32 (32) |
| CMPR (DXT1) | opaque, or a 1-bit alpha in the palette | **RGB8** when opaque (the 1/3 and 2/3 palette colours are 8-bit values that do not fit 5-6-5); RGBA8 when cut-out (palette colours again); RGBA5551 only if a block set happens to fit | the decoder interpolates in 8 bits (`pal[2] = (2 * c0 + c1) / 3`), so nearly every CMPR texture is "not exact" in 16 bits | 24 or 32 (4) |
| C4 / C8 / C14X2 | through the TLUT (IA8, RGB565 or RGB5A3 entries) | as the decoded colours decide: LA8 for an IA8 palette, RGB565 / RGB8 for an RGB565 palette, as RGB5A3 above | content decides | 16-32 (4-14 + palette) |

A 512x512 RGB8 texture (768 KB) in a scene is therefore, almost certainly, a **CMPR** texture (4 bits a texel in the game,
128 KB) or an opaque **RGB5A3** one (16 bits a texel, 512 KB). `texfmtlog=1` (section 5.4) names them.

### 5.3 Conversion options per GC format (not implemented; owner allows a lower colour depth, game state stays identical)

Only the picture the GPU samples changes. Sizes for 512x512.

| GC format | Now | Option | Size | What it changes visually |
|---|---|---|---|---|
| CMPR opaque | RGB8, 768 KB | **RGB565** | 512 KB | The 1/3 and 2/3 palette colours are rounded to 5-6-5: at most 4/255 per channel (R, B) and 2/255 (G). Smooth gradients can band; flat art and photos look the same. `tex16=1` is this choice already, for every texture. |
| CMPR opaque | RGB8 | **ETC1** (`texetc1=1` is an RGB-first encoder) | 128 KB | Same size as the GC source. Lossy in a different way than DXT1: small colour shifts in 4x4 blocks, soft at hard colour edges. A transcode DXT1 -> ETC1 per block (no full RGBA8 decode) would be cheaper than the current encoder. |
| CMPR cut-out | RGBA8, 1 MB | **ETC1A4** (8 bits) or **RGBA5551** | 256 KB / 512 KB | ETC1A4 keeps the cut-out edge (4-bit alpha is enough for 0 / 255); colour as ETC1. RGBA5551 as RGB565 plus a 1-bit alpha. |
| RGB5A3 opaque | RGB8 | **RGBA5551** (the source is 5-5-5) | 512 KB | PICA widens 5 bits by bit replication, GX by `n * 255 / 31`: at most 1/255 difference. Effectively identical. (RGB565 is the same size; with green shifted a bit.) |
| RGB5A3 with alpha | RGBA8 | **RGBA4** | 512 KB | Colour 4 bits (the source stores 4 bits for texels with alpha, so exact there); the opaque texels of a mixed texture lose one colour bit. Alpha 3 -> 4 bits: exact. |
| RGBA8 | RGB8 / RGBA8 | RGB565 / RGBA4 / ETC1(A4) | 512 / 512 / 128 KB | Banding on smooth alpha or colour ramps; usable for backgrounds and effects, not for UI text. |
| I8, IA8 | LA8 | **L8** when the draw can take alpha from the red channel (TEV alpha operand `GPU_TEVOP_A_SRC_R` for I8); keep LA8 for IA8 | 256 KB | Exact. Needs the TEV alpha operand of draws using such a texture to change; not checked against `gx_tev.c`. |
| I4, IA4 | LA8 (LA4 / L4 with `texcompact=1`) | LA4 / L4 as a default | 128 / 128 KB | Exact (n x 17). `texcompact=1` is already this, console A/B pending (see the switch ledger). |
| C4 / C8 | as decoded | keep; or an index-based format does not exist on PICA | - | The PICA has no palette texture; the TLUT is decoded at upload. A C8 texture with an RGB565 palette becomes RGB565 anyway. |

Rule for all of these: the choice is content-independent per GC format (a fixed table), not per texel set, so a texture
never changes format between uploads. Cost per option: encoder or tiler time on a texasync worker (not measured), memory
(above), and the texture fill / bind cost of the format (`gpuprobe=cost probe=texfill`, section 6).

### 5.4 `texfmtlog=1` (Debug mode)

Log line group `texfmtlog:` every 120 frames (`texfmtlog=N`: every N frames) for the frame that just ended: lookups, textures,
KB, and per group (GC format -> PICA format, place `lin` / `vram` / `qtm`, size bucket of the PICA bytes) the textures,
KB, lookups and KB bound; then the 8 textures with the most bytes bound (`top n: WxH <GC> -> <PICA> <place>, KB x lookups`). A
lookup is a texture lookup of a state build (`tex_units_from`): a draw that reuses the previous state does not look up again,
so the lookup count is the number of texture binds in changed states, not the number of draws. Copy targets show as `copy`.
Run: `restart "texfmtlog=1 ..."` on gor_01 with the other switches of the run, and read the lines of the steady windows.

## 6. PICA cost probe, new cases (`gpuprobe=cost`, `plat/gpuprobe_mode.c`)

Run: `restart "gpuprobe=cost probe=texfill,texchg,state,lists"` (groups; or ids, or `prefix*`, e.g.
`probe=texfill_rgb8*,texchg_512*`). Output: `files get @/gpuprobe_cost.txt`. The old table needs `probe=cost,costvtx`.
No `probe=` runs everything (run time not measured on the console; the new groups are about 100 cases of a few frames each). Placements: `vram`, `lin` (linear FCRAM), `qtm` (the free part of the 2 MiB
application window; rows are skipped with a log line when it does not fit or on an emulator).

| Group | Ids | What the row means |
|---|---|---|
| `texfill` | `texfill_<fmt>_<place>_<linear\|nearest>`, `texfill_flat` | ns per pixel of full-target quads (512x608 RGBA8 target, no depth) sampling a 512x512 texture of random bytes; formats rgba8 rgb8 rgb565 rgba4 rgba5551 la8 l8 etc1 etc1a4; nearest only for rgb8 and rgb565; `texfill_flat` is the untextured reference |
| `texchg` | `texchg_<64\|512>_<place>_<same\|rebind\|alt2\|cyc16>` | ns per draw of 200 quads of 16x16 px (fill negligible): `same` one texture bound once; `rebind` the same texture bound before every draw; `alt2` two textures alternate; `cyc16` up to 16 textures in turn. The note gives the difference to `same`. 64x64 is RGB565, 512x512 is ETC1 (16 of them fit VRAM) |
| `state` | `state_base`, `state_tev`, `state_unif4`, `state_fixed` | ns per draw of the same 200 quads with: no change; TEV stage 0 function and source changed every draw; 4 vec4 uniform rows uploaded every draw; blend + depth test + alpha test sent every draw. The note gives the difference to `state_base` |
| `lists` | `lists_1`, `lists_2`, `lists_4` | the same 200 draws in 1, 2, 4 command lists (`C3D_FrameSplit`); the row ns is the cost of one extra list end + submit; `lists_1` shows the base frame time in lo/hi |

The texture rows of the old table (`texvram`, `texlin`) were missing in console build #964 because that build's
`cost_texture_fill` wrote the VRAM texture from the CPU: the CPU mapping of VRAM is read-only (`port3ds/rsf/ttyd.rsf`,
`1f000000-1f5fffff:r`), so the first store faulted (data abort, `far=1f000000`, `crash.txt` of the K1 run) after the 72 quad
rows of the three non-textured modes. Commit e6eea14a fixed that (staging in linear memory, vertex cases first); the rows
have not been measured on the console since.

## 7. Vertex cost (switch `vshslim`, 2026-12-02; code reading, nothing measured on the console yet)

Console fact (`gpuprobe=cost probe=costvtx`): the shader path costs 134-169 ns per vertex (unlit 168.6, lit with one light
133.8) and gor_01 sends about 52,700 vertices per frame, so 7-9 ms of the GPU frame is vertex work.

### 7.1 Inventory (gor_01 frame)

One vertex shader program serves every draw (`port3ds/shaders/gx.v.pica`, one DVLE, one outmap). It has two paths chosen by
bool `vsh`: the CPU path (HUD, text, stereo warp: 6 instructions, v0-v4 as floats) and the shader path (cached display
lists, native map and actor draws). The map draws of gor_01 are all the shader path. The program never changes during a
frame, so there is no program switch to group.

| Item | Value |
|---|---|
| Programs used | 1 (`gx.v.pica`). Booleans: `vsh`, `lit`, and since vshslim `tg0`, `tg1`, `tg2`. `ifc` branches: post-transform rows, lit specular, lit colour or alpha |
| Static instructions on the shader path, unlit, before vshslim | about 79: position 5 (mul + 4 dp4), colour 2, branch tests 3, texgen set-up 4, unit 0 18, unit 1 20, unit 2 20, outputs 6 (mov x5, mul x1), `end` |
| Same, lit with 1 light | about 79 + 20 (set-up: eye position, normal matrix, normalise) + 30 per light + 10 (clamp, colour apply) = about 140 |
| Same, vshslim=1, one texture (units 1 and 2 dead) | about 43 (each dead unit becomes one `mov` plus its `ifu`) |
| Same, vshslim=1, no texture | about 37 |
| Inputs | v0 position (s16 x4 when the stream allows, else float x3), v1 colour (ubyte x4), v2-v4 texture slots (s16 or float x2 each; fixed attributes (0) when the stream lacks a slot), v5 normal (float x3, fixed (0, 0, 1) when absent). One buffer, interleaved, one attribute loader per present attribute |
| Outputs | 6 declared: position, colour, texcoord0, texcoord0w, texcoord1, texcoord2 = 5 output registers (texcoord0 and its w share one) |
| Uniforms | clip x4, texrow x9, tgsrc x3, texsel x3, vscale, clrmix, matclr, post x9, postf, light block (eyerow x3, nrmrow x3, amb, dmode, amode, ambmix, lsel, lpos/ldir/lcol/lka/lkk x8 each), bools, `lcount` |
| Indexed? | yes: `C3D_DrawElements`-style packets with u16 indices (`gx_vsh.c` index segments, `plat_gpu_vsh_idx_reserve`). The post-transform vertex cache can work on them; display-list triangle strips and quads share vertices through the indices |
| Positions | already s16 with the power-of-two scale in `vscale` (exact); normals are float x3; colours already ubyte |
| Pre-multiplied matrices | already done on the CPU: `clip` rows are projection x position matrix (with the screen rotation), one dp4 per component |

So of the four items the task listed, three are already in place: positions are short, colours are ubyte, matrices are
pre-multiplied, draws are indexed. Normals stay float because the lit path (map materials) needs full precision for the
identity rule. What was left: every vertex ran the full texgen of all three PICA texture units even when the draw uses
one texture or none (the front end zeroes the rows of the units beyond `s_units`, but the shader still ran their 20
instructions each and got (0, 0, 0, 1)).

### 7.2 Why the probe measured unlit slower than lit

The code gives no reason. The lit path executes every instruction the unlit path executes (the `ifu lit` block sits between
the colour and the texgen code, nothing is skipped by it) and about 60 more. A shader whose cost grows with instruction
count must be slower with lighting, not 35 ns faster. Candidates, in order of likelihood: (1) an order effect: `costvtx_unlit`
is the first vertex case, run right after the quad cases, and its zero-vertex baseline frame is subtracted from the
30,000-vertex frame, so a one-time cost (GPU or memory clock, first use of the vertex buffer, shader upload) would land
only on it; (2) the zero-area triangles are rejected or set up at a rate that hides shader time (the 4 shader units run
ahead of the setup unit), so lit and unlit both sit at the setup limit of about 130 ns and the 35 ns is noise; (3) a real
effect of the unlit probe's uniforms (`texrow`, `tgsrc`, `post` stay zero in the probe). The probe now measures
`costvtx_unlit` a second time at the end (`costvtx_unlit_again`) and adds the slim variants, which tells (1) from (2): if the
slim rows are no cheaper than `costvtx_unlit`, vertex cost is setup-bound and vshslim will not help the frame.

### 7.3 What vshslim=1 changes

Texture units that do nothing are skipped. The shader wraps each unit in `ifu tgN`; the back end clears the bool when the
unit's s and t rows are zero and its q row is (0, 0, 0, 1) (`vsh_bool_bits` in `plat/gpu.c`, from the uniform block, so
plat stays game-agnostic and the front end is unchanged). A skipped unit writes the value the full code gives for those
rows, (0, 0, 0, 1), so every pixel is identical (only a signed zero can differ, which the sampler does not see). Blocks
with post-transform rows (`postf.w`, switch gxvshpost) keep all units. The bools travel with the existing `lit` plumbing
(`OhUnif`, `oh_apply_unif`, gxdirect's bool compare), so a bool change costs the same as a `lit` change; they change only
when the uniform block changes. With `vshslim=0` the three bools stay true and the shader runs what it ran before, plus
three branch tests.

Not done, because it needs a second shader program (a different outmap and entry point, written by gxdirect and the
one-hop replay as program state): dropping the texcoord1/texcoord2 outputs and the view and normal registers per variant,
and a lit-only or unlit-only program. Expected effect of what is done: a one-texture draw runs about 43 instead of 79
instructions (-45%), an untextured draw about 37 (-53%). If vertex cost followed instruction count, 7-9 ms of vertex time
would become about 4-5 ms (about -3 to -4 ms of the GPU frame). If the setup limit holds (7.2), the gain is near zero.
The console decides: `tools/port3ds/console_session/vshslim.json` runs the probe cases `costvtx_slim_tex1`,
`costvtx_slim_none`, `costvtx_slim_lit_tex1`, `costvtx_slim_lit_none` against `costvtx_unlit` and `costvtx_lit`, then gor_01
with `vshslim` off and on.

`vshslim=2` (verify mode) is not implemented: the dead-unit test compares uniform rows to constants, so there is nothing
to verify against a CPU reference.

## 8. SP vs D list diff (stage 2, 2026-12-03, Azahar)

Tool: `tools/port3ds/gpu_list_diff.py d.bin sp.bin` (counts per register, redundant writes, draw-by-draw register state).
Dumps: `gpudump=588` (game frame 588 = 188 frames after the warp), scene `battle` (map gon_02 with a battle; 248 draws),
`determ seed=1`, Azahar. D = `gxpath=d`; SP1 = SP with `gxonelist=1` (frame 589). The default SP dump of frame 588 was
overwritten by the D run (same file name: one run too few); SP1 differs from default SP only in list ends and flushes
(gor_01 frame 346 against 345: lists 4 -> 1, FINALIZE 5 -> 1, flush 4 -> 2, invalidate 6 -> 4, early-depth clear 4 -> 2),
so the register counts below are those of SP.

Totals: D 22 362 words, SP 31 940 (+9 578, +43 %); commands 7 261 / 8 713; parameter writes 14 549 / 22 252; draws 248 /
248 (equal: no merge difference); redundant writes (same value as the register held) 7 740 / 12 517 (+4 777).

Extra writes of SP against D, ranked (parameter writes):

| # | Register group | D | SP | extra | Note |
|---|---|---|---|---|---|
| 1 | `VSH_FLOATUNIFORM_DATA` | 2 978 | 4 874 | +1 896 | uniform rows (matrices, light, scale rows) |
| 2 | attribute buffer block `ATTRIBBUFFERS_LOC` .. `ATTRIBBUFFER11_*` (about 40 registers) | 35 uses | 142 uses | +107 uses, about 4 300 writes | 141 of 142 uses redundant on SP (D: 34 of 35) |
| 3 | `FIXEDATTRIB_INDEX` + `_DATA0..2` | 70 + 3 x 108 | 296 + 3 x 334 | +226 x 4 | fixed attribute colour per draw |
| 4 | `FACECULLING_CONFIG` | 73 | 185 | +112 | 118 redundant on SP (D: 14) |
| 5 | list ends (default SP) | 1 list | 4 lists | +3 FINALIZE, +3 flush, +4 invalidate, +3 early-depth clear | `gxonelist=1` removes these |

Draw-by-draw state: every draw differs in `ATTRIBBUFFER0_OFFSET` and `INDEXBUFFER_CONFIG` (retained mesh arena against D's
per-frame ring: expected, address-like). Real state differences at a few draws: `NUMVERTICES` 48, `TEXUNIT0_DIM` 40,
`TEXUNIT0_TYPE` 15, `FRAGOP_ALPHA_TEST` 10, `FACECULLING_CONFIG` 8 (draw order differs in part, so some are alignment).

Reading: SP sends the attribute-buffer block 4 times as often as D, nearly all redundant (`gxckheld` removes 199 layout
blocks on gor_01: console showed no GPU change). Redundant writes are not cheap to say "free": the console ablation says the
map is 23.7 ms of the 38 ms SP GPU frame, so the first check is the native map parts: their attribute-buffer layout and
fixed-attribute writes per part (+107 and +226 uses) and the uniform rows (+1 896). Words alone did not move the GPU
(section 2), so the next step is a console row with the map's layout block sent once per run, and the pass table of the map
chunks (`gpuprof=32`, stage2.json T2).

Command-list count and GPU idle: `gxsubmit` builds the whole queue before it runs it, so a list can never wait for core 2
inside a frame; the idle the GPU can have is between two queues (the gap before the run) and between two entries (GSP round
trip). Both are logged now: `gxthread   gpu idle per frame` (before the run, record late = starvation, render thread work,
heap flush, GX entries) and the `gpuprof: GX entries` line (lists over / up to 128 words with ms each, transfers, idle).

## 9. SP draw-less chunks and draw count (2026-12-03)

Azahar, build of branch `spgpu` (port3ds `e3bb94e6` + the changes below), gor_01 and `battle`, `determ seed=1`. The console numbers of
the task (SP: 29.2 ms in the 512x1024 chunk, 5.3-6.0 ms in `rt 0x0` chunks) are the reference; nothing here is a console measurement.

### 9.1 The two draw-less chunks

`gpuprof=32` on Azahar (gor_01): a native frame is 6 GX lists and 1 transfer; the lists are, in order: the clear, the map and object
runs (4 lists), the present. The two `rt 0x0 ... 0 draws/frame, 120 chunks` chunks are the **clear list** (head block, then
`draw_rect_quad`) and the **present list** (`present_to`'s textured quad). Both are immediate-mode quads (`C3D_ImmDrawBegin`): they
write no `DRAWARRAYS` / `DRAWELEMENTS` trigger, and gpuprof counts draws by those triggers, so a chunk of such a list has 0 draws
and no render target. They are not a flush, a mark or a display transfer (the display transfer is a separate queue entry, counted as
"other"). The clear quad is a full-window colour+depth fill by the shader pipeline (about 480 x 640 pixels with colour and depth writes,
and a list end with framebuffer flush after it), the present quad samples the whole EFB.

Fix, `spgpu=1` (gpu.c `ns_clear_fill`): a clear that covers every column of the shown region and whole tile rows, with depth 0 or
0xFFFFFF (exact through the quad's float path) and the packed D24 EFB, goes to the GPU as `GX_MemoryFill` (colour and depth engines,
the rows the quad covered) between two lists. No quad, no list of its own. The clear's state words are not needed afterwards (the
draws after a clear send their classes again). Any other clear (partial, other depth, no efbpack) stays a quad. Azahar gor_01 and
battle: 228-238 clears per 300 frames, all memory fills, 0 quads. The present quad stays (it scales and converts; `gxonelist=1` takes its
list end away). Expected: the clear list's GPU time (fill of about 0.4 M pixels with two writes, plus its list end) is replaced by the
fill engine's time; the console decides the size of the gain (column `SGB` against `SGA`).

### 9.2 Draw count

Azahar, frame 540: SP `gxonehop` 704 draws per frame (18 merged); D `gxdirect` 704 draws per frame. On Azahar SP and D draw the **same number
of draws**; the 736 against 512 of the console tables are two runs at different places of the scene (gpuprof counts at the
queue), not a path difference that the code can remove. What the SP path sends as its own draws: nobj 204 native draws (2180
vertices, about 11 each), nspr 26 sprites in 26 draws (runs of 1, every one ended by a state change), the rest the map (nmap
chunks, 241 chunk uses). The nobj draws differ in uniforms per draw, so no merge is possible without changing what they draw; nspr
runs end by state, not by chunking. No draw count change was made.

### 9.3 Attribute-buffer block

Outside nmap (`oh_draw`, the gximmfl draw): 1.4 layout blocks per frame on gor_01 (420 per 300 frames), so there is nothing to remove
there. The 142 uses of the list diff (section 8) are the batch chunks' heads (`gxchunk`, 241 uses per frame). `spgpu=1` makes the chunk
heads use the `gxckheld` rule (layout, scale rows and cull word only where they change) and, when only the stream changes and the
layout stays, writes `GPUREG_ATTRIBBUFFER0_OFFSET` alone instead of citro3d's block (buffer base, formats, 12 buffer slots, fixed
attributes: about 40 registers). Azahar gor_01 per frame: 48.7 layout uses; with spgpu 2.3 are one offset word and 46 are blocks (the
others change the layout); battle 19.3 uses, 1 offset word and 18 blocks. So the redundant block of section 8 is mostly the
`gxckheld` part (same stream and layout), which the console already showed as no GPU change, and the layout-only-changes part
spgpu adds is small. `FACECULLING_CONFIG`: every state class's pix block writes it (culling off, `pica_enc.c`) and the draw writes the
cull mode again; that is a property of the block encoder shared with nmap, not changed here.

### 9.4 gpuprof classifier

The pass table read depth 0 / blend 0 / tex 0 for the map chunk because `GpChunk`'s counters (`ntex`, `nblend`, `ndepth`, ...)
were `u8` and stopped at 255; the class test is `count * 2 > draws`, which a chunk of 660 draws can never satisfy. The counters are `u16`.
The registers it reads were right (the PICA register shadow of the words, not GX state); shadow at the dump of gor_01 frame 420: 574 of
679 draws textured with depth test and depth write on.

### 9.5 Gates (Azahar, `determ seed=1`, shots 185-190)

| Scene | A | B | Result |
|---|---|---|---|
| gor_01 | `seed=1` | `spgpu=1 seed=1` | 6 of 6 identical |
| battle | `seed=1` | `spgpu=1 seed=1` | 6 of 6 identical |

Console: `console_session/spgpu.json` (`SGA` default, `SGB` `spgpu=1`, `SGC` `spgpu=1 gxonelist=1`, each with `vsync=0`, step T2 with
`gpuprof=32`). Check in the log: the `spgpu=1, 300 frames` line (fills, quads, offset words, blocks) and the `gpuprof: pass rt 0x0` line
(should show 1 chunk per frame, the present, instead of 2).

## 10. Native map GPU cost (2026-12-03)

Switch `mapgpu` (default 0; branch `mapgpu`, `plat/gpu.c`, chunk store). Console numbers: none yet (the console is the
owner's; manifest `tools/port3ds/console_session/mapgpu.json`, configs M0 SP, M1 `mapgpu=1`, M2 `mapgpu=1 gxonelist=1`,
M3 `mapgpu=1 mapgputier=1`). Everything below is Azahar: counts, not time.

### 10.1 What the native map draws are (gor_01, steady frame ~560, Azahar, `seed=1`, SP default)

The map's draws are batch chunks of `gxchunk` (one chunk per gxbatch batch: one draw, rarely two).

| Item | Value |
|---|---|
| chunk uses per frame / draws | 242 / 243 (the whole frame: 707 draw triggers; the rest is sprites, objects, UI) |
| chunks in the store | 464 chunks, 466 packets, 60 297 indices, 39 019 vertices (index ranges), 54 424 of 65 536 words |
| indices per frame | 39 549 (u16, `C3D_UNSIGNED_SHORT`) |
| vertex formats | layout `00001c4b`: stride 28, s16 position (4 x s16), 1 texture slot, float normal (399 draws, 31 680 vertices); layout `00001841`: stride 24, s16 position, no slot, normal (67 draws, 7 339 vertices) |
| where the data lives (default) | vertices in the gx_vsh stream segments, indices in the 512 KB batch index pool or in-place index segments: all linear FCRAM (VRAM 0, QTM 0) |
| attribute-buffer block per use | the whole chunk word block is copied: one layout block (about 40 words incl. fixed attributes) per use, every use has its own `ATTRIBBUFFER0_OFFSET` and `INDEXBUFFER_CONFIG` |
| whole frame, SP default (list dump of record 561) | 74 204 words, 21 964 commands, 50 029 parameter writes; attribute-buffer block 271 uses (about 205-270 redundant per register); fixed-attribute sets 541; `FACECULLING_CONFIG` 478 (199 redundant); uniform data 10 870 words |

### 10.2 What `mapgpu=1` does

1. Layout block, cull word and scale rows of a chunk's first draw go out only when the GPU does not hold them (the
   `gxckheld` logic, always on with mapgpu).
2. Map arena: a chunk is built from copies of what its draws read, in one arena of two halves (`mapgpukb` KB each; default 256
   in QTM on the console, 1536 in linear memory; linear in an emulator because Azahar's GPU cannot read QTM; `mapgputier=1`
   forces linear, `mapgputier=2` asks for QTM). Per draw: the vertices its indices reach, and the indices made absolute for the
   arena (`index - first vertex + vertex index of the copy`). The arena has one `ATTRIBBUFFERS_LOC` (its base) and one
   `ATTRIBBUFFER0_OFFSET` (0), so the attribute block (citro3d's words, `ATTRIBBUFFERS_LOC` and the buffer 0 offset patched)
   is sent when the layout changes, never for a change of stream. A draw changes `INDEXBUFFER_CONFIG` and `NUMVERTICES` only.
   `GPUREG_VERTEX_OFFSET` is not used: the PICA does not add it to indexed draws.
3. A store reset (the chunk store is full) flips the arena half; the other half is taken only when its last use is 3 presented
   frames old (else the build waits: `waits`). A chunk the arena has no room for is built on the streams as before.
4. Draws of one chunk with the same layout and scale rows whose indices follow each other in memory are one packet (members
   keep their word offsets; a partial call patches the count from `gc`).
5. A build copies and then checks every copied vertex against its stream (`mapgpu verify` log line on a difference; zero in
   all runs).
Not done: VRAM (the CPU cannot write it; it would need a staging copy and a fence per chunk, and the VRAM left after the
render targets already belongs to the texture tier). QTM: reserved at boot from the texture tier's QTM pool (the pool shrinks by
2 x `mapgpukb`), so the default 256 KB per half holds about a fifth of gor_01's map; the rest stays on the streams. No cross-chunk
merge: only 606 of 45 122 chunk uses wrote no word since the previous chunk's packet (1.3 %), and none of 466 packets had
two mergeable draws.

### 10.3 Result (Azahar, same frame 560 of gor_01, list dump, `gpu_list_diff.py`)

| | SP | `mapgpu=1` | change |
|---|---|---|---|
| words | 74 204 | 56 520 | -17 684 (-24 %) |
| commands | 21 964 | 19 389 | -2 575 |
| parameter writes | 50 029 | 35 720 | -14 309 |
| redundant writes | 27 640 | 18 835 | -8 805 |
| attribute-buffer block uses | 271 | 70 | -201 (redundant: 270 -> 39 for `ATTRIBBUFFERS_LOC`) |
| fixed-attribute sets (`FIXEDATTRIB_INDEX`) | 541 | 132 | -409 |
| uniform data words (`VSH_FLOATUNIFORM_DATA`) | 10 870 | 7 194 | -3 676 (the scale rows of held chunk heads) |
| `FACECULLING_CONFIG` | 478 | 321 | -157 |
| draw triggers | 707 | 707 | 0 (no merge happened) |
| arena (linear in Azahar) | - | 1 163 of 1 535 KB per half used | all 242 uses read it |

Draw-by-draw, every draw still differs in `ATTRIBBUFFER0_OFFSET` and 468 in `INDEXBUFFER_CONFIG` (the non-map draws still use
their own streams). Per frame the map sends 40 layout blocks (2 644 words, 94 fixed-attribute sets), 0 scale-row words and 169
cull words.

Identity: `determ_ab.py --scenes gor_01 --count 6` with `--a "seed=1" --b "mapgpu=1 seed=1"`: 6 of 6 shots identical.
pik_00: run A only; the B run was refused by the permission check twice, so pik_00 is not checked.

Open (console): whether fewer words and attribute-block writes move the 35 ms GPU frame. Section 2 says words alone did not
move it; the arena in QTM is the part that can (vertex and index reads from QTM instead of linear FCRAM), but at 256 KB per
half it covers little of the map. M3 (linear arena) against M1 (QTM arena) splits the two effects.

## 11. SP vs D per-draw GPU state (2026-12-03)

Branch `spvsd`. Azahar only (5 runs); every console number below is from older logs. Question: why is the SP GPU time 35 ms and
D's 22.7 ms in gor_01 when vertex counts, draw counts and word cuts do not explain it.

### 11.1 Method

- `plat/gpudump.c`: the dump file name now carries the path: `dump_sp_f560_r561.bin` / `dump_d_f560_r561.bin`, and switch
  `gpudumptag=NAME` appends `_NAME` (an SP and a D dump no longer overwrite each other).
- `tools/port3ds/gpu_draw_state.py sp.bin d.bin --names SP D`: for every draw trigger the shadow register file is cut into
  groups (vsh, attr, mem, tex, texsz, prim, frag, target, tev), counts of draws per distinct value (with their vertices) for
  each dump, and with equal draw counts the number of draws where a group differs. The `mem` group classifies the vertex buffer,
  the index buffer and each texture unit as VRAM (0x18..), linear heap (0x20..) or other (0x1F.. = QTM).
- Dumps: `map=gor_01 story=30 determ seed=1 gpudump=560` (game frame 560, record 561), SP default and `gxpath=d`; both 707 draws,
  56 916 vertices.

### 11.2 Result: the register state of every draw is the same except where the memory is

| Group | Draws that differ SP vs D (of 707) | Content (equal on both paths) |
|---|---|---|
| vsh (entry, bools `001D`, outputs, input count 6) | 0 | one program, one bool set on all draws; the shader path for every draw on both paths |
| attr (loader count, formats, fixed attributes, stride) | 0 | 1 loader per draw; 5 layouts: 239 draws f32 stride 52 (3 417 vertices), 222 draws s16 pos + 1 slot stride 28 (36 657 v), 219 draws stride 16 (13 698 v), 24 draws stride 24, 3 draws stride 12 |
| tex (3 units on every draw, formats, sizes, filter/wrap) | 0 | units 1 and 2 are the 8x8 blank texture; unit 0 RGB565 / RGB5A1 / LA8 / RGBA8, 37 distinct sets |
| prim / index format | 0 | triangles, u16 indices on every draw |
| frag (early depth, colour/depth mask, alpha test, blend, logic op, stencil, cull) | 0 | 14 distinct sets |
| target (viewport, scissor, framebuffer dim) | 0 | one set |
| tev | 0 | 6 distinct sets |
| **mem (where unit 0's texture lives)** | **202** | see 11.3 |
| addresses of vertex and index buffer | all (address values only) | both in linear FCRAM on both paths |

Registers that differ only in count (not in state): SP sends 74 256 words against D's 56 254 (+18 002), 21 970 against 19 324
commands, 6 lists against 1, uniform data +3 676 words, attribute-buffer block 272 against 67 uses (211 of them redundant),
fixed-attribute sets 541 against 129. Section 2 and the `mapgpu`, `gxckheld` and `gxonelist` runs show this is worth about 0-1.4 ms.

Vertex shader configuration summary (both paths): shader path (`vsh` true, the CPU path's 6-instruction branch is not used by any
of the 707 draws), bools `lit`, `tg0..tg2` per the dump value `001D`, 1 attribute loader, float uniform rows differ per draw. The
vertex shader is the same on SP and D, so vertex cost, outputs and input formats cannot be the 12 ms.

### 11.3 The one real difference: unit 0 texture placement

| Unit 0 texture of the draw | D | SP | SP with `spvsd=1` |
|---|---|---|---|
| VRAM | 418 draws, 33 450 vertices | 350 draws, 26 238 v | 414 draws, 35 160 v |
| QTM (0x1F..) | 121 draws, 21 567 v | 0 | 118 draws, 20 298 v |
| linear FCRAM | 168 draws, **1 899 v** | 357 draws, **30 678 v** | 175 draws, 1 458 v |
| distinct textures (not 8x8): linear / QTM / VRAM | 106 / 56 / 23 (2 026 / 861 / 750 KB) | 170 / 0 / 15 (3 494 / 0 / 144 KB; the 15 are copy targets) | 127 / 35 / 23 (2 030 / 858 / 750 KB) |

Draw by draw (SP against D): 337 draws VRAM in both, 168 linear in both, 108 draws (19 233 v) QTM in D and linear in SP, 81 draws
(9 546 v) VRAM in D and linear in SP, 13 draws the other way. So in SP more than half of the frame's vertices (30.7 K of 56.9 K)
draw from textures the GPU reads over the FCRAM bus; in D 3 %.

Cause (code): the texture tier (`plat/vramtex.c`) ranks textures by binds counted in the `C3D_TexBind` wrapper. SP (gxone, gxchunk)
encodes the texture block as register words (`oh_tex_prepare`, `plat/gpu.c`) and never calls `C3D_TexBind`, so the tier sees almost
no binds (only the draws that still go through `tex_prepare`) and promotes nothing. The comment at `s_bwg` in gpu.c already says the
counters "miss the draws a pica_enc block binds". Console evidence that the tier is worth the gap: SP runs of
`next_1203` QT.gor_01 (GPU ms, frame 661): default 33.3, `vramtable=1` 31.9, `+texqtm=1` 30.7, `+place=gx_record:heap` 27.4,
`tex16=1 vramtable=1` 25.4; in those runs the tier held only 27 VRAM + 17 QTM textures (1.1 MB) and `bound per frame` read 0 KB.
Caveat: those console runs were build #1106 (the QTM pool then not default); the gap SP 35 / D 22.7 is from the HEAD console runs
you ran.

### 11.4 Ranked hypothesis of the 12 ms, and the console test of each

| Rank | Hypothesis | Est. | Console test |
|---|---|---|---|
| 1 | **SP textures stay in linear FCRAM because the tier gets no binds** (11.3). Texture reads from FCRAM cost the GPU bus time that VRAM/QTM do not | 5 to 9 ms (SP runs with a thin tier gained 2.6 to 5.9 ms already; a full tier in D is 1.9 MB of 3.9 MB sampled) | `spvsd=1` (SP, tier counts SP binds) against SP default: expect a textier line with VRAM about 1088 KB and QTM about 1006 KB (in Azahar at frame 120: 38 + 51 textures, linear bound 463 KB) and the GPU ms down. Cross check on D: `gxpath=d spvsd=2` (no promotion) should rise toward SP |
| 2 | **FCRAM bus contention from the CPU side**: SP runs the words side on core 2 and the render thread beside the GPU (gxsplit, gxone block copies, retained mesh arena reads); D does the work earlier and idle bus. GPU busy rises while the CPUs write | 1.5 to 3 ms (section 3 rank 4: gxsplit adds 1.5-3) | `gxsplit=0` against default, with `spvsd=1` on both |
| 3 | Command list shape: 6 lists, 9 finalizes, 6 flushes against 1 list in D; GSP round trips between lists | about 1.4 (measured: `gxonelist=1`) | already measured; not decisive |
| 4 | Attribute-buffer block, fixed attributes and uniform word volume | 0 to 0.5 (measured ~0 with gxckheld and mapgpu) | none further |
| 5 | Vertex shader, formats, outputs, depth/blend/alpha/cull, texture formats, sizes, filters, primitive type, index format, viewport and scissor | 0 (register state is identical on all 707 draws) | none |

### 11.5 Switches and manifest

- `spvsd=1` (Debug, default 0; `gpu.c` `oh_tex_prepare`, `vramtex.c` `plat_vt_note_use`): every texture block the SP path encodes
  counts as a bind for the tier. No pixel can change: only the data pointer of a promoted texture moves (the existing epoch bump
  makes the blocks encode again).
- `spvsd=2` (`vramtex.c`): the tier promotes nothing (all textures in linear), for a D run that shows what the tier is worth.
- `tools/port3ds/console_session/spvsd.json` (owner-gated, not run): SV0 SP, SV1 `spvsd=1`, SVD `gxpath=d`, SVD2 `gxpath=d spvsd=2`;
  gor_01, `vsync=0 vramstats=60`, 2 windows each (`session.py plan` shows 4 steps, 3 min). Decider: `gxthread ... gpu` ms and the
  `textier:` line.
- (Done 2026-12-03, branch core2cut: both switches deleted, bind counting is plain code.) Both switches follow the switch lifecycle: when the test is done, `spvsd=1` becomes plain code (bind counting in `oh_tex_prepare`)
  and both are removed.

### 11.6 Identity (Azahar, `determ`, shots 185-190, gor_01)

`determ_ab.py --scenes gor_01 --count 6 --a "seed=1" --b "spvsd=1 seed=1"`: 6 of 6 identical.

Azahar runs used: 5 (SP dump, D dump, SP `spvsd=1` dump with `vramstats`, identity A and B).
