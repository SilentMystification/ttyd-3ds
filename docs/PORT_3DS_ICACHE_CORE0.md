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
* **D, CMake option `TTYD_DRAW_OPT`** (empty = unchanged; `O3`, `O2` or `Os`): sets the optimisation level of `port3ds/game/gx/*.c`, `animdrv.c`,
  `mapdrv.c` and `npcdrv.c` (`-DTTYD_DRAW_OPT=O2` on the `build.sh` line). Temporary A/B: the console decides (tools/port3ds/console_session/icache1.json).

## 11. Implementation of options B and A (2026-12-04, branch of this task)

### 11.1 Option B: function ordering, CMake option `TTYD_HOT_ORDER` (default OFF)

* **Mechanism.** Every game object is built with `-ffunction-sections` (the decomp, the port and MusyX; `port3ds/CMakeLists.txt`), and the link already
  uses `--gc-sections`. `-DTTYD_HOT_ORDER=ON` adds `-Wl,--section-ordering-file=tools/port3ds/hot_order.txt` (ld 2.46 of the pinned container; verified).
  The file is a `SECTIONS` fragment (not a plain name list): `.text : { ... *(.text.NAME .text.NAME.*) ... }`. ld puts these input sections at the **start**
  of the output section, in file order. The stock `3dsx.ld` `.text` starts with `KEEP(*(.crt0))` and the 3dsx entry is its first word, so the fragment
  repeats `KEEP(*(.crt0))` and `KEEP(*(.init))` first; without them the hot code would sit before the entry point and the game would not start.
  Names that do not exist are ignored; `.text.unlikely.*` (the cold parts GCC splits off) and `.text.startup.*` do not match and stay in the cold area.
* **The list.** `tools/port3ds/hot_order.py gen` (input: the ELF of a dev build, where every function is a symbol; objdump and nm come from PATH or the build
  container). Roots in frame order: `camDraw`, `dispDraw`, `mapDispMapObj`, `mapDispMapGrp`, `npcDisp`, `marioDisp`, `partyDisp`, `mobjDisp`, `shadowDisp`.
  The static call tree (the `icache_reach.py` parser, depth <= 6) is walked depth first in call-site order, each function once at its first visit; a function
  is listed when it is a core-0 function of `docs/PORT_3DS_HOTPATHS.md` (every table row of section 2), a function named in section 4.3 above, or within two
  call levels of a root (the setter entry points). Functions the tree did not reach but the hot-path table names follow. Logging, statistics, assert, libc
  leaf and crash functions are skipped. Result for the dev build of this branch: 60 functions from the tree (90 152 B) and 5 from the hot-path table
  (7 716 B), 65 lines, **97 868 B contiguous at 0x1000ac**. `hot_order.py check --elf ELF` prints how many listed names the ELF has and how much of the
  span is listed code (100.0% in both builds below).
* **LTO (release) build.** Checked on the release build (`tools/port3ds/build.sh . -DTTYD_HOT_ORDER=ON`): the ltrans objects keep `-ffunction-sections`,
  so the sections are named `.text.NAME` (or `.text.NAME.isra.0`, `.constprop.0`, `.lto_priv.N`; the second pattern of each line catches them). 58 of the 64
  names of the first list were found, 89 symbols, **188 904 B contiguous** (final build with the split: 178 504 B, 89 symbols; release `.text` 5 179 596 -> 5 176 484 B with the split), 100% listed code in the span (the release `GX*` setters are 4.2 times larger,
  section 1). **Limit:** a function that LTO inlines has no section and drops out (`dispDraw` and `camDraw` themselves, `lightGetCharaAmbient`, `gx_dlcache_run_lists` ...; 58 of 65 names found in the final release build); a function that LTO clones appears several times. The list is made from the dev (non-LTO) names, so
  it is a good, not an exact, description of the release build. For an exact list run `hot_order.py gen --elf build/3ds/game/ttyd.elf` on the release ELF
  (the same code reads any ELF; its tree is then the post-LTO tree). The list is not checked by the build: a stale name costs nothing, a missing one only
  loses some of the effect.
* **Cache lines.** Functions are 4-byte aligned in ARM state, so the order packs the set densely; the set (98 KB dev, 189 KB release) is far above 16 KB,
  so the gain model is the removal of conflict misses between hot functions and cold neighbours (section 3), not a fit. Whether it pays is a console
  question (`icache1.json`, CIA `hotorder`).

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
| base against `ho` (split + `TTYD_HOT_ORDER=ON`) | 6 of 6 byte-identical | 6 of 6 byte-identical |

The shots are not blank (gor_01: 91.5% of the pixels off the commonest colour, about 33 700 colours; pik_00: 72.9%, about 20 600 colours). The ordering alone
(`ho` against `cold`) follows from the two rows. The dev build and the release build both link with the option ON (section 11.1).

### 11.4 Console

`tools/port3ds/console_session/icache1.json`: CIAs `hotcold` (split only, `-DTTYD_HOT_ORDER=OFF`) and `hotorder` (split + ordering, `-DTTYD_HOT_ORDER=ON`), steps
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
