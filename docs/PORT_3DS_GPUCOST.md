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
docs/PORT_3DS_KSLOW.md section 6), and a `gpuprobe` case for the cost of a list end (FB flush + invalidate + early-depth clear)
and of a mark.
