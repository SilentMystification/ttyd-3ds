# Why K costs more CPU and GPU time on the console (2026-12-01, branch `kslow`)

K = `gxone=1 gxchunk=1`. Config B (the best Azahar config) is built on K, so a K overhead is also in B.

## 1. Console facts (build #964, session `build/console-session/20261201-100505`)

Averages of the `gxthread 0 frame N` lines of the windows that end in frames 1081-1261 (steady scene). ms per frame.
Core 0 = `work`. Render = the render thread on core 2 (it includes its vblank wait). GPU = `C3D_GetDrawingTime`.

| Step | Switches | frame | core 0 work | render (core 2) | GPU |
|---|---|---|---|---|---|
| PC.gor_01.P | pacing=1 | 50.3 | 43.8 | 8.0 | 31.5 |
| PC.gor_01.KP | K pacing=1 | 58.7 | 50.1 | 3.2 | 35.8 |
| PC.gor_01.D | defaults | 50.4 | 44.6 | 14.9 | 31.4 |
| GS.gor_01.K | K | 59.6 | 50.4 | 8.1 | 36.3 |
| PC.battle.P | pacing=1 | 40.2 | 25.3 | 15.7 | 25.9 |
| PC.battle.KP | K pacing=1 | 53.7 | 36.2 | 18.1 | 33.3 |

The battle windows change with the scripted battle (3 windows each): use gor_01 for the size of the effects.

Counters per frame, gor_01, steady (same for P, D and KP unless named):

| Counter | default path (D, P) | K |
|---|---|---|
| PICA draws | 563 (`gxdirect` draws) | 563 (`gxonehop` draws), 312 merged |
| Class blocks sent | kept tev 43, tex 346, pix 175, lay 73 | sent tev 43, tex 360, pix 176; lay 24 per-draw + 1 per chunk use (245) |
| Batch chunk uses | - | 245 (248 draws), 28 846 words |
| Frame list words | not counted | 70 140 (`render runs ... words 4208422` in 60 frames) |
| Command lists per frame | 1 (citro3d) | 3 lists + 1 citro3d split + the frame end |
| Stereo marks (mono) | - | 2 |
| CPU cache cleans | 3 calls, 81 554 bytes | 3 calls, 81 554 bytes |
| Uncached memory | none | none (frame list and chunk store in linear memory, cached) |

## 2. Causes, ranked

Estimates are marked "est."; only the console decides. The core-0 delta to explain is +6.3 ms (P to KP), the GPU delta +4.3 ms.

| Rank | Cause | Evidence | Core 0 (est.) | GPU (est.) | Fix |
|---|---|---|---|---|---|
| 1 | **The translation moved from core 2 to core 0.** In D/P the game thread writes records and the render thread on core 2 makes the PICA words (state keys, kept blocks, uniform rows, packets). Under K the game thread makes them (`oh_state_one`, `one_put`, `vsh_const_rows`, chunk copies); the render thread only submits. | Render on core 2 8.0 -> 3.2 ms (-4.8) while core 0 rises +6.3 ms; equal draw and block counts on both paths. | +4.5 to +5 | 0 | Not a K defect. The fix is the core split (`gxsplit`, docs/archive/PORT_3DS_CORESPLIT.md S6): words side on core 2 again. |
| 2 | **Chunk heads sent again at every use.** `plat_gpu_chunk_build` puts the first draw's layout block (attribute buffers, about 40-50 words), all 4 scale rows (about 20 words) and the cull word into every chunk; every use copies them, also when the GPU already holds them. The per-draw path (and D) sends each only on a change. | 245 chunk uses but D sends 73 layout blocks for the whole frame. Azahar with the fix (section 3): 198 of 245 layout blocks, about 155 cull words and 928 of 980 scale rows were not needed; 18 000 head words per frame not sent in gor_01 (pik_00 22 800, battle 9 100). Frame list gor_01 70 100 -> 54 200 words. | -0.2 to -0.4 (72 KB less copied and cleaned) | -0.5 to -2.5 (18 K command words, about 200 attribute-buffer reconfigurations and about 930 uniform-row writes less; the PICA cost per state write is not measured) | **`gxckheld=1` (built, section 3).** |
| 3 | **Command list splits.** K submits each run of words as its own list (`ck_submit`): 3 lists + a citro3d split per frame, D 1 list. At each list end the GPU drains, the P3D interrupt goes to GSP, GSP starts the next entry. | `lists submitted 3, citro3d splits 1` | ~0 | +0.2 to +0.6 | Fewer runs: the clear as a fixed block (census 2.2: it causes the one `c3d flushes`), no mark split in mono (rank 4). `gxsubmit` (one native submit) was slower on the console (GS: core 0 +3 ms), so it is not this fix. |
| 4 | **Stereo marks in mono frames.** With `gxstereo=0` each mark (2 per frame) writes every valid uniform row and the fog LUT (about 400-600 words), ends the run (one more list), and drops what the model holds: the next draw sends a flush, the 3 class blocks and the layout again. | `marks 2`, `flushes 3` | +0.1 to +0.2 | +0.1 to +0.3 | `gxstereo=1` (exists, never run): `DAB(K;K gxstereo=1)` first, then a console A/B. |
| 5 | **Class interning on core 0** (`gxone`): about 650 id lookups and 424 region copies per frame at the state boundaries. D copies the whole state into the record instead. | `state changes 424`; tev 54 / tex 370 / pix 227 hits | +0.2 to +0.5 (net of D's state copy: unknown) | 0 | Part of rank 1 under gxsplit; no narrow fix. |
| 6 | Memory traffic of the frame list itself (280 KB written per frame into cached linear memory, cleaned by C3D_FrameEnd's linear-heap flush). | 70 K words | included in 2 and 4 | included | Shrinks with 2 and 4. |

Not found: more class-block sends (counts equal D within 4 %), uncached memory, extra cache-clean calls (3 per frame in both),
store thrash (store resets 0 in steady frames; gor_01 store 96 % full: 62 844 of 65 536 words).

Explained core 0: about +5.0 to +6.1 of +6.3 ms. Explained GPU: about +0.8 to +3.4 of +4.3 ms; the rest needs a PICA cost
measurement of state writes (a `gpuprobe` case: N small draws with and without the layout block and 4 uniform rows between
them). The KH console step measures rank 2 directly.

## 3. The fix: `gxckheld` (default 0, temporary A/B)

`port3ds/plat/gpu.c`, `plat_gpu_chunk_build` / `plat_gpu_chunk_draw`. The chunk header keeps the word counts of its head
(`CkHdr.lay_n`, `sc_n`). With `gxckheld=1` a copied chunk use sends, as `oh_draw` does for a per-draw shader draw:
- the layout block only when `s_om` does not hold this stream and layout;
- the scale rows through `s_vg` (`vsh_scales_rows`, then `oh_unif_flush`): only the rows whose values change;
- the cull word only when the cull mode differs;
- then the chunk from its first draw packet, unchanged (later draws of the chunk as before). The count patch of a partial
  batch and gxchunk=2's draw ends are moved by the words not sent. Called chunks (`gxcall`) are not changed.
Stats (Debug): `gxckheld frame N: per frame chunk uses, layout blocks held, cull words held, scale rows sent, head words not sent`.

### Azahar gates (dev build, 2026-12-01)

- Identity: `determ_ab.py --a "gxone=1 gxchunk=1" --b "gxone=1 gxchunk=1 gxckheld=1" --scenes gor_01,pik_00,battle --count 6`:
  18 of 18 shots identical (gor_01 6/6, pik_00 6/6, battle 6/6).
- Verify: `gxone=1 gxchunk=2 gxckheld=1` (register model compare at every chunk draw against the per-draw words), to frame 541
  (gor_01) and 481 (pik_00, battle): differ 0, one-sided 0 (gor_01 14 820 draws per window, pik_00 22 120, battle 7 521).

| Scene | chunk uses | layout held | cull held | scale rows sent (of 4 per use) | head words not sent | chunk words per frame | frame list words |
|---|---|---|---|---|---|---|---|
| gor_01 | 245 | 199 | 155 | 52 | 18 013 | 28 846 -> 10 738 | 70 140 (console K) -> 54 247 |
| pik_00 | 358 | 231 | 302 | 113 | 22 784 | 43 005 -> 20 296 | 58 711 with the fix |
| battle | 124 | 97 | 109 | 49 | 9 063 | 14 631 -> 5 621 | 22 972 with the fix |

(Before-values of chunk words are the console K logs; after-values the Azahar verify runs, game frame 480.)

PERF (LTO, `gx_perf_ab.py --repeat 2`): see section 4.

## 4. Azahar PERF

LTO build (`tools/port3ds/build.sh`), `gx_perf_ab.py --a "gxone=1 gxchunk=1" --b "gxone=1 gxchunk=1 gxckheld=1"
--scenes gor_01,pik_00,battle --repeat 2` (minimum kept), windows ending 121-241 frames after the warp, ms per frame:

| Scene | K frame | K busy | K+held frame | K+held busy |
|---|---|---|---|---|
| gor_01 | 50.1 | 39.6 | 50.2 | 39.5 |
| pik_00 | 50.3 | 48.6 | 50.4 | 48.6 |
| battle | 37.0 | 28.0 | 34.4 | 27.1 |

Core 0 in Azahar: -0.1 / 0.0 / -0.9 ms (battle is noisy). This agrees with the core-0 estimate of rank 2 (small). Azahar
does not model the PICA command cost, so the GPU part of rank 2 is open: the console step KH decides.

## 5. Console step

`tools/port3ds/console_session/next.json` step KH: configs D, K, Kheld (`gxone=1 gxchunk=1 gxckheld=1`), scenes gor_01 and
battle, 3 windows, retries 0. Read: core 0 `work`, render, GPU, and the `gxckheld frame` and `gxonehop ... words` lines.
Decision rule: Kheld wins when GPU or core 0 drops against K with the picture identical (Azahar shots). Then the head rule
becomes the only copy path (ledger row in docs/PORT_3DS_SWITCHES.md).

## 6. Next narrow steps (not done here)

1. `DAB(K;K gxstereo=1)` and `stereo_ab.py`, then add `K gxstereo=1` to a console step (rank 4).
2. A `gpuprobe` case for the PICA cost of a layout block and of a uniform-row write between draws (settles rank 2 and 3 GPU).
3. The clear as a fixed block in the frame list, so a steady mono frame is one run (rank 3).
4. gxsplit S6 (rank 1).
