# Core 0 draw path and the 16 KB I-cache (study, 2026-12-04)

Study only. No game code changed. New tools: `tools/port3ds/icache_reach.py` (static call-tree sizes from an objdump) and
`tools/port3ds/dispdraw_order.py` (callback order recorder over the Azahar GDB stub; NOT validated, see section 9).

## 1. Summary

| Item | Result |
|---|---|
| Cost of the I-misses | The console `gameprof` shows 9 to 13 I-misses per Kcycle in dispDraw and its callbacks. At about 27 cycles per L2 hit that is **24 to 35% of the cycles in that scope are I-miss stalls**. With dispDraw at about 60% of core 0 (22.3 ms per frame) this is about **3.5 to 4.5 ms per frame** (estimate from the two console numbers; not measured per callback). |
| What the number means | About 118 000 misses per frame (11 per Kcycle x 10.8 Mcycles) over 213 callbacks (gor_01) is about 550 misses (17 KB of lines) per callback: **each callback behaves like a cold start**. Two causes fit that: (A) the callback's own code is larger than 16 KB, (B) the callbacks of different types are interleaved and evict each other. The numbers here cannot tell them apart. Section 7 gives a one-run test. |
| Code size of one draw | Static (sum of the functions on the path, whole bodies): map object 32 KB, NPC pose draw 55 KB, shadow about 25 KB. Executed part is not known; the c2size split of core-2 code kept 25 to 35% of the bytes hot, which gives **map 11 to 16 KB, NPC and pose 19 to 28 KB**. So the map callbacks are near the limit and the pose callbacks are above it. |
| Biggest cheap lever | Group callbacks by type inside the opaque band (modes 0 and 1) of the 3D camera: **162 of 213 callbacks per frame in gor_01 are opaque and may be reordered**, 51 are order dependent. The random-order model gives about 40 to 60 type switches per frame today and 3 to 6 grouped. |
| Second lever | Smaller code: `-O3` on the GX files and on mapdrv/animdrv grows them by 12 to 41% against `-O2`; `-Os` is 15 to 43% below `-O3`. The release (LTO) build has GX setters **4.2 times larger** than the dev build (189 KB against 45 KB of `GX*` symbols). |
| Rejected | Thumb: GCC 16.1 stops with `sorry, unimplemented: Thumb-1 'hard-float' VFP ABI` (ARMv6K has no Thumb-2). The whole game is hard-float. |

## 2. The six callbacks

Build: `build/3ds/game-dev/ttyd.elf`, string `#1248 95c224e4` matches the console log. Names from `arm-none-eabi-addr2line`
(also `tools/port3ds/gameprof_names.py`). Counts and Azahar time are from one `gametime=1` window of gor_01 (map=gor_01 story=30
seed=1, frame 800, dev build, Azahar; the ms are Azahar ticks, the counts are per frame). One call is one `dispEntry`.

| cb@ | Function | Source | dispEntry calls per frame (cam / mode) | Azahar us per frame | Share of callback time |
|---|---|---|---|---|---|
| 00188c80 | `mapDispMapObj` | mapdrv.c:3069 | 87 (cam 4 / 0), 17 (4 / 1), 5 (4 / 2) | 1 290 + 248 + 109 | 13% |
| 00188fb8 | `mapDispMapGrp` | mapdrv.c:3085 | 22 (4 / 0) | 1 784 | 14% |
| 001a142c | `npcDisp` | npcdrv.c:420 | 14 NPCs x 3 entries: 14 (4 / 0), 14 (4 / 1), 14 (4 / 2) | 271 + 5 525 + 66 | 47% |
| 0029bedc | `marioDisp` | mario.c:2492 | 1 (4 / 1) | 695 | 6% |
| 0018dc88 | `shadowDisp` | shadowdrv.c:964 | about 10 over cameras 1, 2, 4, 5, 7 (modes 9, 5, 2, 0, 7) | 355 + 336 + about 70 | 6% |
| 001a92c0 | `mobjDisp` | mobjdrv.c:405 | 1 (4 / 1), 1 (4 / 2), 1 (4 / 0) | 328 + 262 + 1 | 5% |

All other callbacks of the window: `partyDisp` 1 (570 us), `statusWinDisp` 1 (497 us), `iconDisp` 4 (66 us), about 20 one-call
entries of mode 7 (`imgCapture`, `envCapture`, camera captures), `bgDisp`, `camLetterBoxDraw`, `animPaperPoseDisp`,
`disp_texture`. Total 213 calls, 12.5 ms Azahar. pik_00 has 297 map calls (doc `PORT_3DS_60FPS_PATH.md`).

### 2.1 Per-frame call tree of each callback (static, from source)

| Callback | What runs per call | Game code | Port code |
|---|---|---|---|
| `mapDispMapObj` / `Grp` | `mc_begin`, `_mapDispMapObj` (camera lookup, depth bias in a group, mode state `GXSetBlendMode`/`GXSetZMode` ..., fog, `GXLoadPosMtxImm` and normal matrix, cull mode) then `nmapDrawParts`: per object `nmapObjOutside` (cull), per part `mapSetTextureMatrix`, `mapSetMaterialLastStageBlend`, `mapSetLight` (lit parts only) | mapdrv.c (2 KB `_mapDispMapObj`, 5.7 KB `nmapDrawParts`, 1.8 KB `mapSetPolygon`, 1.6 KB `mapSetMaterialL` on the fallback arm) | `gx_ret_ctx`, `gx_ret_apply`, `gx_ret_classes`, `gx_ret_draw_mesh` -> `gx_dlcache_run_lists` (batch open and close), `gx_ret_ctx_after`; GX setters -> `state_event_i` (gx_split.c, 2.5 KB) -> ring write; 229 native parts, 38 GX-path parts per frame (gor_01) |
| `npcDisp` | mode 0: `mtx_setup`, dim colour, `npcLuigiPoseFlip`, `animPoseMain` (pose evaluation; mostly done earlier by `animprejob`), `animPoseDrawMtx(pass 1)`; mode 1: pass 2; mode 2: pass 3 | animdrv.c: `animPoseMain` 3.3 KB, `animPoseDrawMtx` 1.5 + 2.5 KB, `portAnimPoseMainBody` 7.6 KB, `dispProc` 5.1 KB, `renderProc` 7.5 KB, `pushGXModelMtx_*` 2.5 KB, `animSetMaterial_TextureMemo` 1.9 KB | material, channel, texture, TEV setters (about 33 per draw, 7 351 setter calls per frame in gor_01 before memo), `nanim` for vertices, `state_event_i` |
| `marioDisp`, `partyDisp`, `mobjDisp` | same pose code as `npcDisp` (`animPoseDrawMtx`, `dispProc`, `renderProc`) | shared with NPC | shared with NPC |
| `shadowDisp` | one 11 KB function: ray casts (`hitCheckVecFilter`, 868 B + 10 KB `_impl`, 8 rays per frame), then 3 passes of about 10 setters with `GXCopyTex`, `GXLoadTexObj`, `GXSetViewport`, `GXSetProjection`, `gx_macro_rec/play` | shadowdrv.c | GX setters, `gx_macro_*` |

The same GX setter and ring code (about 12 KB of `GX*` setters, `state_event_i`, `ring_commit`, `apply_layout`, `gx_imm_spans`)
runs in every callback. That part is the common core; it is what stays warm only if the callbacks around it are of one type.

## 3. Method and limits

* Sizes: `nm -S` of the dev ELF (non-LTO, so one symbol per function; `icache_reach.py --sizes`). Release sizes from
  `build/3ds/game/ttyd.elf` (LTO; many functions are inlined and have no symbol there).
* Call trees: direct `bl`/`b` edges of `objdump -d` (`icache_reach.py`). Indirect calls (callbacks, vtables, TEV callbacks) are not followed.
  Reach is an **upper bound**: it counts every arm of every function.
* Executed bytes per draw are **not measured**. Azahar has no cache model, `pc_sample.py` is too sparse (130 busy stops per run), and
  no instruction trace exists. Every "executed" number below is an estimate: whole-function bytes times 25 to 50% (c2size measured 25%
  for `gx_draw_vsh`: 9 992 B to 2 536 B, 33% for `dec_one`: 7 156 B to 2 332 B).
* Set conflicts: the I-cache has 128 sets of 4 lines (set index = address bits 11..5). Code that is contiguous and at most 16 KB uses no
  set more than 4 times. The same bytes scattered at random lose lines to conflicts (Poisson model, lines in a set with more than 4 owners):

| Hot bytes, random placement | 4 KB | 8 KB | 10 KB | 12 KB | 14 KB | 16 KB | 24 KB | 32 KB |
|---|---|---|---|---|---|---|---|---|
| Lines in overflowing sets | 0.4% | 3.8% | 6.8% | 10.6% | 15.0% | 19.5% | 37% | 51% |

  So even a 12 KB hot set loses about 10% of its lines unless it is placed contiguously.
* Dev against release: dev is `-O2`, no LTO, GX `-O3` off, but `TTYD_HOT_O3` still puts `-O3` on hitdrv, animdrv, mapdrv, mario_hit.
  Release adds LTO and GX `-O3`. The console `gameprof` runs in Debug mode (dev layout). The shipped layout is the release one, so
  measure the I-miss rate on the build that ships before a decision (section 8, step 1).

## 4. Hot code sizes

### 4.1 Build size

| | Dev (game-dev) | Release (game) |
|---|---|---|
| `.text` | 4 608 652 B | 5 141 668 B (+11%) |
| `GX*` symbols | 44 900 B | 189 156 B (4.2x; `GXSetChanCtrl` 852 to 3 400, `GXSetViewport` 824 to 2 472, `GXSetProjection` 728 to 2 644, `GXLoadPosMtxImm` 740 to 1 756) |
| `gx_*`/state/ring/batch symbols | 162 276 B | 199 148 B |
| map symbols (`nmap*`, `mapSet*`, `mapDisp*`) | 38 284 B | 46 812 B |
| anim symbols | 60 676 B | 77 452 B |

### 4.2 Compile flags: object `.text` of the same file (`arm-none-eabi-size`, dev include paths, no LTO)

| File | `-O2` | `-O3` (now: GX files and hot game files) | `-Os` | `-Os` against `-O3` |
|---|---|---|---|---|
| gx_split.c | 37 582 | 42 146 | 31 932 | -24% |
| gx_state.c | 81 791 | 92 501 | 60 685 | -34% |
| gx_dlcache.c | 45 262 | 64 052 | 36 721 | -43% |
| gx_ret.c | 9 963 | 10 835 | 8 894 | -18% |
| mapdrv.c | 66 341 | 80 313 | 53 389 | -34% |
| animdrv.c | 52 266 | 66 502 | 37 410 | -44% |
| npcdrv.c | 31 286 | 41 626 | 25 555 | -39% |

`-O3` against `-O2` measured -4% busy for GX (Azahar, `PORT_3DS_60FPS.md`) and "no measurable gain" for the game files. Azahar has no
I-cache, so those A/Bs could not see the cost of the growth. Thumb: `-mthumb` fails on any function of a hard-float build
(`Thumb-1 'hard-float' VFP ABI` unimplemented, even in libc headers); soft-float objects cannot link with the hard-float ones.

### 4.3 Per-draw path, function sizes (dev, bytes; whole function)

Map object, native part (the common case):

| Function | Size | Function | Size |
|---|---|---|---|
| `nmapDrawParts` | 5 680 | `GXLoadPosMtxImm` + `load_pos_mtx_fast` | 740 + 252 |
| `_mapDispMapObj` | 2 304 | `GXLoadNrmMtxImm` | 664 |
| `state_event_i` | 2 464 | `GXSetBlendMode` / `ZMode` / `AlphaCompare` / `ZCompLoc` | 488 / 456 / 532 / 396 |
| `mapSetPolygon` (fallback arm) | 1 848 | `GXSetFog` | 676 |
| `mapSetMaterialL` (lit arm) | 1 600 | `GXSetCullMode` | 400 |
| `apply_layout` | 1 004 | `ret_classes` / `ret_ctx` | 908 / 1 264 |
| `nmapObjOutside` | 984 | `gx_dlcache_run_lists` | 636 |
| `mapSetTextureMatrix` | 980 | `gx_ret_apply` | 484 |
| `gx_imm_spans` | 944 | `ring_commit`, `gx_ret_draw_mesh`, `gx_ret_ctx_after` | 220, 216, 296 |
| `dispDraw` | 828 | `memcpy`, `memcmp` | 296, 216 |
| `mapSetMaterialLastStageBlend` | 536 | | |

Sum of the listed functions: **32 032 B**. Estimated executed (25 to 50%): **8 to 16 KB**. The arms that are not executed in the
common case (verify mode, rebake, GX fallback, depth-bias group path, lit-part light loop) are in the same functions as the hot
code, which is why a hot/cold split pays here.

NPC / pose draw: `animPoseMain` 3 296, `animPoseDrawMtx` 1 536 + `_animPoseDrawMtx` 2 492, `portAnimPoseMainBody` 7 608, `dispProc` 5 052,
`renderProc` 7 476, `pushGXModelMtx_Transform/JointNode` 1 276 + 1 240, `animSetMaterial_TextureMemo` 1 900, `mtx_setup` 716, `npcDisp` 532,
the setters (`GXSetChanCtrl` 852, `GXLoadTexObj` 852, `GXLoadTexMtxImm` 1 212, `GXSetTexCoordGen2` 636, `GXSetChanMatColor` and `AmbColor`
648 each, `GXSetTevKColor` 436, `GXSetVtxDesc` 500, `GXSetArray` 488, ...) and the common GX core: **55 424 B** listed, estimated executed
**14 to 28 KB**. These callbacks cannot fit in 16 KB as they are.

Shadow: `shadowDisp` 11 124 B (one function, the largest single hot function in the draw path), about 12 setters (8 KB), `gx_macro_*`
(2 KB), `hitCheckVecFilter` 868 + 10 152. Listed about 25 KB; executed estimate 10 to 14 KB; 8 calls per frame.

## 5. Frame areas (owner question 1)

Static reach of each `marioStMain` slot (`icache_reach.py`, depth 2 / depth 3, libc, logging and allocator edges skipped). This is an
upper bound; "executed" is the estimate in section 3. Verdicts: **fits** = the executed set is below 16 KB alone, **could fit** =
below 16 KB after a hot/cold split or a restructure, **cannot** = above 16 KB even after that, the area must be cut into phases.

| Area | Reach d2 / d3 (bytes) | Verdict | Note |
|---|---|---|---|
| seq, card, bg, shadowMain, anim, window, img, light, offscreen, icon, ext, env, countdown, winMgr | 0.1 to 2.4 K / 0.3 to 2.4 K | fits | each is tiny; the sum of all is below 16 KB |
| camMain | 5.2 K / 6.3 K | fits | |
| mapDisp (frustum loop over 1 100 to 1 300 objects) | 11.3 K / 13.6 K | fits | already a tight loop; `mapdispjob` runs it in parallel |
| hitMain + `hitCheckVecFilter_impl` | 5.4 K / 7.2 K + 10.2 K (one function, 9 to 11% of busy) | could fit | `_impl` is hot almost whole (a tight vector loop), 10 KB leaves 6 KB for the rest |
| mapMain | 16.2 K / 19.1 K | could fit | most of it is load-time code (`mapEntry`, build); per-frame part is small |
| evtmgrMain (47 script commands per frame in pik_00) | 21.9 K / 23.8 K | could fit (core), tail always misses | the interpreter loop is small; each command handler is another cold block, so a few misses per command are normal |
| statusWinMain, psndMain, effMain | 5.5 K, 17.8 K, 2.1 K (d3 20 K) / 6.5 K, 23 K, 20 K | fits / could fit | |
| npcMain | 28.6 K / 53.4 K (11.2 ms Azahar in gor_01, the largest logic block) | cannot | many unrelated per-NPC behaviours; `animprejob` already moves pose work to another core |
| mobjMain, fadeMain | 19.3 K, 28.4 K / 32.5 K, 47.2 K | cannot (per frame mostly idle) | low per-frame cost, not a priority |
| marioMain, partyMain, battleMain, itemMain, winMain | 98.7 K, 46.7 K, 68 K, 50 K, 42 K / 80 K to 153 K | cannot | large game state machines; only the phases that run every frame matter (mario movement, mario hit 23.6 KB) |
| camDraw (dispSort, dispDraw, callbacks) | 25.6 K / 46 K (without callbacks' reach through pointers) | see below | |
| dispDraw: map callbacks | 23 K / 49 K whole reach; 32 KB on the native path | could fit | 8 to 16 KB executed; needs the hot/cold split and contiguous placement |
| dispDraw: pose callbacks (npc, mario, party, mobj) | 22 K / 36 K; 55 KB path | cannot as one unit; could fit as two phases | split pose build and GX emission (section 6, option E) |
| dispDraw: shadowDisp | 85 K / 135 K whole reach; 25 KB path | could fit | 8 calls per frame; hot/cold of the 11 KB function |
| dispDraw: UI (statusWin, icon, party) | 5.5 K | fits | |
| gx_split writer (state_event_i, ring) | 4 to 5 KB executed | fits | but it is part of every callback's set |

Reading: core 0 runs one frame as a chain of areas, and the chain is long (about 30 slots). Areas of 5 to 12 KB follow each other, so
even "fits" areas evict the next area's code. The area **order** is fixed by the game, the draw **order** inside dispDraw is a sort
(section 6.1) that can change.

## 6. Options

### 6.1 Batching by type (owner question 2)

`dispSort` sorts all entries by `order = offset_tbl[mode] +/- z` (`qqsort`, the game's own quick sort, not stable) and `dispDraw`
calls them in that order per camera. The offsets form **bands**: mode 3 and 4 (no depth) 100 000, mode 5 300 000, **modes 0 and 1
400 000** (near to far), mode 9 500 000, mode 2 600 000, mode 10 700 000, mode 6 900 000, mode 8 1 000 000, mode 7 (captures) 1 100 000.
So the sort already groups by render mode, but inside the 0/1 band the z of the object decides, and objects of all types mix.

Per frame in gor_01 (camera 4 unless noted):

| Class | Calls | Reorderable? |
|---|---|---|
| Opaque band, modes 0 and 1: map objects 104, map groups 22, NPC pass 1 and 2: 28, mario 1, party 1, mobj 2, icon 4 | **about 162** | yes, between types (see rules) |
| Translucent and special: map mode 2 (5), NPC mode 2 (14, early-out passes), mobj mode 2 (1), shadow modes 9, 5, 2 (about 8), mode 3 (bg, letterbox) | about 29 | no: blend order (far to near), shadow passes read what was drawn |
| Captures and offscreen: mode 7 (`imgCapture`, `envCapture`, `offscreenDisp`) | about 20 | no: they copy the frame buffer at that point |
| UI cameras | 2 | no (own camera) |

**About 76% of the callbacks are opaque and reorderable, about 24% are order dependent.**

Type switches in the 0/1 band, random interleaving model (the order itself was not captured, section 9): types map (126 of 162),
NPC (28), pose-other (4), icon (4). Expected switches between neighbours = N x (1 - sum of squared shares). NPC entries of one NPC have
equal order, so they are mostly adjacent (14 units): **about 40 to 60 switches per frame today, 3 to 6 grouped** (map, NPC, pose-other,
icon). In pik_00 (297 map calls) the map share is higher and there are fewer switches but more map callbacks per NPC.

Grouping proposal: stable sort by (camera, band, type class, z) for modes 0 and 1 on the 3D cameras. Type class = the callback
function after merging functions that share code: map object and map group; NPC, mario, party, mobj (all use `animPoseDrawMtx`); icon.
Order inside a type stays z, so the near-to-far overdraw saving stays inside each type.

Rules that must hold (game state identical, near-identical pixels):

1. **Per NPC the order mode 0 -> mode 1 -> mode 2 must stay.** `npcDisp` mode 0 runs `animPoseMain` (pose state) and pass 1; modes 1 and 2
   are later passes of the same pose. Keep the three entries of one NPC in this order (they already sit in bands 0/1 and 2).
2. Callbacks that touch shared state outside the draw (`current_mp`, `currentWorkPtr`, `GXSetProjectionv` depth bias in a map group, light
   and fog set by one callback and read by the next) need a check: each callback must set what it needs, not inherit it. `dispDraw` re-sets blend,
   z mode and alpha compare per entry, which is the main protection. A list diff (`gpu_list_diff.py`, `determ_ab.py`) on gor_01, pik_00 and a battle finds the rest.
3. Opaque z-buffered draws change pixels only on **equal depth ties** (`GX_LEQUAL`: the later one wins) and coplanar layers. The map uses
   `MAPOBJ_FLAG_DEPTH_BIAS` for the deliberate layers; keep type-internal order (z) so those layers keep their order inside the map type.
   Ties between types (an NPC billboard in the plane of a map decal) can flip: a few pixels at most, which the owner accepts.
4. Offscreen callbacks (`*_off`, camera 1) call `sysWaitDrawSync` and read the bounding box; keep them out of the regrouping.
5. Do it in `dispSort`'s comparator (one place, `dispdrv.c`), not in the callbacks. Unstable `qqsort` ties become stable with the new key, which also makes runs reproducible.

Expected effect (model): the map cluster (126 calls, 27% of callback time in Azahar) runs back to back with one 8 to 16 KB set. If the set is at most 12 KB and
placed well, misses per map callback fall from about 550 to 100 to 150. That is **about 13% of all dispDraw misses**, plus about 5% from
the pose cluster (18 draws share `dispProc` and `renderProc`). Together **15 to 20% of the misses, 0.6 to 0.8 ms per frame**. If cause (A)
holds (callback code larger than 16 KB) the gain is lower, about 5 to 8%.

### 6.2 Option table

Working set = executed bytes per draw of the area, estimate. "I-miss" = change of the I-misses in dispDraw and callbacks (not of the frame).

| Option | Working set after (map / pose) | I-miss change (estimate) | Risk | Effort |
|---|---|---|---|---|
| **G. Batch by type** (6.1) | unchanged (8 to 16 KB / 14 to 28 KB), but kept warm across the cluster | -15 to -20% (0.6 to 0.8 ms) | state leaks between callbacks; tie pixels; fixed by list diff and the owner's relaxed visuals | small: comparator in `dispdrv.c`, about 50 lines, plus a verify run |
| **D. `-Os` or `-O2` instead of `-O3` on GX, mapdrv, animdrv, npcdrv** (section 4.2) | -20 to -30% bytes: map about 6 to 12 KB, pose about 10 to 20 KB | -10 to -25% in the touched code; costs 3 to 8% more instructions there (unmeasured) | low; slower per instruction, the result depends on the hardware | small: CMake flags per file, one build, one console A/B (Azahar cannot see this) |
| **A. Hot/cold split** of `nmapDrawParts` (5.7 KB), `_mapDispMapObj` (2.3 KB), `state_event_i` (2.5 KB), `gx_dlcache_*`, `shadowDisp` (11 KB), `portAnimPoseMainBody` (7.6 KB), `renderProc` (7.5 KB), `dispProc` (5 KB) | map 6 to 10 KB, pose 12 to 20 KB, shadow 6 to 8 KB; the c2size result (9 992 to 2 536 B and 7 156 to 2 332 B) is the model | -15 to -25% | medium: manual outlining of verify, rebake, fallback and group arms; branch layout changes; the code must stay identical | medium: about 10 functions, 1 to 2 days with the existing diff tools |
| **B. Function ordering** with `--section-ordering-file` (ld 2.46 supports it; the stock `3dsx.ld` has `*(.text) *(.text.*)`, so `.text.hot` has no special place) and `-ffunction-sections`, hot list from section 4.3 | no byte change; removes the 10 to 19% conflict loss of a scattered 12 to 16 KB set (table in section 3) | -5 to -12% of all misses (more when the set is near 16 KB) | low for correctness; LTO makes names unstable (ltrans partitions), so the list needs a release-build symbol check. Dev (no LTO) is easy | small to medium: ordering file generated from `gameprof` rows or this doc; one link option; a script that checks the names exist |
| **C. Thumb** | not possible | none | none | rejected: `Thumb-1 'hard-float' VFP ABI` is unimplemented, ARMv6K has no Thumb-2, soft-float objects do not link with hard-float ones. Even integer-only files cannot be Thumb in a hard-float build |
| **E. Two phases per area** (pose: build all transforms and material choices first, then emit all GX; map: cull, matrix, light first, emit second) | map: A 4 to 6 KB + B 6 to 8 KB, each below 16 KB; pose: build 8 to 12 KB, emit 10 to 14 KB | -20 to -35% inside the restructured callbacks (pose cluster: 47% of callback time), 0 for the map (already near 16 KB) | high: changes game order (state read after state written), `animprejob` and `nanim` already hold part of it; needs the same GX events | large: weeks; it is the "retained item" direction of nmap and nanim |
| **F. GX setters and ring writes off core 0** | core 0 keeps the game code (the pose path 14 to 28 KB falls to about 8 to 14 KB of game code only); the setter code (about 12 KB core) moves to core 2 where it already exists as the decoder | -30 to -50% for the callbacks that move (the setters are 24 to 28% of core 0 busy; samples: `state_event_i` 12% self in gor_01) | high: needs a recorded form of the setters (native retained draws for npc and shadow, the "nmap" / "nanim" route); core 2 is the critical thread and has its own 30 KB hot path | large: this is the 60 fps plan's native render work; the I-cache effect is a side result |

Ranking by (I-miss reduction) / (effort and risk): **G (batch), D (flags), B (ordering), A (hot/cold), E, F**. G, D and B are small and can be A/B tested on the console
independently; A is the safe structural step after G shows whether the miss cause is interleaving (B) or size (A).
Combined estimate of G + D + B + A on the map and shadow callbacks: **-35 to -50% of the dispDraw I-misses, 1.5 to 2.2 ms per frame**
(of the 3.5 to 4.5 ms I-miss stall). E and F come on top only for the pose cluster (47% of callback time).

## 7. Measurements needed (owner gated; one console session)

The numbers above stand on two console aggregates and static sizes. Three cheap runs decide the order of work:

1. **Which build?** Run `gameprof` on the release (LTO, GX `-O3`) build and the dev build with `gameprofev=imiss,drmiss`. The release GX setters are 4.2 times larger; if its I-miss rate is higher, D comes first.
2. **A or B?** `gameprof` rows per callback already carry I-miss per Kcycle. Read `cb@00188c80` (map object) alone: with `ablate=cb_npc` (NPC callbacks left out) the map callbacks' I-miss rate shows whether
   the neighbours evict them. A fall of more than 30% means interleaving (cause B, option G pays). No change means the callback's own size (cause A, options A and D).
3. **Executed bytes.** The PMU has no per-address view; a one-time instruction trace is not available. Use `gameprof` I-miss counts per callback divided by lines (32 B) as the executed-bytes upper bound.

## 8. Order of work

1. Console: runs 1 to 3 of section 7 (one session, short).
2. Option G (comparator) behind a switch with the lifecycle rule (A/B, then the winner becomes plain code; the switch is removed). Verify with `determ_ab.py` and `gpu_list_diff.py`.
3. Option D: `-O2` or `-Os` per file; A/B on the console with `gameprof`.
4. Option B: ordering file from the hot list; check names in the release link.
5. Option A for the functions that remain large.
6. E and F only as part of the native render stages.

## 9. Tools and limits of this study

* `tools/port3ds/icache_reach.py --dis dis.txt --sizes sizes.txt --root FUNC --depth N [--list] [--skip REGEX]`:
  the numbers in sections 2 to 5 (objdump of the dev ELF, `nm -S` sizes).
* `tools/port3ds/dispdraw_order.py`: records the callback order (breakpoints at the `blx` in `dispDraw`) and prints calls per (camera, mode).
  **Not validated.** Its only run waited for the wrong log path and stopped at the start wait; a third Azahar run was outside the limit of this task.
  The type-switch counts in 6.1 are therefore a model, not a measurement. Run it once (about 40 s) to replace them.
* Azahar runs used: 1 (`gametime=1`, gor_01, 800 frames; the counts and us in section 2) plus 1 aborted GDB run. No console runs.
* Azahar times are emulated ticks. They give the callback mix (counts, shares) but not I-cache behaviour.

## 10. Implementation of options G and D (2026-12-04, branch of this task)

* **G, switch `dispgroup`** (TEMPORARY, docs/PORT_3DS_SWITCHES.md): `dispSort` calls `port_disp_group()` (port3ds/game/dispgroup.c) after `qqsort`.
  In each run of consecutive opaque (mode 0/1) camera-4 entries whose callback is `mapDispMapObj`/`mapDispMapGrp` (class 1) or `npcDisp`,
  `marioDisp`, `partyDisp`, `mobjDisp` (class 2; the per-file tests `port_dispcls_*` sit at the end of mapdrv.c, npcdrv.c, mario.c, party.c, mobjdrv.c),
  the entries are stably partitioned by class (class of the first entry first). Every other entry (icon, bg, translucent, shadow, capture, other cameras)
  ends the run and stays in place. Order inside a class is the sorted order, so per-NPC mode 0 -> 1 -> 2 and the map's depth-bias layers are unchanged.
  `dispgroup=2` only counts. Debug mode only. Counter line `[DISPGROUP]` every 120 frames: callback-function switches and class switches per
  frame, before and after, entries moved, runs regrouped.
* **D, CMake option `TTYD_DRAW_OPT`** (`O3`, `O2` or `Os` on the GX files, `animdrv.c`, `mapdrv.c`, `npcdrv.c`): REMOVED 2026-12-05 after the console test (see "Console results 2026-12-05"). The draw path stays `-O3`.

## 11. Implementation of options B and A (2026-12-04, branch of this task)

### 11.1 Option B: function ordering (`TTYD_HOT_ORDER`, `tools/port3ds/hot_order.py`, `hot_order.txt`)

REMOVED 2026-12-05: the console showed no effect (see "Console results 2026-12-05"). The option, the generator and the list are deleted. Idea: a `--section-ordering-file` fragment put the core-0 draw-path functions (98 KB dev, 189 KB release) contiguously at the start of `.text`.

### 11.2 Option A: hot/cold split (always compiled in)

Rare arms moved into `__attribute__((noinline, cold))` functions; the code in them is the original code, moved. Only port code and `#ifdef TARGET_PORT` code
changed, so the matching build is untouched. `.text` of the function, dev build (`nm -S`, no LTO), before and after:

| Function (file) | Before | After | Moved out (size) |
|---|---|---|---|
| `nmapDrawParts` (mapdrv.c) | 5 680 | 3 992 | verify mode `nmapPartVerify` (1 348), rebake of a lit part `nmapPartRebake` (320) |
| `state_event_i` (gx_split.c) | 2 464 | 2 244 | `se_full_words` (52), `se_copy_words` (84), `se_stat_event` (136) |
| `dispProc` (animdrv.c, with the inlined `materialProc`) | 5 052 | 640 | Vivian hair arm `dispProcVivian` (1 212); the rest of the former size was inlining that no longer happens |
| `shadowDisp` (shadowdrv.c, with `cylinderShadowDraw` inlined) | 11 124 | 10 724 | `shvInit` (first use, 152), `shadowAblVolume` (ablate arm, 52) |
| `renderProc`, `portAnimPoseMainBody` | 7 476, 7 608 | unchanged | not split: the rare arms there are profile-counter macros (`PC_*`) and version `#if`s inside the draw loop, no separable block; left for a restructure |

The whole dev `.text` falls from 4 621 828 to 4 619 476 B (-2 352 B). Hot function sizes: map object path -1 688 B (`nmapDrawParts`), setter core -220 B,
pose group walk -4 412 B (`dispProc`), shadow -400 B. These are static sizes of whole functions; the executed bytes (`gameprof` imiss) decide.
Cold functions go to `.text.unlikely.*`, away from the hot code, and the branches to them carry the unlikely hint (`__builtin_expect` where the test sits in the loop).

### 11.3 Identity (Azahar, `determ_ab.py`, shots 185..190 after the map warp, dev builds)

Six Azahar runs (the limit), dev builds, `--build` = base (the parent commit), shots of `determ` (EFB, 608x480 PPM), same seed path as the other A/B tools:

| Pair | gor_01 | pik_00 |
|---|---|---|
| base against `cold` (hot/cold split, `TTYD_HOT_ORDER=OFF`) | 6 of 6 shots byte-identical | 6 of 6 byte-identical |
| base against `ho` (split + function ordering, removed) | 6 of 6 byte-identical | 6 of 6 byte-identical |

The shots are not blank (gor_01: 91.5% of the pixels off the commonest colour, about 33 700 colours; pik_00: 72.9%, about 20 600 colours). The ordering alone
(`ho` against `cold`) follows from the two rows. The dev build and the release build both link with the option ON (section 11.1).

### 11.4 Console

`tools/port3ds/console_session/icache1.json`: CIAs `hotcold` (split only) and `hotorder` (split + ordering, option removed), steps
`IC_HOTCOLD` and `IC_HOTORDER` (plain fps, `gameprof` with `drmiss,imiss` and `imiss,stall_ibuf`). The base CIA of this pair is built from the commit before
the split; the build commands are in the `note` of the manifest.

## Console results 2026-12-04

Status: icache1.json NOT completed. The console stopped answering after the first step.

Builds (release, ccache): base, o2 and os come from commit b8fb97d9 (the last commit before the hot/cold split; worktree
`../ttyd-icache-base`), because the base CIA of the hotcold pair must not contain the split. hotcold and hotorder come from port3ds
(59eea744) with `-DTTYD_HOT_ORDER=OFF` / `ON`. All five CIAs are in `build/3ds/icache1/` (not committed). Run line: `session.py run
--manifest icache1.json --ip 192.168.8.221 --owner-go --no-supervisor --cia base=... --cia o2=... --cia os=... --cia hotcold=... --cia hotorder=...`.

| CIA | scene | config | fps (IP) | frame ms | core-0 busy ms | dispDraw us | camDraw us | Kcyc | imiss/Kcyc | drmiss/Kcyc | stall_ibuf | type switches |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| base | gor_01 | IP | about 42.5 (23.8 ms, 2 windows 23.6-23.9) | 23.8 | 22.0 | - | - | - | - | - | - | - |
| all other cells | | | not run | | | | | | | | | |

Run record: step IC_BASE.gor_01.IP PASS (first boot, no gxsplit stall in this run). The next step IC_BASE.gor_01.IC
(restart of the installed CIA with dispgroup=2) ended with "unreachable: no start and no answer". After that the console answers
ping but ports 5060, 5061 and 21 refuse connections: the game is not running and the console needs a manual start of TTYD. A resume
attempt gave "neither the dev server nor FTP answers". No crash text for that restart was collected.

Decisions: none. dispgroup, O2/Os, hotcold and hotorder are all undecided. Rerun the manifest after the console has TTYD started:
`session.py run --resume --out <dir> --no-supervisor` with the same --cia options.

## Console results 2026-12-05

Build #1334 family, vsync=0, seed=1, median fps over the run windows (icache2.json).

| Variant | gor_01 fps | pik_00 fps |
|---|---|---|
| base (`-O3` draw path) | 40.2 | 35.2 |
| `-O2` (`TTYD_DRAW_OPT=O2`) | 34.9 | 35.4 |
| `-Os` (`TTYD_DRAW_OPT=Os`) | 27.9 | 33.8 |
| hot function order (`TTYD_HOT_ORDER`) | 40.2 | 35.1 |

Decision: keep `-O3`. A smaller draw path does not pay (O2 -13% on gor_01, Os -31%). Function ordering is neutral. The options
`TTYD_DRAW_OPT` and `TTYD_HOT_ORDER`, `tools/port3ds/hot_order.py` and `hot_order.txt` are removed. The hot/cold split (option A)
and the other levers stay. The manifests icache1.json and icache2.json still name the removed CIAs (history; do not rebuild them).

## 12. Decision 2026-12-06: where the draw time goes, and the first step (switch `drawnext`, removed)

Data: console build 6803a4da + gpsub, gor_01 and pik_00, gameprof sub-scopes (`gameprofsub=6`, rows scaled by 6, rows EXCLUSIVE),
last 120-frame window, `q1205b_2302_gpsub`. Frame 29.7 ms in the sub run (about 1.2 ms of that is the marks). The gor_01 D run
(`GPSUB_D.gor_01.GB`) did not start ("no new boot line"), so the data-side numbers below are pik_00 (frame 35.2 ms).

**Where the time goes (gor_01, ms per frame, I-stall = `stall_ibuf` per Kcyc):**

| Group (callback) | Rows | Sum | I-stall |
|---|---|---|---|
| Pose draw (`cb@001a8200`, 227 poses) | a.draw 2.79, a.tex 1.67, a.light 1.00, a.setup 0.67, a.layout 0.64, a.mtxload 0.62, a.tev 0.55, a.mtx 0.53, a.blend 0.52, animOut 0.67, a.paper 0.16 | 9.8 (44 us per pose) | 255 to 497 per Kcyc |
| Pose node (`cb@002a5784`, 340 nodes) | a.node 1.28, a.dispcb 0.33 | 1.6 | 381 / 485 |
| Map (`cb@0018a480`, 240 parts) | m.n_apply 0.64, b_prev 0.60, groupset 0.57, cull 0.55, mtx 0.46, lookup 0.43, cullfog 0.42, tail 0.33, b_chk 0.32, b_rest 0.31, ctx 0.29, b_begin 0.29, texmtx 0.21, n_mesh 0.20, psetup 0.17, glue 0.15, n_after 0.13, n_class 0.12 | 6.2 | 113 to 534 |
| `x.stateev` (`state_event_i`, 483 calls) | one row | 1.7 (3.5 us, 2 700 cycles per call) | 351 |
| `dispDraw` itself, `dispSort`, `camDraw`, `sysDummyDraw` | | 1.2 | 383 to 533 |

Draw rows total about 20 ms of the 29.7. A weighted I-stall of about 330 cycles per Kcyc is **about 6.5 ms per frame** (estimate). At
about 19.5 cycles per I-miss (stall_ibuf / imiss) this is about 18 I-misses per Kcyc, about 340 000 per frame. A row such as
`a.tex` (7 us, about 5 400 cycles per call) takes about 100 misses per call; its code is a few KB, so the lines are not its own
footprint: the previous steps of the same pose have evicted it. **The whole per-pose path (about 14 to 28 KB executed, section 4.3)
runs as a cycle larger than the 16 KB L1, so every step meets a cold cache.** This matches the neutral results of type batching
(each callback is the cycle, not the order of callbacks).

A caution from section "Console results 2026-12-05": `-Os` (smaller code) loses 31 % on gor_01 and `-O2` 13 %. So the instruction
count of the draw path matters more than its bytes. Removing I-misses by making code smaller is not a lever; removing
instructions or whole steps is.

**x.stateev:** `state_event_i` copies on average 9 words in runs (per frame: 529 state events, 10 628 state words, 68 KB of ring).
The copy is cheap. The row costs 2 700 cycles per call (gor_01) because of 24 I-misses (about 470 cycles) and, from the pik_00 data
run, about 14 data misses per call (drmiss 6.4 and dwmiss 3.1 per Kcyc; the ring lines were last read by the gxback thread on core 2,
so the first write of each 32-byte line goes through the L2 and the SCU). Plus the `publish()` after each commit: two sequentially
consistent atomic operations, each a full barrier on ARMv6 (cp15 DMB), 1 102 per frame, of which 529 are state events whose
following event publishes them anyway.

### Options (estimates, not measured)

| Option | Core-0 gain | Risk | Verdict |
|---|---|---|---|
| (a) all draw callbacks on another core beside logic N (own warm I-cache) | removes up to 22 ms of core 0, adds 22 to 24 ms to the other core (over 16.7: gor_01 20 to 24, pik_00 20 to 22) | very high: the callbacks write game state (pose time, loop counts, shadow placement, camera near/far, offscreen boxes) and read an open set (CORESPLIT section 2 and 3a) | rejected again: it fails two ways, the identity risk and the load of the other core. What CORESPLIT built instead: gxsplit (state words on core 0, GX words decode on the gxback thread, core 2), `c2par` (core 1). Core 0 keeps all callback game code because of the writes above. |
| (a2) map callbacks only on another core (they write no game state) | 6.2 + 1.7 of 29.7 | high: needs a second GX state machine and stitching in sort order (CORESPLIT 3b) | rejected before; no new evidence |
| (b) fewer / cheaper state events | `x.stateev` 1.7 ms + part of the publish and ring cost: estimate 0.1 to 0.4 ms for a cheaper hand-off, up to about 1 ms if the 483 state events per frame become about 250 (merge into the call event; needs the decoder to read the state words in the call event) | low for the hand-off, medium for the merge (decoder change) | **first step built: switch `drawnext`**, merge left as the next step |
| (c) pose step fission (compute a.layout, a.mtx, a.setup for all poses of a type into a table, then draw loop with only the GX steps) | the compute steps are 1.7 ms of rows; the I-stall share of each could fall from 330 to 100 per Kcyc: estimate 0.8 to 1.2 ms | medium: `animprejob` and `nanim` already hold part of it; the matrix results must be identical bit for bit | not started; next candidate after the `drawnext` console numbers |
| (d) remove instructions in a.tex / a.light / a.blend / a.tev (1.0 to 1.7 ms each): skip the setter when the material did not change (the `npcmemo` family) | estimate 0.5 to 1.0 ms | low to medium (GX state is identical by the memo rule) | next to (c) |

**Option (b) result: neutral, removed 2026-12-07.** Switch `stateev` (state event and its draw event in one `ring_reserve` and one publish; cached read index; `stateev=2` verify), console run `stateev.json` (4 windows per run, vsync=0, seed=1): gor_01 S0#2 23.5 ms against S1 23.4 and S1#2 23.5 ms, core-0 busy 21.6 in all runs; pik_00 S0 28.9 and S0#2 29.0 against S1 28.9 and S1#2 28.9 ms. The merged path, `st_unpend`, the stateev=2 wait and decode check, the cached read index and the "merged state" counter are deleted. The gameprof scope `x.stateev` (a measurement scope of `state_event_i`) stays.

### 12.1 Implementation: `drawnext` (switch removed 2026-12-07)

**Result: neutral, removed 2026-12-07.** Console build #1398 (vsync=0, seed=1): gor_01 frame 25.0 ms (drawnext=0) against 25.1 ms (drawnext=1), core-0 busy 23.2 against 23.2; pik_00 shown frames 21.9 against 22.4 per 60 vblanks (noise). drawnext=2 verify ran clean on both maps. The switch, its code paths and its manifest are deleted; the default (drawnext=0) behaviour is unchanged. The text below is the historical description.

- `drawnext=0` (default): unchanged.
- `drawnext=1`: (1) `ring_commit` does not call `publish()` for an `EV_STATE` event; the draw, imm, call or verts event that follows
  publishes both (the read index the decode thread sees moves in one step). (2) `wait_pos` publishes first when the write index
  is ahead of the published one, so a fence, a sync or a frame-end wait never waits for an event the decode thread cannot see.
  (3) `ring_reserve` requests the next four ring lines with PLD (ARM11 has no stream prefetcher).
- `drawnext=2`: as 1, and logs the first three waits that found an unpublished event (information, the code publishes).
- Game state, GX words and picture are unchanged by construction (same events, same order; only the time at which the decode thread
  may start on a state event moves later by the time of the next event).
- Estimate: 529 publishes less per frame (each about 2 full barriers, about 60 to 100 cycles each on ARM11 when the write buffer
  holds ring lines) plus about 2 000 data misses per frame hidden: **0.1 to 0.4 ms of core 0** (estimate; Azahar cannot model it).
  Console manifest (deleted) (fps 0/1, gameprof drmiss,dwmiss, verify). Remove the switch after
  the A/B (switch lifecycle).
- Verify (Azahar, dev build #1370, `determ_ab.py`, seed=1, shots 185..190 after the warp): `drawnext=0` against `drawnext=1`: gor_01 6/6 identical, pik_00 6/6 identical. `drawnext=2` not run in Azahar (the console manifest has it).

## 13. Pose draw path in chunks, run phase by phase (switch `posephase`, 2026-12-07, removed)

**Result: slower on the console, removed 2026-12-07.** Console run (posephase.json, 4 windows, vsync=0, seed=1): gor_01 P0 (original order) 23.5 / 23.4 ms against P1 (phase order) 23.8 / 23.7 ms; pik_00 P0 29.2 / 29.3 ms against P1 29.4 / 29.3 ms. `posephase=2` (verify) passed, so the phase order was correct but slower. **Lesson: the instruction overhead of phase order plus GX slot capture and replay (about 2 ms per frame in Azahar, 13.5) exceeded the I-cache gain.** The switch, `ppPose` and its helpers, `gx_slot.c`/`gx_slot.h`, the verify mode and `posephase.json` are deleted; the original shape-by-shape pose order is the only path. The text below stays as the record of the design.

Owner goal: "remove all icache stalls if possible by restructuring what is where and when it gets called to keep loops and
hot areas consolidated". Owner rule (2026-12-07): the 14 to 28 KB of the per-pose path is split into chunks that each
stay in the 16 KB L1 until the chunk has run over the whole batch; chunk code, with the helpers it calls, well under 16 KB.
This section is the design (written before the code) and the result. The MAP callback (cb@0018a480, 240 parts) is a
separate task on its own branch (`mapphase`); this section covers the pose path only.

**Lesson from the map result (console 2026-12-07, `mapphase=1`): slower** (gor_01 23.3 to 24.3 ms, pik_00 28.9 to 29.7 ms; verify
clean). The map steps that were batched were small code (0.4 to 2.4 KB) with per-part data, so the extra table writes,
reads, guards and second list walk cost more than the saved I-misses. Rule taken from it for the pose path: **batch a step
only when its code is large and its per-item data is small; no guard compares; no extra list walk per step.** The pose path
fits: its steps are the GX material setters (each 5 to 20 KB of code with callees), a pose has about 12 draws (items) and
the data per item is a few words. The small compute steps of the first sketch (camera matrices, light position, vertex
pointers, 0.3 to 1.1 KB) are NOT separate loops: they run inside the emit step that needs them.

### 13.1 Facts

* Per frame (gor_01, Azahar, 500 frames, switch `posephase=1` counters): 13 poses, 25 items per pose (12 shapes and 12 draws
  on average, one item for a shape's matrices and one per draw), about 160 draws. pik_00 about 13 poses, 27 items.
  With paper poses (, `typeFlags != 0`: Mario, partners, most NPCs of gor_01) the draws also run the
  paper block.
* The GX setters write the game-side `GxState` (`gx`), mark the 32-bit words they wrote (`gx_wm`), bump version counters
  (`gx.version`, `gx_xf_version`, `gx_vtx_version`, `gx_vdesc_ver`) and set dirty classes (`gx_dirty`). They compare their arguments
  with `gx` and return when equal. Nothing reaches the decode thread before the next draw: the draw's state event copies the
  marked words and clears the marks. So the effect of any run of setter calls is exactly: new values of the marked words, counter
  increments, dirty bits. Two things outside this: the memos (`gx_memo`, `npcmemo`) read `gx` regions, and the draw itself
  changes `gx`: it rewrites the vertex description (found by the verify run, section 13.6).
* Code size of the steps (dev ELF, whole bodies of the functions on the path, `build/scr/sz.py` in the task; executed part is
  25 to 50 %): see 13.3.

### 13.2 Order of steps per draw, and which can move

Original order (`renderProc`, per shape then per draw): matrices (concat view, inverse transpose, load pos, load nrm, current
matrix), cull mode; per draw: light, texture, blend and fog, TEV, paper block (paper poses), vertex layout, draw. Everything
but the layout and the draw only calls setters whose effect is the state delta above.

Independence rule: step A of item i may run before step B of item i-1 only if A reads and writes no state that B writes and
no setter of A compares against state that B changes. Region by step (from the memo regions of `gxmemo.h` and the setters):
matrices and cull: `pos_mtx`, `nrm_mtx`, `cur_mtx`, `cull`. Light and blend: channels, ambient, material colour, lights, fog,
konst colour 0. Texture: texture maps, texgens, texture matrices, TLUT 0. TEV: stages, stage counts, swap tables.
Paper: texture maps 0 and 1, texgens, texture matrices, zmode, blend, alpha compare, TEV stages (the same words as texture
and TEV): in a paper pose texture, TEV and paper are one chunk in draw order. The layout (vertex description, formats, arrays)
is written by the layout calls AND by the draw, so it cannot run ahead of the draws: it stays live, in front of its draw.

### 13.3 Chunks

| Chunk | Kind | What runs over the batch | Code of the path, whole bodies (KB) | Data per item |
|---|---|---|---|---|
| W walk | compute | the group tree as `dispProc` walks it: node matrices (`pushGXModelMtx_*`), world positions; one row per shape | 4.3 whole bodies; executed about 2 (walk 0.9, node push 1.2, x 25 to 50 %) | one `PpUnit`: shape pointer, 8 texture-vertex pointers, 3 offsets, the model matrix (48 B): 112 B per shape |
| MTX | emit (captured) | view concat, inverse transpose, load pos, load nrm, current matrix, cull mode (per shape) | 4.8 whole; executed about 2 (matrix loads and cull setters, fast variants) | the unit row (read) |
| LB | emit (captured) | light position, `mapSetMaterialLight`, `mapSetMaterialLastStageBlend`, fog (per draw) | 11.4 whole; executed about 4.5 (`mapSetMaterialLight` 2.1 unlit arm, channel setters, fog, konst colour, memo 2.2) | none beyond the unit row |
| TEX | emit (captured) | `animSetMaterial_Texture` (memo, texture maps, texgens, texture matrices, TLUT) | 11.0 whole; executed about 4.5 (memo 1.9 + 2.2, texture and texgen setters) | none |
| TEV | emit (captured) | `mapSetMaterialTev` and the `GXSetTev*` setters | 20.4 whole (`mapSetMaterialTev` alone 10.9, one switch arm runs); executed about 8 | none |
| MAT (paper poses) | emit (captured) | texture, TEV and the paper block, per draw in order | 31 whole (TEX + TEV + paper block 3.4 + setters); executed about 12, the largest chunk, still under 16 KB | none |
| replay | stitch | restore `gx`, apply the slots of an item in original order | 1.6 (`gx_slot_*`, `ppBatch`) | slot rows |
| LAYOUT + DRAW | live | per item: vertex layout (memo + 13 setter calls), then `nanimDraw` or the `GXBegin` loops (incl. state event) | 15.1 whole (layout 6.4 + draw 8.7: `nanimDraw`, `nobj_draw`, `state_event_i`); executed about 6; the two stay together because the draw writes the vertex description | the draw row |

Each captured chunk is a loop of 12 iterations on average over the draws of a pose (up to PP_B = 24 items per batch), so
its code is fetched once and used 12 times. Every row fits under 16 KB with the shared helpers; the sum of the rows is
the original 14 to 28 KB, the largest single row is TEV (20.4 KB whole, about 8 KB executed).

### 13.4 Keeping the GX stream identical

Capture and replay (`port3ds/game/gx/gx_slot.c`, `include/port3ds/gx_slot.h`, game-agnostic):

1. `gx_slot_begin`: copy `gx` (5 060 B), stash the pending marks, dirty bits and counters, clear marks.
2. Each captured step runs between `gx_slot_open(slot)` and `gx_slot_close()`: the marked words with their new values, the
   counter increments and the dirty bits go to the slot (only the mark words the summary bits name are read).
3. `gx_slot_replay`: put the words any slot wrote back to their values before the batch, put the counters, marks and dirty bits
   back to the pending state.
4. In item order: apply the slots of the item in the original order (words written, marks set, counters added), then the live
   layout and draw. At the draw `gx`, the marks, the counters and the dirty bits equal the original run's, so the state event
   carries the same words in the same order.

The batch holds 24 items (about 12 draws): the arena (4 096 entries, 32 KB) was measured at 299 words for the largest batch
(largest slot 25 words), the data side of a batch is the unit rows (2.7 KB at 24 items), the slot table (256 slots of 28 B)
and the base copy of `gx` (5 KB), all well inside the 32 KB L1 D-cache next to the working set of the chunk.

Not taken (the original order runs, counted as "poses not taken"): a pose with a dispCallback or the Vivian chain, a
recording GX mode (display list, open primitive, gxown, statededup), posecost counters, more than 96 shapes or 224 draws.
In the two Azahar scenes no pose is refused.

### 13.5 Batch overhead (measured in Azahar, where one tick is about one instruction) and estimate for the console

Measured with the Azahar tick census (`gametime=120`, gor_01, seed=1; Azahar counts instructions with a fixed cost, not
cache misses, so a difference there is extra work): the `camDraw` row (all draw callbacks of a frame) is **13 357 us per frame
with posephase=0 and 15 300 to 15 700 us with posephase=1: +2.0 ms (+15 %)**. gameprof sub rows (Azahar, P0 -> P1):
a.layout 501 -> 1065 (this row also takes the slot replay), a.tex 1318 -> 1587, a.mtx 421 -> 839, a.tev 487 -> 627,
a.node 750 -> 891, a.blend 272 -> 300, a.draw 1403 -> 1421. So capture and replay cost about 2 ms of instructions per frame
(about 10 us per draw: slot open and close, the 5 KB base copy per batch, the slot apply, the walk table). Reductions tried:
mark-run copies instead of per-word, apply skipped for slots that changed nothing, light and blend in one slot, no tables for
the matrices: about -0.3 ms in total. **The gameprof I-stall of the pose callbacks was 255 to 497 stall_ibuf per Kcyc (about
3.2 ms of the 9.8 ms); the method can win only if it removes more than 2 ms of that, i.e. 60 % of the I-stall.** That is the
trade the map version lost on the console (+0.9 ms). The honest estimate is -0.5 ms to +1 ms; the console run decides. If
it wins only a little, the first cut is the capture cost: fewer, larger slots (one per chunk and batch), or a capture that
records the setter arguments instead of the resulting words. Other levers named by the map result: large compute steps to
the job workers (`animprejob` already does the pose evaluation).

### 13.6 Verify and identity

* `posephase=2`: a pose runs in phase order with real draws and a sample (hash of the marked GX words, dirty bits and counter
  increments) before each draw; the state goes back; the pose runs in the original order with the same samples; the samples
  and the end state of `gx` (hash of all words) are compared. Finding 1: the layout cannot be a captured step because the draw
  changes the vertex description; it runs live. Finding 2: a singular matrix (a zero-scale node) leaves `MTXInvXpose`'s output
  as it is, so the original loaded stack garbage as the normal matrix; both orders now start from the identity (a change in the
  default path for that case only, invisible). Result (Azahar, dev build, seed=1): gor_01 8 448 poses, pik_00 6 400, a gor_01 walk 12 288: 0 word mismatches, 0 counter mismatches, 0 end-state differences, 0 poses not taken. Battle (gon_02, btlauto): 91 of 3 328 poses differ, always pose 14, sample 0 only (the first draw): the original emits an immediate draw before its first sample, which consumed marks (swap-table words) that the phase order still carries into its first sample; the end state is equal and the battle shots are identical, so this is open and probably a sampling artefact of that pose (not resolved).
* `determ_ab.py --a "seed=1" --b "seed=1 posephase=1"`, shots 185 to 190: gor_01 6/6, pik_00 6/6 byte-identical (final code); battle 6/6 on the previous revision of the slot code.

### 13.7 Console plan and decision rule

Ran 2026-12-07 on the console; P1 lost (see the result at the top of this section). The manifest `posephase.json` and the code are deleted.

## 14. Map draw by phases: compute chunks batched at `mapDisp` (switch `mapphase`, 2026-12-07, removed)

**Result: slower on the console (numbers below), removed 2026-12-07.** Console run (mapphase.json, 4 windows, vsync=0, seed=1): gor_01 off 23.3 / 23.4 ms against on 24.3 / 24.3 ms (core 0: 21.5 against 22.4 ms); pik_00 off 28.9 / 28.7 ms against on 29.7 / 29.7 ms. `mapphase=2` was clean (0 mismatches), so the loss is cost, not a fault. Cause (inferred): the extra passes over memory, the table writes and reads and the guard compares cost more than the I-cache gain of compute chunks of only 0.4 to 2.4 KB. **Lesson: batching small compute steps into separate loops costs more than it saves.** The switch, `portMapPhaseBatch`, the guards, the `mapSetTextureMatrixP` variant and `mapphase.json` are deleted; the text below stays as the record of the design.

Owner goal: the 14 to 28 KB per-part path (section 12) runs as one cycle larger than the 16 KB L1 I-cache. Split it into chunks of at most
8 to 10 KB; run each chunk over all parts of the frame before the next chunk starts.

### 14.1 What `nmap` already batches, and what it does not

`nmap` (`nmapDrawParts`, `docs/archive/PORT_3DS_NATIVE_RENDER.md`) retains per part the baked GX state delta, the class record and the mesh batch. It
changes WHAT a part does (word compare and store instead of the setter walk); it does not change WHEN: one dispDraw callback is one object
(`mapDispMapObj` or `mapDispMapGrp`), the callbacks are in depth order and interleaved with the pose callbacks, and every step of a part runs
inside its callback. The cycle per callback is: group set, `PSMTXConcat`, `PSMTXInvXpose`, load matrices, fog, `nmapObj` lookup, box
cull, then per part texture matrices, blend colour, ctx, light select, apply, class step, mesh batch, after step.

### 14.2 Which steps can move in front of the callbacks, and which cannot

The recorded GX stream is the result of calls on the GX shadow state in order (each setter compares with the shadow state, bumps dirty
bits and versions, and a draw event carries the class ids of the state at that point). A call recorded at another time, or in another
order, or on another shadow state, is a different recording. Therefore:

| Step (row) | Kind | Can it run in a batch before the callbacks? |
|---|---|---|
| `m.groupset`, `m.cullfog` (fog), load matrices (`GXLoadPosMtxImm`...), `m.ctx`, `m.psetup` (blend), `m.n_apply`, `m.n_class`, `m.n_mesh`, `m.n_after`, `m.b_*` | GX calls: read and write the shadow state in order | **No** (emit; the shadow state at the callback is the result of every earlier callback, poses included). Per-part output slots stitched afterwards would hold events built on another shadow state: not byte identical. These stay in the callback. |
| `m.lookup` (`nmapObj`) | pure read of the retained record (a build is a GX scratch bake: not pure) | **Yes**, as `nmapObjPeek` (built records only; an unbuilt or stale record stays with the callback) |
| `m.mtx` compute (`PSMTXConcat(view, world)`, `PSMTXInvXpose`) | pure float function of 24 words | **Yes** (camera `view` and `modelWorldMtx` are final after `camMain` and `mapDisp`'s own matrix pass) |
| `m.cull` (`gx_cull_box_outside`) | pure function of the matrix, the bbox and the projection vector the camera's `GXSetProjection` will store | **Yes** |
| `m.texmtx` compute (`MTXTrans/RotRad/Scale/Concat` of `MapTexXform`) | pure float function of 7 words per sampler | **Yes** (the `GXLoadTexMtxImm` and `GXSetTexCoordGen2` that use it stay) |
| `m.lightsel` (`mapSetLight`) | loads light objects into GX (emit) | No |

So the owner's picture (emit chunks into per-part slots) is not possible byte-identically; the compute half is. The compute half is
what leaves the callback cycle; the callback keeps the emit chain, now free of about 3 KB of math code and the lookup code.

### 14.3 Design and chunk table

`portMapPhaseBatch` runs at the end of `mapDisp`, after the dispEntry list is complete. It walks this call's `DispEntry` records
(`mapDispMapObj/Grp`, `_off` variants; group objects with children and following members as `_mapDispMapGrp` does), gives each object a slot
(entry index + object index) and runs four chunk loops, each over the whole list. The tables are structure-of-arrays (`mph` in `mapdrv.c`):
per slot the batch id, camera, flags, cull bits, `NmObj*`, world matrix copy, `mtx`, `nrm` (48 B each); per part the sampler mask and the
pool base; a pool of `{MapTexXform copy, 12 floats}`.

A callback takes an entry only after a guard (identity by construction: a failed guard runs the game's own code):

| Entry | Guard |
|---|---|
| `mtx`, `nrm` | slot batch id is the current one, camera id equal, `modelWorldMtx` and the camera `view` equal the batch's copies (12 words each, bit compare) |
| cull bits | `GXGetProjectionv` equals the projection vector the batch built (28 B). A depth-bias object (which edits the projection before its cull) fails and computes inline |
| `NmObj*` | built, no rebuild due (`nmapObjPeek`); `nmapObj` returns the same pointer in the same frame (checked by `mapphase=2`) |
| texture matrix | the sampler's `MapTexXform` equals the pool copy (28 B); the identity test stays inline |

Code size of each chunk, reachable functions (arm-none-eabi-objdump + nm -S of the dev ELF, `tools/port3ds/icache_reach.py`, depth 3,
cold paths (realloc, log, crash) not counted; upper bound as every callee counted once):

| Chunk | Loop | Reachable code | Notes |
|---|---|---|---|
| C1 lookup | `mphChunkLookup` | 376 B | `nmapObjPeek` inlined |
| C2 mtx | `mphChunkMtx` | 1 196 B | `mphChunkMtx` 248, `C_MTXConcat` 400, `C_MTXInvXpose` 540 |
| C3 cull | `mphChunkCull` | 1 276 B | `gx_cull_box_outside` inlined (1 260) |
| C4 texmtx | `mphChunkTex` | 2 352 B | loop 736, `mapTexXformMtx` 580, `MTXConcat` 400, `RotRad` 408, Trans/Scale/Copy |
| callback (emit chain) | `_mapDispMapObj` + `nmapDrawParts` | `_mapDispMapObj` 3 840 B + `nmapDrawParts` 4 268 B own code; with callees about 112 KB reachable at depth 3, most of it cold (`mapSetMaterialTev` 10.9 KB is the GX fallback of a part, not the native path) | the hot native path was 14 to 28 KB (section 4.3) |

Each chunk is far below the 8 to 10 KB limit (the largest, C4, is 2.4 KB), so each runs from a warm cache after its first object. They
remove from the callback cycle: `C_MTXConcat` + `C_MTXInvXpose` (940 B), the box test (about 1.2 KB), `mapTexXformMtx` and the MTX
helpers it calls (about 1.2 KB, for non-identity samplers only), `nmapObj` (the part of the 636 B that is hot). About 3 to 3.5 KB of
the callback's footprint, not the 10 KB goal: the rest of the footprint is emit code that has to stay in order.

### 14.4 Switch and verify

`mapphase=0` (default): unchanged (one test of `s_mph` per object). `mapphase=1`: the batch and the guarded use. `mapphase=2`: as 1, and
every used entry is also computed the old way in the callback and compared (matrices, normal matrix, cull outcome, record pointer, texture
matrix); mismatches counted and logged (`[MAPPHASE] mismatch: ...`; the line `[MAPPHASE] frame N: ... guard fail matrix M proj P,
mismatches X` every 120 frames). Debug mode only (`plat_debug()`); the switch is removed after the console test (switch lifecycle).
Mode 2 compares the inputs of the GX calls instead of the recorded words of two runs: the only values that differ between the paths
are these, and the GX calls are the same calls on them; the word-level proof is `determ_ab.py` (shots) below.

### 14.5 Results (Azahar, dev build, seed=1)

- Build: `tools/port3ds/build.sh --dev` (no LTO): rc 0, no warning in the changed files.
- `determ_ab.py --a "seed=1" --b "seed=1 mapphase=1" --scenes gor_01,pik_00` (shots 185..190 after the warp): gor_01 6 of 6 identical,
  pik_00 6 of 6 identical.
- `mapphase=2` (run_azahar, 500 to 700 frames after the warp, seed=1): **mismatches 0** on gor_01, pik_00, usu_00, tik_01, hei_01, jin_00,
  mri_01, gon_01 (about 1 to 160 thousand used entries each). Use: mtx and lookup almost every object; cull 100 % in pik_00 and
  hei_01, 57 % in gor_01 and 53 % in mri_01 (the rest fail the projection guard: depth-bias objects edit the projection before the
  test; counted as `guard fail proj`, they run the inline test); texture matrices used in hei_01 (1 556), mri_01 (6 477), gon_01
  (1 061), none in the others (all samplers identity); matrix guard failures 0.
- Not run: the console (manifest below), a long walk.

### 14.6 Estimate (not measured; Azahar cannot model I-cache)

The batch moves about 0.46 ms (m.mtx: the compute part of it), 0.55 ms (m.cull), 0.43 ms (m.lookup) and part of 0.21 ms (m.texmtx) of
callback time into four warm loops. Each of those rows is mostly I-stall (their cost per call is 2 to 4 times the instruction count).
Estimate: a warm loop costs about 30 to 40 % of the callback row. Gain **0.5 to 0.9 ms of core 0 per frame** on gor_01, plus an
indirect gain from the shorter callback cycle that cannot be separated (the rest of the emit chain loses 3 KB of competing code).
Cost: the batch also computes for objects that the callback later skips (cull outside takes the object after the matrix; the compute
is done anyway) and the guards (24 word compares for the matrix, 7 for the projection, 7 per texture sampler). Next steps if the
console confirms a gain: batch the fog setup arguments (`GXSetFog` computes from camera near/far and map constants each object:
check `m.cullfog` 0.42 ms), and offload C2/C3/C4 to `plat_job_pfor_dyn` workers (they are pure: no GX, heap or OS call; the `mapdispjob`
pattern), which would remove them from core 0 completely. Console manifest: `tools/port3ds/console_session/mapphase.json`.

## 15. pik_00 against gor_01, and the collision rays (entry-level class skip, former switch `hitent`, 2026-12-07, now plain code)

Data: console build #1417 (gpsub), `GPSUB_I.pik_00.GA` (imiss, stall_ibuf) and `GPSUB_D.pik_00.GB` (drmiss, dwmiss), last 120-frame window,
`gameprofsub=6` (sub rows scaled by 6, rows exclusive), seed=1. Frame 34.3 ms in the sub run (the marks cost about 1.2 ms). Mario stands
still. gor_01 rows are the group sums of section 12 (sub run, frame 29.7 ms).

**Why pik_00 is about 4.6 ms heavier than gor_01 (sub-run ms per frame):**

| Group | pik_00 | gor_01 | Difference | Cause |
|---|---|---|---|---|
| Map callbacks (`m.*`, 275 to 296 parts) | 10.6 | 6.2 | +4.4 | per part, not more parts: `m.n_apply` 1.97 ms (7 us per call, 5 500 cycles, imiss 9.9 and drmiss 8.5 per Kcyc) against 0.64 in gor_01 (the part's state delta changes many more words, with a `gx_mark_word` for each); `m.b_prev` 1.24 against 0.60; `m.mtx`, `m.cull`, `m.lookup`, `m.b_chk` 0.6 to 0.7 each |
| Poses (`a.*`, 114 draws, 236 nodes) | 7.8 | 11.4 | -3.6 | fewer poses (gor_01 has 227) |
| Collision rays of Mario and party | about 3.0 | not in the top rows | +3.0 | `marioChkWallAround` 1.86 (2 calls, 931 us each: low imiss 0.7, compute and data bound), `searchFrontWall` 0.51, `marioSearchUnder` 0.31, `marioSearchGround` 0.28, `marioChkOverhead` 0.36, `p.moveFunc` 0.67, `s.coll` 0.65 (shadow ground rays) |
| `mapDisp` + `evtmgr` | 2.5 | about 1.5 | +1 | `mapDisp` 1.27, `evtmgr` 1.24 (low imiss; data) |
| `x.stateev`, `dispDraw` itself, `wait:drawdone` | 1.74, 1.20, 1.57 | 1.7, 1.2 | 0 | same |

Top rows that are not the pose draw (`a.draw` 3.49 ms, `x.stateev` 1.74): `m.n_apply` 1.97, `marioChkWallAround` 1.86, `mapDisp` 1.27,
`m.b_prev` 1.24, `evtmgr` 1.24, `dispDraw` 1.20, `m.b_chk` 0.68, `m.mtx` 0.67, `p.moveFunc` 0.67, `s.coll` 0.65, `m.cull` 0.63. The map rows are
GX-layer state hand-off (a redesign item, not a local fix). The collision rays are plain game logic with a clear waste, and are the row taken here.

**Where a ray's time goes** (`gametime=1`, pik_00): per ray about 11 entries pass the sphere test and about 320 triangles are walked
(`tri`), 4 are tested exactly (`tst`). hitfast (in SP) already rejects a triangle with its box, but each box test is still about 60 to 70
cycles, so a ray is about 22 000 cycles (931 us per call of 32 rays: 29 us a ray). The triangles of an entry far from the segment are walked
one by one although the whole entry is out of reach.

**The class skip (was switch `hitent`; active whenever `hitfast` is on).** `hitSumBuild` (end of `hitCalcVtxPosition`, also for moving entries) sums the boxes of
each entry in two classes, F (floor-like: normal y at least 13/127) and O (the rest): union box and index lists in triangle order, and the
distinct (nx, nz) of the O normals (up to 8). A ray skips a class when hitfast's own per-triangle test would reject every triangle of it:
straight-down/up ray: F skipped when the point is outside the union box in x or z or the height range misses (`hf_miss_ud`; O is never rejected
there); horizontal ray: F skipped when the ray height is outside the union height (`hf_miss_xz`), O skipped when the separating-axis test of the
segment against the union box separates it (each box is inside the union, so each is separated) and the guard (ray not nearly parallel to the
plane) holds for every distinct O normal. Union tests have 0.01 slack. So the skipped triangles are the ones hitfast skips: the answer equals
hitfast's (and hitfast's equals the original, `hitfast=2`). The loops then walk only the remaining class through the index list (same order, so the
first-closest tie rule is kept).

**Result (Azahar, dev build, seed=1, `gx_perf_ab.py`, 2 runs per cell, core-0 busy):** pik_00 20.6 -> 19.7 ms (-0.9), frame 22.2 -> 21.5;
gor_01 15.6 -> 15.4 (-0.2). Azahar does not model the box reads (3 box lines per 4 triangles walked), so the console gain should be larger
(the rows show drmiss 4 to 10 per Kcyc in the ray rows). Entry checks 355 000 in the first 800 frames of pik_00 walking: F class skipped 93 %,
O class skipped 22 %. **Verify:** `hitent=2` (every skipped triangle also through the per-triangle test): differ 0 in 32 768 rays (pik_00,
walking); `hitfast=2 hitent=1` (original against fast): differ 0 in 45 056 rays. **Identity:** `determ_ab.py` hitent 0 against 1, shots 185 to 190:
pik_00, gor_01 and the walk scene (gor_01, Mario walking): 6 of 6 identical each. **Console result (2026-12-07, pikprof):** pik_00 frame 29.3 -> 28.6 / 28.5 ms (core 0 -0.7 ms), pik_00 walking 28.7 -> 27.9 / 28.2 ms,
gor_01 neutral; verify mode (`hitent=2`) PASS on both scenes, no mismatch. The switch won and is now plain code: the class skip is always on in
`hitCheckVecFilter_impl` when `hitfast` is on. The `hitent` switch, its verify mode (`he_verify`) and the `he_*` counters are removed
(`HitSum` and `hitSumBuild` stay, they are the data of the skip). The manifest `pikprof.json` is deleted.

Not changed (next candidates from the table): `m.n_apply` (state delta words with a mark per changed word; a per-class precomputed word list
would need the gxsplit decoder to take whole-delta marks), and the O-class skip rate (22 %: most walls have more than 8 distinct normals or fail the
guard; a per-entry coarse grid of the O triangles would raise it).

## 16. `m.n_apply` and `m.b_prev` on pik_00 (switch `mapapply`, 2026-12-07, REMOVED: neutral on the console)

**Rows.** `m.n_apply` is `gx_ret_apply(p->st)` in `nmapDrawParts` (`src/driver/mapdrv.c`): the part's baked state delta is compared with
`gx` word by word and stored when it differs, one `gx_mark_word` call (indirect, via `ret_mark`) per changed word. `m.b_prev` is the head of
`gx_dlcache_run_lists`: `bat_close` of the previous part's batch, `form_end`, and `bat_is_lists` (reads the part's mesh arrays and the Batch
member table).

**What scales (Azahar log, pik_00, per frame):** 322 applies, about 50 state words each (the delta is 8 bytes per word, about 412 bytes,
13 cache lines), 4.3 words changed per apply (1 390 per frame). So the compare is 50 words of ALU (about 400 cycles) and the marks are a
few hundred cycles. The rest of the 5 500 cycles per call is data misses: a part's `NmPart` record (6 lines), its delta (13 lines), its mesh
arrays and its Batch record and member table are each touched once per frame, 275 parts, far above the 32 KB L1D; they have been evicted
since the last frame (drmiss 8.5 per Kcyc matches). `m.b_prev` reads the same kind of cold records (Batch, members, mesh arrays) after the
close. gor_01 has fewer words changed and a smaller working set, hence 0.64 ms against 1.97.

**Change that was tried (`mapapply=1`):** (1) the marks of one 32-word group collected in a register and written with one `gx_wm` OR; (2) PLD per part
(`gx_ret_prefetch`, `gx_dlcache_prefetch`) of the next parts' NmPart, delta, mesh arrays, Batch record and member table. Azahar: identical shots,
verify mode `=2` 0 differences, core-0 busy neutral (Azahar has no cache).

**Console result (2026-12-07, vsync=0 seed=1, `mapapply.json`): NEUTRAL.** gor_01 frame MA0 23.7 / 23.6 ms against MA1 23.6 / 23.6 ms, core 0 21.8 against
21.9 / 21.8 ms; pik_00 frame MA0 29.4 / 29.4 ms against MA1 29.4 / 29.5 ms.

**Removed (owner rule: a neutral switch is deleted completely).** The switch, `gx_mapapply`, the batched mark path, the verify mode, the counters
and the log line, `gx_ret_prefetch`, `gx_dlcache_prefetch`, the mapdrv.c calls and `mapapply.json` are deleted (branch `marm`). The original path is unchanged.

## 17. `a.draw` on gor_01: the nanim draw event by reference (switch `nanimref`, 2026-12-07, temporary)

**Evidence.** Console gor_01, row `a.draw`: about 2.1 ms per frame of real core-0 time, data bound (62 read misses and 18 write misses per draw), 203 draws per frame. Each nanim draw in `split_draw` (`port3ds/game/gx/gx_nobj.c`) copied the baked mesh's tuples (`ns * 2` bytes) and indices (`nidx * 2` bytes) into the split ring and ran `gx_imm_spans` (`gx_pipe.c`), which scans every tuple for the minimum and maximum index of each indexed slot and copies each vertex-array span into the event. That is most of the about 75 KB of call events per frame. Two things make the copies unneeded: the baked mesh never changes after the bake, and the game's vertex arrays cannot change before the decode (the GameCube GPU also read indexed arrays after the draw call). Precedent: `gxsplitref` (events carry a pointer, a fence on free) and `w_nanim_ref` (the words side already reads a mesh in place for a mesh too large for an event).

**Design.**
- Bake (`gx_nobj_bake.c`, `nobj_bake_mesh`): one pass over the unique tuples fills `NobjMesh.rng[slot]` (`NobjRange`: lowest and highest index value of the slot, whole and low byte for u8 arrays). The span of an attribute is then `lo * stride` to `(hi - lo) * stride + element size`, computed per draw from the range without reading the tuples.
- Draw (`gx_nobj.c`, `split_draw_ref`): the event is 5 words: mesh pointer, format, ident, span hash, check flag (`w_nanim_r`). It calls `gx_split_call_open` as before (the state event with the array bases comes first), so the words side's `array_base` and `array_stride` are those of the draw. `w_nanim_ref` then reads `m->tuples`, `m->idx` and the arrays in place. No `gx_split_span_apply`: the arrays are read where they are.
- Float scratch: `nobj_draw_ex(..., NOBJ_DF_SCRATCH)` (`animdrv.c`, `wp->useFloatScratch != 0`) stays on the copy path (the scratch is rewritten between draws).
- Free: `nobj_free_mesh` calls `nobj_free_hook`, set by `nr_mode` to `gx_split_fence(GXF_RELEASE)`. A rebake frees the old mesh through the same call.
- Refusals: Debug mode off reads 0 (no new work); `gxnofence=1` (the decode may run after the arrays change) and a missing decode thread log once and fall back to 0.
- Mode 2: the game side hashes the spans at the draw (`gx_imm_span_hash`, game view), the words side at the decode (words view); a difference logs `nanimref verify: mismatch ...` (first 8) and counts. Per-window line `nanimref window: ... verify checks N mismatches M` (from `gx_nobj_log`).

**Estimate.** Core 0: no memcpy of about 75 KB per frame, no tuple scan, no array-span copy: about 0.5 to 1.0 ms of the 2.1 ms. Core 2: the decode reads the tuples and arrays in place instead of from the ring (the same bytes, once, from the heap rather than the ring): minus 0.1 to 0.3 ms (the ring read misses go away; the ring writes of core 0 no longer evict lines core 2 reads). Not measured.

**Risks.** (1) A game array rewritten between the draw and the decode (a job writing the pose arrays for a later pose while the event is pending): mode 2 shows it as mismatches; the fallback is the copy path for that source. (2) The words side reads the game's heap on core 2: the lines are cold on core 2's L1 either way. (3) Ring events carry less, so the ring is emptied by the words side faster; ring-full waits can only fall.

**Test.** `tools/port3ds/console_session/nanimref.json` (step `NR_VER`: nanimref=2 on gor_01 and pik_00; step `NR_FPS`: N0, N1, N0b, N1b on both). Decision rule: keep (plain code, the switch and the copy path deleted) if core-0 busy drops 0.3 ms or more on both maps, core-2 busy (gxthread split busy) does not rise, and verify shows 0 mismatches; else remove the switch.
## 18. hitbatch (switch `hitbatch`, 2026-12-07, temporary, Debug mode only)

**Problem.** Mario's wall rays are compute bound (few data misses). Console rows: gor_01 `marioChkWallAround` 0.71 ms + `searchFrontWall`
0.21 ms a frame; pik_00 1.86 + 0.51 ms before the hitent change (section 15, now plain code). `marioChkWallAround` casts 2 passes x 16 short
horizontal rays (2 heights x 8 directions; 2 directions when `kpaGetStageViewType() == 0`); `searchFrontWall` up to 3 x count (2 to 4) rays.
All rays of one call start within a few units of each other and are 5 to 20 units long, yet each ray walks the entry list again and tests
the box of every triangle of every entry its sphere reaches (about 320 triangles a ray after hitfast and the class skip).

**Change.** `hitBatchBegin` (`src/driver/hitdrv.c`) is called before the rays of one pass (`wallBatchBegin`, `sfwBatchBegin` in
`src/mario/mario_hit.c`, with the filter `marioHitCbNow()` that `marioHitCheckVecInl` would choose). It walks the active entries once, in the
same order as `hitCheckVecFilter_impl` (the flat sphere array `s_dc` when valid, else `nextActive`), with one bounding sphere of the union box of
all segments (a reject by it implies the per-ray sphere reject). For each entry that the filter accepts (the filters are pure) it keeps the
triangles whose hitfast box (`HitBox`, grown by `HF_E`) meets the union box (grown by 0.1), in triangle order; the entry's `HitSum` class unions
skip a class or the whole entry first. Scratch: 48 entries, 2048 triangle indices (u16), 32 rays; overflow leaves the batch off for the call
(the per-ray path runs). The rays are registered (position, direction, distance, filter). `hitCheckVecFilter_run` matches a call by those
bytes and runs `hbRay`: the same sphere test per kept entry (`PSVECDistance`), the same per-triangle `hf_miss_xz`, the same `checkTriVec_xz` and
the same `minDist < 0 || minDist > targetDistance` first-closest rule, over the kept triangles in original order. A dropped triangle lies outside
the box of every segment, so the exact test (a hit point on the segment, inside the triangle, float error under 1e-3) cannot accept it; so each
ray returns the entry, distance, point and normal of the full walk. A ray that matches nothing (other distance, other filter, nothing registered) goes the old way.
Rays of `searchFrontWall` that are not cast (a group that breaks early) only widen the union. `hitBatchEnd` after the rays. No new loop besides
this one gather; no divide, double or syscall in the loops (the per-ray setup divide is the one `hitCheckVecFilter_impl` already does).

**Debug off.** `hitBatchMode()` is read once (`plat_switch_int`, default 0); with 0 the mario calls return at once and `s_hb.on` stays FALSE
(one load per ray in `hitCheckVecFilter_run`).

**Verify (`hitbatch=2`).** On every registered ray the original path (`hitCheckVecFilter_impl(.., 0)`) runs on the query and `hbRay` on a copy;
hit flag, entry, distance, point and normal are compared bitwise; the original's answer is used. Logs `hitbatch verify: mismatch ray N (orig
batch)` (first 8) and `[HITBATCH] verify: rays, mismatch, overflow` every 16384 rays.

**Evidence.** Compile checks only (dev and release builds). No Azahar or console run yet: manifest `tools/port3ds/console_session/hitbatch.json`
(HB_VER verify standing and walking, HB_FPS off/on twice, HB_WALK off/on twice with the pikprof walking padscript; dev CIA
`build/3ds/game-dev/ttyd.cia`, after_warp 120, 4 windows, seed=1, vsync=0). Owner-gated.

**Estimate.** The gather costs one pass over about 320 triangle boxes (6 compares each) in place of 16 passes; per ray the kept list is a few
dozen triangles. Expected core-0 change: gor_01 -0.4 to -0.6 ms, pik_00 -0.8 to -1.0 ms (marioChkWallAround + searchFrontWall).

**Decision rule.** Keep (plain code, remove the switch and `hitBatchMode`/mode 2 verify) if core-0 busy drops 0.3 ms or more on pik_00 and does not
rise on gor_01, with 0 mismatches; else remove the switch, `hitBatchBegin`, `hbRay`, `hbFind`, `wallBatchBegin`, `sfwBatchBegin` and the manifest.
## 19. nanimmat

Switch `nanimmat` (Debug mode only, default 0, TEMPORARY; 2026-12-07, branch `nanimmat`). Code: src/driver/animdrv.c `nanimMatDraw`,
`nanimMatSetters`, `nanimMatEnv` (renderProc's draw loop calls `nanimMatDraw` after `GPL(GPS_A_SETUP)`), src/driver/mapdrv.c
`mapNanimMatEnv`, `mapNanimMatTevPure`, port3ds/game/gx/gx_ret.c "Slots" (`gx_ret_slot_run`, `slot_miss`, `slot_bake`, `slot_verify`,
`slot_log`), port3ds/game/gx/gx_memo.c `gx_memo_swap`. Manifest: tools/port3ds/console_session/nanimmat.json. Not run (compile only).

**Evidence.** Console gor_01 2026-12-07 (sub rows corrected): a.tex 1.2, a.light 0.8, a.tev 0.4, a.layout 0.4, a.blend 0.35, a.paper 0.1
ms per frame, about 3.3 ms for 203 shape draws (about 16 us per draw). pik_00 shows 300 to 440 I-stall cycles per Kcyc on these rows: the
four setters are large switch-heavy functions (mapSetMaterialTev alone is about 2 900 instructions, plus the GX setter bodies) and do not
stay in the 16 KB I-cache between draws. The npcmemo texture memo copies the cold TEXHeader and CLUTHeader into its key at every draw and
searches 4 ways linearly; it skips 51 of 197 calls. The map path (nmap) already replaces its setters with a baked delta applied by
`gx_ret_apply` at about 2.5 us per part.

**Design.** One path per draw (no second pass). Per (NanimFile, draw index) one `GxRetSlot` (`NanimFile.mslot`, made with the file's mesh
table, freed with it: animPoseFileRelease, or a new file in the slot) that points at a stored entry: the key and a `GxRetState` delta of
the four material steps (light, texture, blend with fog, TEV). At a draw, `nanimMatDraw` builds the key (7 + 6 per texture words, no
divide, no double, no syscall) and `gx_ret_slot_run` compares it with the slot's key:
- hit: `gx_ret_apply` (the nmap apply: compare-and-store per delta word, marks, one version bump and the delta's dirty bits when a word
  changed);
- miss: the four steps baked as nmap bakes a part (`slot_bake`: the two scratch runs on pattern states A and B, `gxrd_build`, a byte
  written with two different results refuses the bake; npcmemo held off with `gx_memo_swap(0)` so the memo neither compares against nor
  snapshots the scratch states), the entry stored in the pool and the delta applied. The bake leaves the state as before (restored,
  version forward), so applying the delta is the setters' result;
- 2 (verify): the delta applied, the state and all marks/dirty/versions saved and restored, the original calls run on the real state (their
  result stays), compared: GxState bytes except `version`; dirty bits the calls set that the delta does not set; a version, vertex, XF or
  vertex-description bump the calls made and the delta did not; a word that changed and the delta did not mark (gxsplit). Logged as
  `nanimmat verify: mismatch item <file<<16|draw>: ...` (16 at most); the `nanimmat frame N:` line (gxthreadstats=N) gives per-frame
  stored/hit/baked, the fallback counts by reason, churn-off and fail-off counts, pool use and resets and the window's verify totals.

Memory: a fixed pool (`nanimmatkb`, default 256 KB, one malloc at the first draw). Bump allocation; when an entry does not fit the pool is
emptied whole and an epoch makes every slot's entry stale (they bake again on their next draw). A slot points at its newest entry; a
changed key leaves the old one unused until the pool is emptied.

Gameprof: with nanimmat=1 the key and the apply are counted in `a.tex`; `a.light`, `a.blend`, `a.tev` read 0 for stored draws. A
fallback draw's key work is counted in its `a.light`.

**Key fields and why each is needed** (everything the four steps read in the cases taken):
| word | read by | why |
|---|---|---|
| `materialFlag` | blend (colour/alpha, no-blend bits), TEV (stage set, no-colour-stage, special flags) | pose field, changes at run time (highlight, alpha flags) |
| `materialColor` | blend (`MAPOBJ_FLAG_COLOR_ALPHA` scale) | pose colour, fades |
| `materialColor2` | blend (`.r` is the material alpha) | pose colour 2 |
| `materialLightFlag` | light (unlit branch: NO_VTX_COLOR selects the channel sources and material colour) | pose field |
| `drawMode << 8 + texCount` | TEV (stage combine), texture (loop count) | file data; kept so a reused slot can never take another draw's delta |
| texture palette pointer | texture (TEXGet: descriptor, TEXHeader, CLUTHeader, image and palette pointers) | the file's texture data; the header words npcmemo copied are file data under this pointer, constant while the NanimFile lives (the texture file is freed only when its last animation file is released, which frees the NanimFile) |
| environment id | blend, fog, light | `mapNanimMatEnv` words, looked up once per renderProc call in a 4-entry table (ids never reused): map entries[0] blend/blend2/colour flags and colours (blend), the CAMERA_3D test, the map fog flag, type, start, end, colour and the camera near/far (fog; zero when the fog function does not run), the character ambient light's colour and presence (light, unlit) |
| per texture: `texBindIdx` | texture (binding = entry bindId + texBindIdx, so the texture id, type and wrap) | texture animation (eyes, mouths) |
| per texture: `transS transT scaleS scaleT rotate` | texture (texture matrix and its texgen) | texture animation (scroll, scale, rotate) |

File data that is not keyed (constant per NanimFile): the draw's `texDataIds`, the pose data's `texData` (bindId, wrapFlags), `texBinds`
and `texBindCount`, the TEX descriptors. The modeling matrix is read only by lit channels and the special TEV flags, which fall back.

**Fallbacks** (the original calls, counted per reason in the `nanimmat frame` line):
- `paper`: type flags (paper poses, the texture change after the setters) or the texture overlay flag. Paper-turn poses (`PERA`, 173 of 219
  draws on gor_01 in the npaper count) are not a fallback: the flag changes only the modeling matrix, which the keyed cases do not read.
- `data`: pose data other than the base data (the NanimFile is the base file's).
- `tex`: more than 2 textures (as npcmemo) or a binding out of range (the original prints its error).
- `lit`: a lit channel: paper, paper-craft or paper-no-ambient light flags, or the character flag while character lights exist
  (`lightCheckCharaLight`): the light objects, their positions, the camera matrix and `g_modeling_mtx` are inputs (mapSetMaterialLight
  ~5328).
- `tev`: `mapNanimMatTevPure` false: the shadow, projected texture, highlight, charge-shine and TEV-callback flags (matrices, shadows,
  `retraceCount`, callbacks) or draw modes 8 and 9 with a texture (retrace colour, the queen scroll's static state).
- `file`: no NanimFile or slot table (out of memory).
- slot's own: `off` (the draw's own key words changed 4 times in a row: animated textures, colour fades; the draw then takes the
  original calls for 240 draws and is tried again; or a bake refused twice: for the file's life), `recording` (a display list is
  recorded), `refused` (this bake refused). The environment id is a "soft" key word: a map fade or fog change makes every draw miss and
  bake again while it lasts, but does not count toward the churn (else one fade would turn every draw off).
Shares: not measured yet (no emulator run in this change). Read them from the `nanimmat frame` line of NM_VER (gor_01, pik_00, battle).
Expected: most of the 203 gor_01 draws stored; `lit` decides the rest on maps with character lights (`lightCheckCharaLight` is true for
any enabled character light, the ambient one too, so such a map sends every character-flag pose to `lit`).

**Risks.**
- The delta's dirty bits are the union of what the setters can set (the bake's union), so a hit that changes any word marks more dirty
  classes than the setters would have; the back end then compares more state at the draw (on the words side under gxsplit=1). Correct
  (superset), but it moves some cost. The verify checks only that no needed bit is missing.
- Key completeness rests on the reading of the four functions above; verify (NM_VER) is the proof. A missing input shows as a mismatch.
- A texture file reloaded at the same address with other content while the animation file stays loaded would keep a stale delta; the
  release order (texture freed with its last animation file) rules this out today.
- A miss costs a bake (two runs on 2 x GxState scratch copies plus the delta build over the whole GxState) and a batch flush; churning
  draws stop after 4 key changes (240 draws on the original calls, then tried again). During a map fade every draw bakes once per
  frame (the environment id changes): slower than the original calls for those frames.

**Estimate.** The four covered rows are 2.75 ms on gor_01 (a.tex 1.2 + a.light 0.8 + a.tev 0.4 + a.blend 0.35). A stored draw costs the
key (about 20 word loads from the pose and anim entries) plus one `gx_ret_apply` (about 2.5 us per part on the map path, shared code that
the map loop keeps warm). At 70 to 90 % coverage: saved 1.9 to 2.5 ms, cost 0.4 to 0.5 ms, net **-1.2 to -2.0 ms** core-0 busy on
gor_01; pik_00 similar per draw. Decision rule (NM_FPS): keep if core-0 busy drops 0.5 ms or more on gor_01 and pik_00 with 0 verify
mismatches (NM_VER); else remove the switch and the slot code.

## 20. mapjob (switch `mapjob`, 2026-12-07, temporary, Debug mode only)

**Problem.** Console gor_01 (2026-12-07): the map callbacks cost about 5.1 ms a frame on core 0; of that `m.mtx` 0.4, `m.cull` 0.47, `m.lookup` 0.36,
`m.cullfog` 0.32, `m.groupset` 0.49, `m.texmtx` 0.18 ms. Core 1 is idle (3.96 s of 4 s free). Section 14 (`mapphase`) ran the pure steps as
separate loops on core 0 and lost 0.9 ms; it proposed to move them off core 0. This is that.

**Change** (`src/driver/mapdrv.c`, block "mapjob", re-uses the verified compute split of `mapphase`: matrix, normal matrix, box test, texture matrices).
`portMapJobDispatch` (end of `mapDisp`, where the dispEntry list is complete) joins the previous job, snapshots the camera views and
projections (`mphProj`, as `GXSetProjection` stores them) and `port_wide_scale()`, lists the objects of the frame's map entries (`mphAdd`), and
makes ONE `plat_job_submit(mphJob)` per frame. `mphJob` walks the list once; per object it copies the model matrix to a local, computes
`PSMTXConcat(view, world)`, `PSMTXInvXpose` (not for display-list objects), `gx_cull_box_outside` (bbox copied to locals), and for each part the
non-identity `MapTexXform` (copied to a local) through `mapTexXformMtx` into a pool; then one release store of `done = i + 1`. No GX, heap, OS or
log call and no divide or double in the loop. Table capacity comes from the previous frame's high-water marks (`mphGrowTex`); an overflow leaves
that object's texture matrices to the callback.
Core 0 side: `mphFind` (in `_mapDispMapObj`) takes an object's entry only when `sidx < done` (acquire load; otherwise it computes inline and counts
`not ready`, it never stalls on the worker) and the model matrix and camera view equal the job's copies bit for bit; `mphOutside` also compares the
projection vector (a depth-bias object edits it); `mapSetTextureMatrixP` compares the transform with the pool copy. A failed guard runs the game's own
code, so the GX calls and their arguments are the same bits in the same order. `portMapJobQuiesce` (joins the job, ends the batch) runs where
`mapdispjob` quiesces (`mapUnLoad`, two other free/move sites) so no worker reads freed objects. `nmapObj` (m.lookup) stays in the callback: it
reads state that builds in earlier callbacks change; with `mapphase` it needed the same guard, and its row is mostly checks.

**Worker.** Core 2 is full (gxback busy 15.8 to 16.5 ms of 16.7 on gor_01), so the job runs on worker 1 (core 1): `plat_job_submit_w1` (`port3ds/plat/job.c`) is a ring job with `Slot.aff = 1`; each worker walks the ring and takes only its own slots, a joiner still steals any. It needs `jobw1=1` (the manifest sets it); without worker 1 it is `plat_job_submit`. Sub-switch `mapjobcore=2` runs it on worker 0 (core 2) as before. If the worker has not started the job, the join on core 0 runs it there (the old +0.9 ms case, visible as `not ready`).

**Verify (`mapjob=2`).** Every used entry is also computed the old way in the callback and compared bitwise: matrix, normal matrix, cull outcome,
texture matrix. Logs `mapjob verify: mismatch <what> at slot N` (first 20) and `[MAPJOB] frame N: ... mismatches X` every 120 frames.

**Evidence.** Compile checks only (dev with `-DTTYD_DISC_ART=ON`, release). No Azahar, no console. Manifest
`tools/port3ds/console_session/mapjob.json` (MJ_VER: mapjob=2 on gor_01, pik_00; MJ_FPS: J0/J1/J0b/J1b on both; dev CIA, after_warp 120, 4 windows,
seed=1, vsync=0). Owner-gated.

**Estimate.** Core 0 loses the compute of `m.mtx` (0.40), `m.cull` (0.47), `m.texmtx` (0.18) except the guards and copies (a 48 B copy and 12 word
compares per object, 7 words for the projection): about 0.5 to 0.9 ms. Risk: worker 0 on core 2 may start late (priority 0x30, wake-up latency) and
the early callbacks then run inline.

**Decision rule.** Keep (plain code, remove the switch and mode 2 verify) if core-0 busy drops 0.4 ms or more on both gor_01 and pik_00, frame time
does not rise and verify shows 0 mismatches; else remove the switch, `portMapJobDispatch`, `mphJob`, the guards and the manifest.
