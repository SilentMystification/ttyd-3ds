# Core split: core-0 work under the frame budget (design, 2026-12-01)

Design document. No production code. Sources: docs/PORT_3DS_60FPS_PATH.md (clean sections "LTO ablation bounds",
"Azahar LTO, best config", "Game logic census", "Map cost under nmap", "NPC setter census", "Mario and partner hot
spots"), docs/archive/PORT_3DS_GAMEPAR.md, docs/archive/PORT_3DS_GX_NATIVE.md (option B), docs/archive/PORT_3DS_NATIVE_RENDER.md,
docs/archive/PORT_3DS_MULTICORE.md (section A: the R2 record path as built and measured), docs/PORT_3DS_SWITCHES.md, the code
(`src/main.c`, `src/driver/camdrv.c`, `src/driver/dispdrv.c`, the draw callbacks, `port3ds/game/gx/gx_rec.c`,
`port3ds/plat/gpu.c`, `port3ds/game/gx/gx_vsh.c`, `port3ds/plat/job.c`). No new measurement was made: every missing
number is marked "est." with its basis, and step S1 below measures the one that decides the most.

All ms are Azahar ms (LTO build, clean: `gxthreadstats=60` only) unless marked "console". Azahar has no cache model
and does not model core speeds; the console decides every switch.

## 0. Hardware and budget

- New 3DS: 4 ARM11 MPCore at 804 MHz, 2 MB L2. Core 0 and core 2: the application's, whole. Core 1: the system's
  services; the application gets up to 80 % through `APT_SetAppCpuTimeLimit` (`port3ds/plat/boot.c`, switch
  `cpulimit`, default 80), and every share taken slows GSP flushes, file access and DSP (Star3D: 57.3 ms hub frame at
  0 %, 74.0 ms at 80 %). Core 3: the system's, not available (PORT_3DS_MULTICORE.md "Budget"). So: two full cores plus
  light, latency-tolerant work on core 1.
- Today on core 2: the render thread (0x2E; with `gxsubmit` it only submits), job worker 0 (0x30; texasync,
  animprejob, batches). Core 1: vblank (0x20), disc I/O, audio, log writer, sdio, job worker 1 with `jobw1=1`.
- Game frame = one top vblank, 16.72 ms. Console speed against Azahar: game thread est. 1.0-1.3x slower
  (60FPS_PATH section 1, finding 3). So the per-core budget in Azahar units is about 12.8 ms (ratio 1.3) to 16 ms
  (ratio 1.0, 0.7 ms margin). This doc uses 12 ms as the caller's target and shows where 16 ms would already pass.

## 1. Where core 0 spends the frame (best config B)

B = `gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1 nmapfast=1 npcmemo=1 hitfast=1 gxsubmit=1`.

| Scene | busy B | draw callbacks (`cball` bound, N) | map | npc | shadows | other callbacks | logic + glue (callbacks off) |
|---|---|---|---|---|---|---|---|
| gor_01 | 30.5 | 26.0 | 9.4 | 8.1 | 4.3 | 4.2 | 6.4 |
| pik_00 | 31.4 | 24.1 | 14.0 | 1.8 | 1.9 | 6.4 (mobj 3.0) | 7.7 |
| battle | 13.0 | 11.0 | 5.1 | - | 1.0 | 4.9 (units 3.4) | 2.4 |
| walking gor_01 | 32.6 | est. 26 | | | | | est. 6.6 + rays |

(Owner columns are the N ablation bounds; B is 1-2 ms below N, mostly in map and rays.)

**The arithmetic that frames every option.** Two application cores at 12 ms each hold 24 ms. B needs 30.5 / 31.4 /
32.6 ms in the field scenes, before any hand-off cost. **No split of today's work reaches 12 ms on both cores in the
field.** A split must be paired with cuts of about 7-10 ms of total work (field scenes), or the console must show a
ratio near 1.0 (then 2 x 16 ms = 32 ms, just enough with perfect balance). Battle (13.0) passes with any split.

**The main loop order matters.** `src/main.c`: `DEMOBeforeRender(); marioStDisp(); marioStMain(); DEMODoneRender();`.
`marioStDisp` -> `camDraw` draws the display list that the previous `marioStMain` built (`dispEntry` calls are in the
`*Main` functions; `camDraw` ends with `dispReInit`). So frame N draws the state of logic N-1, then runs logic N; the
GameCube's GPU executes the FIFO while the CPU runs logic N, and the frame's draw sync (`__NoHangDoneRender` after
`marioStMain`) waits for it. **Work done "beside logic N" is not a frame late**: it is where the GameCube's GPU did it.

## 2. What the draw callbacks read and write

Read set: the callbacks read game memory directly, not through a snapshot. Write set (game state written during
`camDraw`, read later by logic):

| Owner | Callback(s) | Reads (game state) | Writes game state | GX readbacks |
|---|---|---|---|---|
| map | `mapDispMapObj`, `mapDispMapGrp` (+ `_off`) | map objects: world matrices (`mapReCalcMatrix` in `mapDisp`, logic), flags, material and mesh data (map file, static), light objects (`mapSetLight`), fog, scroll and retrace-colour state (`NM_DYN_FLAGS` parts) | none found except draw-private statics (TEV mode 9 queen scroll static) | none |
| npc | `npcDisp`, `npcDisp_xlu`, `npcDisp_blur`, `npcDisp_offscreen*` (`src/driver/npcdrv.c` 385-570) | NpcEntry (position, rotation, scale, history, colour, flags), camera (`mtx_setup` billboard, Luigi flip), pose | **`animPoseMain`** (pose time, frame, loop count, outputs; read by `animPoseGetLoopTimes`, `animPoseGetPeraEnd`, event scripts), `animPoseSetAnim` (Luigi swap), `animPoseSetMaterialEvtColor/FlagOn`, offscreen bbox via `offscreenAddBoundingBox` | `sysWaitDrawSync` + `GXReadBoundingBox` (offscreen variants) |
| mario | `marioDisp`, `marioDispBlur` (`src/mario/mario.c` 2490) | MarioWork, pose | `animPoseSetLocalTimeRate` (shallow water) | none |
| party | `partyDisp` (`src/party.c` 3490) | PartyEntry, pose | as mario (pose setters) | none |
| mobj | `mobjDisp`, `mobjDispXLU`, `mobjDisp_OffscreenXLU` (`src/driver/mobjdrv.c` 378-458) | entry position/rotation/scale, paper texture | `animSetPaperTex*` (driver globals, reset after), offscreen bbox | bbox (offscreen) |
| shadows | `shadowDisp` (`src/driver/shadowdrv.c` 958) | shadow entries, camera, collision | **shadow placement**: `entry->mtx`, `SHADOW_FLAG_PLACED` (one down ray each, `hitCheckVecFilter`), `ShadowConfig` pos/up/target (follow mode), proj/depth shadow work | `sysWaitDrawSync` (offscreen paths) |
| camera | `camDraw` itself (`src/driver/camdrv.c` 365) | cameras | `camEvalNearFar` writes `camera->near/far`, projection; `dispReInit`, `currentCamNo`, `currentWorkPtr` | none |
| window, msg, fade, effects, battle units | `statusWinDisp`, msgdrv, fadedrv, `eff_*`, `btlUnitPartsDisp` | their work areas | `animPoseMain` in msgdrv (2258), fadedrv (890-1056), many `eff_*` disp functions; battle units evaluate in `btlDispMain` (logic) | `GXPeekARGB` (`eff_splash`, `eff_funemizu`), bbox (`win_log`, `sac_scissor`, `seq_e3`) |

Consequences:
1. Any option that runs callback *game code* off core 0 beside logic N must hoist every write above to core 0 in
   draw order, and give the moved code a snapshot of everything it reads that logic N changes. The read set is open
   (every callback reads its owner's work area, the camera, poses, effect work). There is no small snapshot.
2. The GX call stream itself is that snapshot: GX calls take values (matrices, colours, vertices through the pipe)
   or pointers the GameCube game must keep stable until its draw sync (lists, arrays, textures), because the GC GPU
   reads them late too. R2 proved this in Azahar (PORT_3DS_MULTICORE.md, "late-read audit": determ every pixel
   identical, gw_diff 160/160) with one exception: `animdrv`'s shared skinning scratch is rewritten within the frame,
   so indexed `GXBegin` spans need a copy (Goombella's pose differed without it).
3. Readbacks are rare: in every R2-measured scene the only fence was the frame's own draw sync (1.00 per frame; 0
   readback, release and full fences).

## 3. Options

"Removed" = core-0 ms that leave core 0 (Azahar, from the ablation bounds). Latency is relative to today (and to the
GameCube).

### (a) Draw callbacks on core 2 beside logic N, with a snapshot

`camDraw` (all callbacks, their game code and GX) on core 2 while core 0 runs `marioStMain` N. State writers of
section 2 hoisted to a core-0 pre-pass in draw order; double-buffered `pDispWork`/`pSortWork` (logic N fills the next
list while core 2 draws this one).

| Item | Value |
|---|---|
| Core 0 removed | gor_01 about -22, pik_00 -21, battle -9 (draw bound minus hoisted pose evaluation and shadow placement, est. 2-4 ms); core 0 left est. 8.5 / 10.5 / 4 |
| Core 2 load | est. 22-24 / 20-22 / 9-10: **over 16.7 in both field scenes**: 30 fps unless core-2 work also drops by 6-8 ms |
| Latency | +0 (draw N already precedes logic N) |
| Identity risk | Very high. The read set is open; the write set includes pose time and loop counts that event scripts read, shadow placement, offscreen boxes from GX readbacks, camera near/far. Any missed read or write changes game state. |
| Memory | snapshot of everything the callbacks read: unbounded (pose outputs alone: battle 1.4 MB per frame under the old path) |
| Complexity | very high; every owner and every effect needs a split |
| Reuses | animprejob's settle-on-access (poses only), dispEntry double buffer (new) |
| Verdict | **Reject.** Keep its safe part: early pose evaluation on a worker with settle and verify (`animprejob`, built). |

### (b) Split per owner in the same frame (map on core 2, the rest on core 0), join before present

Map callbacks write no game state (section 2), so they could run on core 2 while core 0 runs the other callbacks.
But the GX layer is one state machine (`gx`, dirty bits, versions, `gx_rec_fast`, dlcache, batches, vsh route, frame
list writer are globals), and map entries interleave with npc and mobj entries in `dispSort` order (opaque near to
far, translucent far to near). Two writers need two GX contexts, a full-state prologue per segment switch and a
stitched frame list in sort order.

| Item | Value |
|---|---|
| Core 0 removed | join before `marioStMain`: gor_01 -9.4 (core 0 21.1), pik_00 -10.1 (map 14.0 > other draws 10.1: core 0 waits 3.9; 21.3), battle -5.1 (7.9). Join before present (map inputs snapshotted so map overlaps logic N too): pik_00 17.4 |
| Core 2 load | 9.4 / 14.0 / 5.1 |
| Latency | +0 |
| Identity risk | game state low (map writes none); picture medium-high (segment prologues, GX state continuity across stitched segments, `GXGet*` after a map entry on core 0) |
| Memory | second GX context (tens of KB), segment table, map-matrix snapshot (about 300 x 48 B) |
| Complexity | very high: a context pointer or TLS through the whole GX layer |
| Reuses | nmap deltas (a map part's state effect is known), gxone class ids, gxcall/chunks for the stitch |
| Verdict | **Reject.** Less gain than (e) for more risk; the core-0 floor (other draws + logic) stays at 17-21 ms. |

### (c) The existing R2 record path (`gxthread=2`, with or without `gxpipeline=1`)

Game thread records every GX call by value into a 4 MB ring; a translator on core 2 replays the calls through the
same GX functions; fences at the draw sync, `GXDrawDone`, bbox, `GXPeekARGB`, `GXInit`, memory release, full ring.

| Item | Value |
|---|---|
| Core 0 removed | C3 measured (2026-11-27/28, old D layout): core 0 22.5 / 28.1 / 15.6 with translator 13.2 / 15.5 / 13.4 and render 7.4 / 7.5 / 3.8; frame 33.5 (30 fps). Per-call record + replay cost 0.4 us each way (25 K calls per frame): recording alone 11.1 ms in gor_01 (gxnull: setters 5.5, list record 4.5, list entry 1.1) |
| Core 2 load | 93 % of core 2 in gor_01 (translator + render) |
| Latency | +1 frame with `gxpipeline=1`; +0 without |
| Identity risk | proven in Azahar (determ every pixel, gw_diff 160/160, map_sweep verify 0 mismatches) |
| Memory | 4 MB ring (+ array snapshots, 1.4 MB per frame in a battle) |
| Complexity | built, but **incompatible with every native path**: `gxone`/`gxchunk`/`gximmfl`/`nmap`/`nanim`/`nspr`/`gxown` all force `gxthread=0`, and `npcmemo`/`nmapfast`/`gxsubmit` sit on them. R2 cannot run B. |
| Why it hung | Two candidates, both fixable. (1) Allocator race: `plat_gpu_stream_alloc`, `plat_gpu_stream_free` and `stream_reap` (`port3ds/plat/gpu.c` 857-1053) change `s_stream_pending`/`s_stream_npending` with no lock, and `gx_vsh.c`'s segment pool (`seg_alloc`, `seg_trim`, "same thread as seg_alloc") assumes one thread; under gxthread=2 they are reached from the translator and from the game thread (fences, the split's direct part, `excl` regions), so a block can be freed twice or freed while a record still reads it: a GPU fault. Fix: one owner thread for the back end (assert it) or a `LightLock` around the allocator and the pool (rare calls, negligible cost). (2) The vertex-stride pitfall: all 5 console hang dumps, D included, had a stride different from the attribute sum; `vstride` (default on since 2026-12-01) fixes it. So the hang is not evidence that threaded command building hangs the PICA. |
| Verdict | **Delete R2** (owner question 1). Even with both fixes it cannot run the native layout, and its per-call record keeps core 0 above 12 ms. Keep its lessons and its fence points (section 4). |

### (d) Game-logic parallelism (PORT_3DS_GAMEPAR.md)

| Item | Value |
|---|---|
| Core 0 removed | upper bound = logic + glue 6.4 / 7.7 / 2.4 (all of it). Measured so far: `mapnameidx` -0.25 to -0.4; `mapdispjob` about 0 net. Not measured: `sortjob`, `mapmtxjob`, `animprejob`. Est. -0.5 to -3 ms in the field (animprejob is the largest: npc pose evaluation inside `npcDisp`; est. 1-2 ms in gor_01 = callback ticks 8.9 minus setter gaps 7.2) |
| Core 2 load | the same ms, on job worker 0 (or worker 1 on core 1 for batches) |
| Latency | +0 |
| Identity risk | low-medium; every step has a `=2` verify (mapdispjob, sortjob, mapmtxjob, animprejob) |
| Memory | small (backups per pose, outcome tables) |
| Complexity | built; needs the measurement runs of GAMEPAR "Measurement runs" on layout B |
| Verdict | **Do it, after (e)**: it is the core-0 tail. Alone it cannot reach 12 ms (the draw is 24 ms). |

### (e) Recommended: "gxsplit": GX state on core 0, GX words on core 2 (GX_NATIVE option B, built on B)

The cut is inside the GX layer, below all game code:
- **Core 0 keeps all game code in the GameCube order** (logic, every callback, `dispSort`) and the **GX state
  machine**: setters (`gxfifo` bodies: compare, store into `GxState`, dirty bit), getters, the state effect of display
  lists (applied as a cached net delta per list: gx_lobj game side, the `gxsdlx` idea), nmap's part deltas
  (`gx_ret_apply`), npcmemo's skips. `GxState` on core 0 is exact at every call, so getters and npcmemo need no
  shadow and no fence.
- At each **draw boundary** (where `build_one`/`ensure_state` runs today) core 0 writes one event into a ring: the
  raw `GxState` bytes of the dirty classes, then the draw: list address/size (read late on core 2, legal per the
  late-read audit), immediate pipe words (copied), an nmap part reference plus its per-frame rows, a nanim shape
  reference plus the **raw gathered unique vertices** (the copy is the snapshot of the shared skinning scratch;
  conversion stays on core 2), copies, clears, `GXCopyDisp`.
- **Core 2 (one thread, "gxback", priority 0x2F)** owns everything that makes words: class interning (`build_one`
  tables), `oh_state_one`, uniform rows, `gx_vsh` route and hysteresis, immediate conversion, chunk store and
  `plat_gpu_chunk_draw`, nmap's mesh path (`gx_ret_draw_mesh` after the delta), `nobj_draw`, texture tier lookups and
  uploads, the frame list, and `plat_gpu_frame_end`/gxsubmit at the `GXCopyDisp` event.
- **Fences** at R2's points (`GXReadDrawSync` incl. the frame's own in `__NoHangDoneRender`, `GXDrawDone`,
  `GXReadBoundingBox`, `GXPeekARGB`, `GXInit`, a memory release reported while events are pending, a full ring). The
  frame fence is where the GameCube waits for its GPU, so core 2 runs beside the rest of `camDraw` and all of
  `marioStMain`.

| Item | Value |
|---|---|
| Core 0 removed | est. gor_01 -12 to -15 (core 0 left 15-19), pik_00 -12 to -15 (16-19), battle -5 to -6 (7-8), walking 17-21. Basis: map words = 71 % of the map owner (mapcost: mesh path 5.05 + GX-part draws about 1.3 of 9.8 ms; per-object matrices, texmtx, deltas stay); other owners about 50 % (setters and game code stay; boundary, route, conversion, packets go); cross-check: R2-era core 0 minus its record cost = 11.4 / 11.9 ms of game code. Event writing costs core 0 est. +1 to +2 |
| Core 2 load | est. 14-16 / 14-16 / 7-8, plus ring decode est. +1; render thread and job worker 0 share core 2 |
| Latency | +0 (non-pipelined: words of frame N finish by frame N's draw sync, as on the GameCube). Optional pipelined mode: +1 frame, then core 2 gets a whole frame (owner question 2) |
| Identity risk | Game state: identical by construction (no game code moves or reorders; every readback fences as the GameCube waits for its GPU). Picture: the same back-end code on the same inputs in the same order; gates are the register-file compare (`pica_model`, as gxchunk=2) and determ shots. Known hazard: late reads of memory the game rewrites within the frame (the skinning scratch) - covered by the nanim gather copy and R2's span snapshot for other indexed `GXBegin` draws |
| Memory | event ring est. 256-512 KB (QTM row 5 of GX_NATIVE 4b, heap fallback) instead of R2's 4 MB; snapshot bytes per frame est. 30-60 KB field (unique vertices only), measure battle |
| Complexity | high, but the back end is reused unchanged; new code is the event writer/reader, the list-delta cache on core 0, the thread and fences |
| Reuses | the whole K/B back end (gxone, gxchunk, gximmfl, nmap mesh path, nanim draw, nspr, gxsubmit), R2's fence points and late-read audit, gx_lobj's game-side table, nmap's delta model, `pica_model`/gxchunk=2 verify, `plat_event`, the ring hand-off pattern of `gx_rec.c` (sequentially consistent indices, signal only a sleeping thread) |

**Why (e) and not (a) or (b):** it moves only port code (what the GameCube's GPU and command processor did), so game
state cannot change; it gives both cores one owner each for every mutable structure (no context split); and it turns
the remaining work into two independent streams: game work on core 0 (shrunk by gamepar) and word work on core 2
(shrunk by the native back-end steps of GX_NATIVE and NATIVE_RENDER).

### Summary

| Option | Core 0 left (gor_01 / pik_00 / battle) | Core 2 | Latency | Game-state risk | Picture risk | Complexity | Verdict |
|---|---|---|---|---|---|---|---|
| today B | 30.5 / 31.4 / 13.0 | render + jobs | 0 | - | - | - | - |
| (a) callbacks on core 2 | 8.5 / 10.5 / 4 | 22-24 (over) | 0 | very high | medium | very high | reject |
| (b) map owner on core 2 | 21.1 / 17.4-21.3 / 7.9 | 9.4 / 14.0 / 5.1 | 0 | low | medium-high | very high | reject |
| (c) R2 as built | (old layout) 22.5 / 28.1 / 15.6 | 20.6 / 23.0 / 17.2 | 0 or +1 | proven | proven | cannot run B | delete |
| (d) gamepar | -0.5 to -3 | same ms | 0 | low-medium | none | built | after (e) |
| (e) gxsplit | 15-19 / 16-19 / 7-8 | 14-16 / 14-16 / 7-8 | 0 | none by construction | low (gated) | high | **build** |
| (e) + (d) + core-2 cuts | **12-16 / 13-16 / 6-7** | **10-13 / 10-13 / 6-7** | 0 | | | | target |

## 4. Recommended path

Order: measure the movable share (S1), clear R2 (S2), build gxsplit inline first so the boundary is proven without
threads (S3-S5), then the thread (S6), then the two tails (S7, S8). Every step: one Sonnet agent, its own branch from
`port3ds`, `docs/AGENT_RULES.md`, one switch per A/B recorded in `docs/PORT_3DS_SWITCHES.md`.

Common checks (named in the steps):
- **DET**: `tools/port3ds/determ_ab.py --a "<B>" --b "<B> <switch>" --scenes gor_01,pik_00,battle,usu_00` (shots
  780-785, byte-identical); `--stride` prologue scene once.
- **GW**: `gw_diff.py` 1600-frame gor_01 padscript (PORT_3DS_TEST_INFRA.md), all records equal.
- **PERF**: LTO build (`tools/port3ds/build.sh --no-cia`), `gx_perf_ab.py --repeat 2 --from 841 --to 960` with
  `gxthreadstats=60` **only** (no `gametime`, `mapcost`, `gxown`, `c3dcensus`), scenes gor_01, pik_00, battle, walk.
- **ABL**: `ablate=` bounds on the same build (60FPS_PATH "LTO ablation bounds" method).
- **GC**: `python3 configure.py --version G8ME01 && ninja` 100 % after any `src/` change.
- Azahar at most 1 instance per agent; Azahar decides nothing about speed.

| Step | Work | Files, functions | Switch | Checks | Expected |
|---|---|---|---|---|---|
| S1 | **Measure the movable share** (the missing number). New `ablate` names (Debug tool, no lifecycle): `gxwords` = the words side returns early while the state side runs (skip in `build_one`/`ensure_state` callers after the dirty bits are read and cleared, `gx_draw_imm_fl` after the pipe is read, `gx_ret_draw_mesh` after `gx_ret_apply`, `nobj_draw` after the vertex reads, `bat_close` chunk draw); `poseeval` = `animPoseMain` inside the `camDraw` window only. Plus a Debug counter line (`gxsplitcnt=1`): draw boundaries, dirty-class bytes, list calls, immediate pipe bytes, nanim unique vertices per frame. | `port3ds/game/ablate.c`, `port3ds/include/port3ds/gamepar.h`, `gx_draw.c`, `gx_pipe.c`, `gx_ret.c`, `gx_nobj.c`, `gx_dlcache.c`, `src/driver/animdrv.c` (`TARGET_PORT`) | `ablate=gxwords`, `ablate=poseeval`, `gxsplitcnt=1` | PERF of B against B+each ablation; counters in a separate run; GC | gxwords delta = core-0 ms gxsplit removes (est. 12-15 field); ring size from the counters. **Stop and re-plan if gxwords < 8 ms in gor_01.** |
| S2 | **Delete R2** (after owner question 1): batch R2 of the switch ledger (`gxthread`, `gxpipeline`, `gxthreadsplit*`, `gxthreaddedup`, `gxthreadrel`, `gxthreadkb`, `gxrecfuse*`, `gxreclgroup`, `gxnull`, `gxphase`): the ring, translator thread, `gx_game` shadow, REC record paths in the setters, `consume`, dedup, fuse, list groups, the 4 MB `gx ring` placement. **Keep** the fence call sites as a no-op API `gx_fence(GxFenceWhy)` (today `gx_rec_fence` in `gx_misc.c` 158/173/208 and the memstable hook) and the `gxthread %d frame` stats line name. | gx_rec.c, gx_internal.h, gx_state.c, gx_pipe.c, gx_dlcache.c, gx_misc.c, gx_perf.c, gx_own.c, gx_ret.c, gx_draw.c, memplace, hw_baseline.py (C3 hazard configs), runbook | removes 12 switches | R2 batch gate (dev + release build, DET of the default config against the build before: byte-identical, `map_sweep --area tik`); PERF N and B before/after (setters lose the record path: L1-I) | 4 MB heap back; est. -0.5 to -1.5 ms core 0 from setter text |
| S3 | **Back-end ownership audit and asserts** (no behaviour change). Table in this doc: every function of the words side and every call into it from outside a draw (memstable hooks -> `gx_tex_mem_event` and dlcache invalidation, map unload frees, `GXBeginDisplayList` encoding, `GXCopyTex` target creation, `plat_gpu_shot`, vramtex promotion, texasync completion). Debug `gxowner=1`: words-side entry points record their thread at first call and log once on another thread. `LightLock` around `s_stream_pending` (`stream_reap`, `plat_gpu_stream_alloc/free`) as insurance. | gpu.c, gx_vsh.c, gx_tex.c, gx_dlcache.c, vramtex.c, new `port3ds/game/gx/gx_owner.h` | `gxowner=1` (Debug) | DET B vs B (lock only); `gxowner=1` runs in gor_01, pik_00, battle, `map_sweep --area tik`: 0 foreign-thread lines | the list of what S5/S6 must route through events or fences |
| S4 | **Event ring, inline** (no thread): `gxsplit=2` = core 0 writes events and consumes each one at once through the words side. Format: header word (kind, length), dirty-class payloads (TEV, TEX, PIX, CHAN/TG, VTX, XF rows, CLIP), draw payloads for: shader list draws and batches, immediate draws (pipe words), clears, copies, `GXCopyDisp`. The words side reads only events (never `gx`). | new `port3ds/game/gx/gx_split.c`, `port3ds/include/port3ds/gx_split.h`; hooks in `gx_draw.c` (`build_one` call sites), `gx_pipe.c` (`GXEnd`), `gx_misc.c` (copies, `GXCopyDisp`) | `gxsplit` (0 off, 2 inline) | DET B vs B+`gxsplit=2`; `gxchunk=2` + `gximmfl=2` with `gxsplit=2`: differ 0; GW; GC n/a | proves the boundary; core 0 + about 1-2 ms (event cost, measured here) |
| S5 | **Lists and native renderers through events.** (a) Display lists: core 0 applies a cached net state delta per list (gx_lobj game-side table keyed by address/size/trust generation; decode on miss on core 0; refused lists = primitives inside: geometry event only); geometry by address. (b) nmap: `gx_ret_apply` on core 0, part id + rows to core 2. (c) nanim: raw unique-vertex gather (pos, nrm) on core 0 into the event, conversion on core 2. (d) other indexed `GXBegin` draws: R2's span snapshot (copy each indexed attribute span at `GXEnd`). nspr stays at the GX layer (runs on the words side). | `gx_dlcache.c`, `gx_lobj.h`, `gx_ret.c`, `gx_nobj.c`, `gx_pipe.c`, `gx_split.c` | same `gxsplit=2` | DET; `nmap=2`, `nanim=2`, `nspr=2` with `gxsplit=2`: 0 differ; GW; `map_sweep --area tik` | full B frame through events, still single-threaded |
| S6 | **The gxback thread on core 2**: `gxsplit=1`. Thread at 0x2F (render 0x2E stays above, job worker 0 0x30 below). Hand-off as `gx_rec.c` did: published write index, sleeping flag, `plat_event` only for a sleeping thread, `jobspin` spin. Fences at the S2 `gx_fence` points. Ring placement `gx split ring` in `plat/memplace.c` (heap default). Stats: append ` \| split busy %lu wait %lu events %lu kb %lu` to the END of the `gxthread %d frame` line (keep `gx_perf_ab.py` `LINE` matching) and parse it in `gx_perf_ab.py`/`hw_baseline.py`. Add hw_baseline config `SP` = B + `gxsplit=1`. | `gx_split.c`, `gx_misc.c`, `plat/memplace.c`, `gx_rec.c` (stats line), `tools/port3ds/gx_perf_ab.py`, `tools/port3ds/hw_baseline.py` | `gxsplit=1` | DET (4 scenes + prologue), GW, `stereo_ab.py`, `gxowner=1` 0 lines, `gxsplit=3` (thread + R2-style late-read verify: list hash at write and at read, write reports after the event) 0 mismatches; PERF: core 0 busy and split busy | core 0 est. 15-19 field; core 2 split busy est. 14-16 |
| S7 | **Core-0 tail.** Re-run the game census on the split build (`gametime=1`, separate from PERF), then in order of size: `animprejob` (built; GAMEPAR measurement runs on B+gxsplit; `animprewin=1` in battle), `sortjob`, `mapmtxjob`, call-site memos for the setter runs left (npcmemo pattern for mario/party/mobj), `hitfast` follow-ups. One agent per item. | per GAMEPAR steps | existing switches | each item's `=2` verify 0 mismatches, DET, PERF | -1 to -4 ms core 0 (est.) |
| S8 | **Core-2 tail.** Rank the words side with a gxback profile (Debug tick laps on the gxback thread, like `mapcost`), then the GX_NATIVE remainder by size: nmap per-part prebuilt words (class ids from nmap1b, no `ensure_state`; CALL mode `gxcall` after the console `cb_call` probe), lit GX-path map parts native (pik_00 3.6 ms), `gxrows`, `gxtexkey`, immediate conversion. | gx_ret.c, gx_dlcache.c, gpu.c, gx_draw.c | per GX_NATIVE | `pica_model` compares 0 differ, DET, PERF (split busy) | -3 to -6 ms core 2 (est.) |

Not in the path: (a), (b), fixing R2, a second GX context.

## 5. Console: what to measure first, and what is safe to build before

Measure first (one session; the next-session manifest already holds most of it):
1. **Console/Azahar ratio per map** (60FPS_PATH item 0.5): `hw_baseline.py --scenes gor_01,pik_00,battle,aaa_00
   --configs D,B` with the `work`, `wait`, `gpu` columns. It sets the per-core target: 12 Azahar ms at ratio 1.3,
   about 16 at 1.0. If B's console core 0 is already under 16.7 in a scene, gxsplit is not needed there.
2. **GPU time per map** (`gpu` column, item 0.2/0.3). If G is over about 15 ms, the CPU split does not give 60 fps;
   items 3, 6, 7 of 60FPS_PATH come first.
3. **Core-to-core hand-off on the console**: `gamecnt=120 jobprobe=1` (wake round trip core 0 -> core 2, and core 1
   with `jobw1=1`): decides spin against sleep in S6.
4. **`g1` (gpucore=1) against D**: the cost of the render thread on core 1, for when core 2 is full.
5. Do not run C3 (`gxthread=2`) again: hazard config, and R2 is proposed for deletion.

Safe to build before the console (Azahar proves identity; nothing is kept as default without the console): S1, S2
(after the owner's answer), S3, S4, S5, S6. S7 and S8 can start too, but their ranking should use the console
profile of S6 (`SP` against B).

The console decides: gxsplit on or off (`SP` against B: core 0 work, split busy, frames shown per 60 vblanks), and
pipelined or not (only if split busy exceeds the frame on the console).

## 6. Owner questions

1. **Delete R2 (the `gxthread` record path, 12 switches, 4 MB ring)?** Recommendation: yes, now. It cannot run with
   any native path (B needs `gxthread=0`); its per-call record keeps core 0 over the budget even when fixed; its hang
   has two fixable causes (the unlocked stream allocator, the stride pitfall now fixed by `vstride`), so the hang is
   not a reason to fear threading. The fence points and the late-read audit are kept as the base of gxsplit.
2. **If the console shows core 2 over one frame with gxsplit, accept one frame more latency (words of frame N built
   during frame N+1, as `gxpipeline=1` did)?** Game state is unchanged; the picture appears one vblank later.
   Recommendation: build without it; ask again only with console numbers.
3. **Console session for section 5 items 1-4** (most are in docs/CONSOLE_SESSION_NEXT.md already)? They set the
   per-core target that every estimate here depends on.

## 7. S3 audit (2026-12-01, branch `cs_s3`): who writes GPU-read memory

Method: code read of every function in `port3ds/plat/gpu.c`, `port3ds/game/gx/*.c` and `plat/job.c` that writes a command
word or memory the PICA reads (frame list, record, vertex/index streams, texture memory, uniform and state blocks), plus
`gxowner=1` runs (below). Thread names as the log shows them: **game** = core 0 (main loop, all game code, today also the
whole GX layer and the frame-list writer under B), **render** = `render_thread` (core 2, 0x2E: C3D replay, with `gxsubmit`
only submit), **job** = `plat/job.c` workers (core 2 / core 1 with `jobw1`), **translator** = `gx_rec.c` R2 thread (only
`gxthread=1..3`, to be deleted in S2), **audio2** = the audio thread (it frees game memory, so it reports to memstable).
Owner under gxsplit: **G** = game thread (core 0, GX state side), **B** = gxback (core 2, words side; inline on the game
thread until S6), **R** = render thread, **any** = made safe for every thread (lock or queue).

### Table

| Function / global | Writes | Threads that call it today (B, gxthread=0) | Owner under gxsplit | Safety today and what S4-S6 must do |
|---|---|---|---|---|
| `plat_gpu_set_state*`, `plat_gpu_draw`, `plat_gpu_vsh_const(_d)`, `plat_gpu_vsh_light`, `plat_gpu_vsh_draw/drawp/drawl`, `plat_gpu_imm_begin/end`, `plat_gpu_vsh_idx_reserve`, `plat_gpu_alloc_vertices` (the `s_rec`/frame-list writer, `s_last_*`, `s_ndirty`) | record words, frame list, vertex/index arena | game only | B | single writer by construction; not sampled by `gxowner` (per-draw: 25 K calls a frame, a check costs 0.1 ms); `plat_gpu_clear`, `copy_tex`, `frame_end` (same writer, once per pass) carry the check and stand for it |
| `plat_gpu_frame_end`, `plat_gpu_clear`, `plat_gpu_copy_tex`, `plat_gpu_sync`, `s_presents`, `s_frame_counter` | CMD_FRAME_END, clears/copies, `submit()` | game only | B (the `GXCopyDisp` event) | `plat_gpu_present_count` is read by the stream pool on any thread (aligned u32 load: fine) |
| `plat_gpu_one_block`, `plat_gpu_one_reset`, `plat_gpu_set_state_one` (class stores `s_one_*`) | per-class PICA word blocks | game only | B | single owner; `gxowner` site `plat_gpu_one_block` |
| `plat_gpu_chunk_build/draw`, chunk store (`s_ck*`) | batch chunk words, copied into the frame list | game only | B | single owner; site `plat_gpu_chunk_build` |
| `plat_gpu_stream_alloc`, `plat_gpu_stream_free`, `stream_reap`, `s_stream_pending`, `s_stream_npending` | linear stream blocks, the free queue | game (via gx_vsh seg_alloc, gx_dlcache s_ix) | any | **race fixed here: `s_stream_lock` (LightLock)**; `stream_reap` skips the lock while nothing is held (the usual case: nothing calls `plat_gpu_stream_free` today) |
| `plat_gpu_stream_free_now`, `plat_gpu_stream_commit` (`s_dirty`) | block release, cache-clean ranges | game only | B | `s_dirty` is per-record writer state (B); `free_now` is reached only under the pool lock (seg_trim) or from the game-thread-only `imm_trim` |
| `gx_vsh.c` segment pool: `s_seg`, `s_pending`, `s_phead`, `s_npending`, `seg_alloc/release`, `pending_reap`, `seg_trim`, `imm_trim`, `s_used_b/req_b/trimmed` | pool bookkeeping, segment memory the GPU reads | `seg_alloc`: game (stream place, from dlcache install); `gx_vsh_stream_free`: game (dlcache eviction `free_blob`); `pending_reap`/`seg_trim`/`imm_trim`: game (`gx_vsh_frame`) | any (stream place and eviction on G or B, frame trim on B) | **race fixed here: `s_pool_lock` (PlatLock = LightLock)** around every mutation; order pool lock then stream lock; `gx_vsh_stream_base` and the `s_seg[x].base` reads of a live stream need no lock (a segment is trimmed only when empty) |
| `gx_vsh_stream_prep/fill` (`dlcj_run`) | the job's private staging blocks (`DlcHalf.base`) | **job** (dlcjob=1) | J (private buffers) | no shared state: joined and installed by `dlcj_frame` on the game thread; `gx_vsh_stream_place` copies/places on game |
| `gx_vsh_gimm_alloc`, `gx_vsh_gimm_translated`, `s_gimm` | R2 immediate chunks | game + translator (gxthread only) | deleted with R2 (S2) | atomics today; goes away |
| `gx_vsh_imm_*` (`s_imm`, `s_imm_out`, `s_imm_cur`) | immediate vertex chunks | game only | B | single owner |
| `gx_draw.c`: `build_one`, `ensure_state`, `gx_draw_imm_shader`, `gx_draw_batch_end`, `gx_draw_frame_begin`, `gx_vsh_route` state, class tables (`gx_cls_*`) | state classes, route, calls into `plat_gpu_*` | game only | B (words) / G (dirty bits, getters) | the S4 boundary; sites `gx_draw_frame_begin`, `gx_draw_batch_end` |
| `gx_dlcache.c`: `free_blob`, entry table, `s_ix` (batch index pool), `dlcj_frame/install/forget` | blobs, streams, batch index pool, job records | game; jobs read their own records | G (table, deltas) / B (stream place and free) | `free_blob` is the eviction that calls `gx_vsh_stream_free`; sites `dlcache free_blob`, `dlcj_frame` |
| `gx_tex.c`: bind/upload (`plat_gpu_tex_create*`, `s_tex_lock`), `gx_tex_frame_end`, copy registry (`copy_apply`) | texture memory, copy targets | game; **audio2** (via `gx_tex_mem_event` -> memstable report) | B (registry), report side **any** | `gx_tex_mem_event` is already thread-safe: `gx_rec_quiesce` lets only the game (or translator) thread apply, any other thread queues under `s_qlock` and the game thread drains. Under gxsplit `gx_rec_quiesce` must name B. Site `gx_tex_mem_event (copy_apply)` is on the direct branch only |
| `pre_decode`, `pre_runner`, `s_pre*` (texasync) | private decode/tile buffers, staging block (`plat_gpu_stage_alloc`, `s_dt_lock`) | **job** and game (a bind that finds the entry not started decodes on game; CAS on `PreTex.state` picks one) | J (private), result consumed by B at the bind | no GPU-visible write on the job except the staging block, which `plat_gpu_stage_*` guards with `s_dt_lock`; `plat_gpu_tex_create_xfer` (the GPU-visible part) runs on the binder |
| `plat_gpu_tex_create*`, `tex_free`, `plat_gpu_tex_reclaim`, `s_tex` | texture memory | game; render thread frees pending (`pending_free`) | any | `s_tex_lock` already guards them; vramtex hooks (`__wrap_C3D_*`) take `vramtex s_lock` on whichever thread calls C3D |
| `render_thread` C3D replay, `C3D_FrameBegin/End`, vramtex promotion | PICA command buffers | render only | R | reads records that B finished; no shared mutation except the lock-guarded tables above |
| `plat_gpu_shot`, `plat_gpu_peek_argb` | EFB readback | game | B (fence) | fences as in section 4 |

Not found: any path where the render thread or a job calls a record writer, `build_one`, a class store or the segment
pool. Threads that do touch GPU-read memory without being the owner: only the **job** workers (their own staging blocks)
and **audio2** (a memory report, queued).

### Debug check `gxowner=1` (default 0; Debug mode only)

`PLAT_OWNER("site")` (`port3ds/include/plat/owner.h`, `plat/owner.c`) at the top of a site records the thread of its first
call (thread-local-storage address, no system call) and logs `gxowner: <site> owner thread <name>`; a call from another
thread logs `gxowner: VIOLATION <site>: owner thread A, called from B` once per site. Off: one load and one branch per
call. Thread names come from `plat_thread_register`. Sites (coarse on purpose; per-draw functions stay unchecked): the
`plat_gpu_*` sites named in the table, `gx_vsh seg_alloc`, `gx_vsh_stream_free`, `gx_vsh_frame`, `gx_draw_frame_begin`,
`gx_draw_batch_end`, `dlcache free_blob`, `dlcj_frame`, `gx_tex_frame_end`, `gx_tex_mem_event (copy_apply)`.
The mid-run finding: with the check placed at the top of `gx_tex_mem_event`, **audio2** appeared as a foreign thread (it
reports freed memory); the check moved to the direct branch because the queue branch is the designed hand-off.

### Locks (cheap, bounded)

- `s_stream_lock` (`gpu.c`) guards `s_stream_pending`/`s_stream_npending`; `stream_reap` returns before the lock when
  nothing is held. The full-queue path syncs with the lock held (no entry can arrive that the sync did not cover).
- `s_pool_lock` (`gx_vsh.c`, `PlatLock` in `plat/thread.h`, a `LightLock`: no system call uncontended) guards the segment
  pool and `s_pending`. Held for microseconds; `gx_vsh_stream_free` holds it across `plat_gpu_sync` only in its
  full-queue path (the render thread never takes it). Order: pool lock, then stream lock.
- Not covered: `linearMemAlign`/`linearFree` themselves (libctru's allocator; the texture creators call it under
  `s_tex_lock`, the stream allocator under `s_stream_lock`/`s_pool_lock`, so two different locks can run it at once).
  Check libctru before gxsplit moves allocation to a second thread.

### Results (Azahar, dev build, config B = gxone gxchunk gximmfl nmap nanim nspr gxfifo nmapfast npcmemo hitfast gxsubmit)

- `gxowner=1`, gor_01 and pik_00, 1000 frames each: 14 sites logged, owner **game** for all, **0 foreign-thread lines**.
- determ base against branch (B), shots 780-785: gor_01 6 of 6 identical, pik_00 6 of 6 identical.
- LTO non-retail build, `gx_perf_ab --repeat 2 --to 960`, gor_01, B: core-0 busy base 30.3 ms, branch 30.3 ms (lock and
  owner-check cost below the 0.1 ms resolution; limit 0.2 ms).

## S1 result (2026-12-01): how much core-0 time the GX words side holds

Branch `cs_s1`. LTO build 947 (`tools/port3ds/build.sh --no-cia`, commit of the S1 code plus tooling), Debug mode, mono,
`gxthreadstats=60` only, `gx_perf_ab.py --repeat 2 --from 841 --to 960` (windows ending 842-961, lowest busy of 2 runs).
Config B = `gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1 nmapfast=1 npcmemo=1 hitfast=1 gxsubmit=1`.
Scenes: gor_01, pik_00, battle (`gon_02 battle=1 btlauto=perfect`), walk (gor_01, `padscript=wait*790` then `cr*50,cl*50` x4;
new scene `walk` in `gx_perf_ab.py`). Noise is about 0.3 ms.

**New Debug tools** (default off; one load and branch per site when off; no lifecycle, Debug-mode tools):
- `ablate=gxwords`: the words side returns early. At every draw boundary the dirty bits are read and cleared but nothing is
  built: `ensure_state` (no `build_dirty`), `vsh_state` (no uniform rows), `gx_ret_classes` and `gx_ret_ctx` (no class
  interning or install), immediate draws (`gx_draw_imm_fl`, `gx_draw_imm_route`) and `gx_draw_indexed_fl` (nanim) return
  `GXI_NONE` (no route, plan, conversion or frame-list emission), `gx_draw_vsh` and `gx_draw_vertices` skip the draw, and a
  batch's `bat_close` records no draws and builds no chunk. **Still running** in the ablated run (so the bound is
  conservative): the GX setters and state machine, display-list lookup and batch open/validation (`bat_open`,
  `gx_vsh_batch_route`, `gx_vsh_route` bookkeeping for list draws), nmap deltas, npcmemo, `GXCopyDisp`/frame end and
  the GPU submit (the frame list is empty). **Not counted** in the ablated run: the event writing core 0 would add.
- `ablate=poseeval`: `animPoseMain` returns at once between `camDraw`'s start and its `portAnimPreEnd` (`src/driver/animdrv.c`,
  `TARGET_PORT` only).
- `gxsplitcnt=1`: a `gxsplitcnt` line pair and 7 class lines every `gxthreadstats` window (`gx_draw.c`).
  Class bytes are estimates from the GX state in force (used TEV stages, valid maps, lights, texgens).

**Core-0 busy, ms per frame (Azahar):**

| Scene | B | B + gxwords | **gxwords delta** | B + poseeval | poseeval delta | B + both | both delta |
|---|---|---|---|---|---|---|---|
| gor_01 | 30.5 | 18.6 | **11.9** | 22.8 | 7.7 | 14.2 | 16.3 |
| pik_00 | 31.5 | 19.4 | **12.1** | 29.7 | 1.8 | 18.4 | 13.1 |
| battle | 13.1 | 7.6 | **5.5** | 13.0 | 0.1 | 7.6 | 5.5 |
| walk (gor_01) | 32.7 | 19.3 | **13.4** | 24.5 | 8.2 | 14.8 | 17.9 |

(`poseeval` is not additive with `gxwords`: with the words gone, pose evaluation inside camDraw is the larger rest in
gor_01 and walk; in pik_00 other game code stays. Its 7.7 / 8.2 ms in the field is the pose evaluation `animprejob`
already moves to job worker 0 on a hit; `animprejob` on B is not measured here.)

**Counters** (`gxsplitcnt=1`, B, dev build 948, per frame, windows ending 961):

| Scene | draw boundaries (list / batch open / imm / nanim) | `ensure_state` with a dirty class | class installs (nmap) | list calls | imm prims, verts, pipe KB | nanim draws, unique verts, KB | dirty-class events, est. KB | est. ring KB per frame |
|---|---|---|---|---|---|---|---|---|
| gor_01 | 745 (237 / 243 / 219 / 46) | 294 of 745 | 229 | 5035 | 863, 14492, 14.2 | 46, 624, 9.3 | 1532, 138.5 | 170 |
| pik_00 | 608 (93 / 358 / 87 / 70) | 173 of 608 | 313 | 5891 | 335, 6012, 5.9 | 70, 4176, 56.4 | 1688, 154.1 | 224 |
| battle | 329 (48 / 130 / 45 / 70, 36 vertices) | 109 of 329 | 126 | 2572 | 181, 3987, 3.9 | 70, 604, 9.4 | 655, 67.9 | 85 |
| walk | 780 (239 / 235 / 238 / 61, 5 vertices) | 326 of 786 | 221 | 5039 | 942, 16044, 15.7 | 61, 2329, 32.0 | 1593, 143.9 | 199 |

Class split, gor_01 (KB per frame): CLIP 54.7 (483 events), TEV 22.9, TEX 21.4, PIX 21.2, CHAN 17.7, SCI 0.4, TEXROW 0.2.
CLIP is the largest because the matrix class goes out at nearly every boundary: a compact matrix delta would cut it.

**Ring size.** Estimated 85 KB (battle) to 224 KB (pik_00) per frame, with the dirty classes sent whole. The planned
256-512 KB ring holds one frame with margin; a pipelined mode would need two frames (under 0.5 MB).

**Checks.** determ, base `port3ds` (4f97e69e) dev build against this branch dev build, ablate off, gor_01, config B,
shots 780-785: 6 of 6 identical (36k colours). GameCube build `configure.py --version G8ME01`, `ninja`: 100 %.
The ablated pictures are empty by design (the frame list holds no draws); batch counts in the ablated runs equal the
unablated ones (gor_01 243 batches, 4782 lists per frame), so the batch path stays the same in both.

**Decision.** Rule: re-plan if gxwords is under 8 ms in gor_01. It is 11.9 ms, 13.4 ms walking, 12.1 ms in pik_00:
**gxsplit stays the plan**, but the gain is at the low end of the est. (12-15) and event writing is not included:
- Core 0 after gxsplit, minus 1-2 ms for events: gor_01 about 19.6-20.6, pik_00 about 20.9-21.9, walk 20.8-21.8, battle
  9.1-10.1. The table "(e) gxsplit" row (15-19 / 16-19 / 7-8) is about 2-3 ms optimistic.
- Adding the pose evaluation (`animprejob`, S7), the best case is gor_01 about 15.7, walk about 16.3, pik_00 about 20
  (its remainder is map and other game code), battle about 9. Against 16.7 ms: gor_01 and walk only just fit,
  with no margin; pik_00 does not.
- So gxsplit alone does not reach 60 fps in the field maps; it must be paired with the S7 tail (animprejob, hot
  spots) and with cuts to the core-0 remainder in pik_00 (map: 14.0 ms owner time in B). The console ratio (section 5)
  decides whether 16.7 is the right line.
- Core 2 would take about the removed 12-13 ms of words work plus ring decode, plus the render thread and job worker 0;
  the S1 numbers do not measure that side.

## animprejob on B (2026-12-01)

Config B = `gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1 nmapfast=1 npcmemo=1 hitfast=1 gxsubmit=1`. Azahar only; the console decides.

**Verify (dev build, `animprejob=2`, frame 1100, cumulative since boot): mismatches 0 in gor_01, pik_00, walk, battle, for `animprewin` 0 and 1.**
A first run showed mismatches (17 gor_01, 8 walk, 1 battle, all `rawFrame` off by about one frame). Cause: the verify re-run read `gp->renderFieldTime`
after the vertical-retrace callback (`viPostCallback`) had advanced it; the worker result and the key were right. The verify now skips a hit whose clock
moved since the key (counted as "clock moved (not compared)"). Normal `animprejob=1` is not affected: a hit needs the clock to equal the key at the call.

Hit rate = hits / animPoseMain calls inside an open window (new counter `calls`):

| scene | win 0 hits / calls | win 1 hits / calls |
| --- | --- | --- |
| gor_01 | 2074 / 5769 (36 %) | 2455 / 8354 (29 %) |
| pik_00 | 1117 / 1322 (85 %) | 2129 / 3561 (60 %) |
| walk | 2018 / 5829 (35 %) | 730 / 8414 (9 %) |
| battle | 124 / 372 (33 %) | 159 / 2977 (5 %) |

**Why the rest misses** (new `[ANIMPREJOB] why` and `settle site` log lines):
- Most losses are not key misses. In gor_01 win 0: 3268 of 5739 submitted poses are settled by an access, all at one site: `animPoseDrawMtx` (the draw in camDraw
  reads the pose before the game's animPoseMain of this frame, so the early result must be undone). Win 1 starts earlier and settles more (5428 of 8332).
- Key misses: win 0 render time (the retrace callback moved the clock between window start and the call): gor_01 137, walk 683, battle 7.
  Win 1: camera at/pos moved between marioStMain and camDraw: walk 1646, gor_01 4, pik_00 3, battle 5. Other key fields: 0.
- No fix is small and identity-safe: the draw reads the previous state, so the early run would need its own output buffers (double buffering of the pose), not in-place. Not done.

**determ_ab** B vs B+animprejob=1, and B vs B+animprejob=1 animprewin=1, shots 780-785: gor_01 6/6 identical, pik_00 6/6 identical (both variants).

**PERF** (LTO, `gx_perf_ab --repeat 2 --to 960`, `gxthreadstats=60`, core-0 busy ms; animprewin=1 run is a separate A-only run):

| scene | B | B+animprejob=1 | B+animprejob=1 animprewin=1 |
| --- | --- | --- | --- |
| gor_01 | 30.4 | 30.8 | 31.2 |
| pik_00 | 31.4 | 31.5 | 31.9 |
| walk | 32.4 | 32.9 | 33.9 |
| battle | 14.4 | 14.4 | 15.2 |

No gain on B in Azahar; busy rises 0.1 to 1.5 ms. The job worker load is not logged. The hit rate caps the saving (about a third of the 7.7 ms poseeval bound,
less the backup, restore and settle costs). Result: animprejob verifies (0 mismatches) but does not pay on B in Azahar; keep PENDING-CONSOLE or drop it.

## S4 result (2026-12-01): the event ring, inline (`gxsplit=2`)

Branch `cs_s4` (base `port3ds` 1f40ddb3). New `port3ds/game/gx/gx_split.c`; hooks in `gx_pipe.c` (`imm_direct`), `gx_misc.c`
(`GXCopyTex`, `gx_copy_disp`), `gx_draw.c` (`gx_opts_init`, `gx_draw_imm_old`), `gx_state.c` (matrix and texture slot
marks), `gx_ret.c` (marks after an nmap delta), `gx_rec.c` (stats line). Switch `gxsplit` (TEMPORARY): 0 off, 2 inline,
3 inline plus a state check. Needs gxthread=0.

**Boundary.** The words side reads the GX state through `GXW` (`*gx_wp`) and its dirty word through `GXWD`
(`gx_draw.c`, `gx_tev.c`, `gx_tex.c`, `gx_vsh.c`, the words-side reads of `gx_ret.c`, `gx_imm_plan`/`gx_imm_convert_plan`).
`gx_wp` is `&gx` except while an event decodes: then `&gx_split_w`, a GxState filled only from state events. The setters
set `gx_dirty` (game side); the words side owns its own word. A draw that does not go through the ring yet (lists,
batches, nmap, nanim, CPU path) takes the game side's bits when it first reads `GXWD`, and the next state event carries
those classes, so the two words together act as the one word of the run without the split. `gx.bbox` stays on `gx`
(game side, read back by `GXReadBoundingBox`; bbox draws take the direct route).

**Ring format.** 256 KB heap (S1: one whole frame est. 85-224 KB), u32 words, 8-byte aligned events, header `kind << 24
| length in words`.
- `EV_STATE`: dirty bits for the words side, xf / vtx / vdesc versions, then runs (first 16-byte chunk << 16 | count) of
  GxState bytes that differ from the game side's mirror of `gx_split_w`. Compared only where something can have changed:
  TEV and CHAN on their dirty bits, PIX on PIX/SCI, the transform rest on CLIP/SCI/TEXROW/CHAN or an xf version change,
  vertex description and formats on the vdesc version, arrays on the vtx version, matrices only in the 48-byte slots the
  matrix setters marked (`gx_xf_rows`), texture maps and TLUTs only in the 16-byte chunks `GXLoadTexObj`/`GXLoadTlut`
  marked (`gx_tex_marks`; an nmap delta marks all), always the tail (copies, EFB size, version).
- `EV_IMM`: prim | fmt, vertex count, caller, slot count, the pipe slots (8 bytes each, copied).
- `EV_COPYTEX`: destination, clear. `EV_COPYDISP`: clear, caller.
- Full ring: drained (decoded) and restarted at 0; an event over half the ring takes the direct route (0 seen). Nothing
  is dropped. Inline, every event is decoded right after it is written, so direct draws always run with an empty ring
  (program order kept).

**Converted:** immediate primitives on the gximmfl path (the precheck `gx_draw_imm_old` and the open batch's flush stay on
the game side; route, PICA state, uniform rows, conversion and frame list on the words side); GXCopyTex (copy target,
copy, clear; the game side bumps the version); GXCopyDisp (frame end, texture frame end, frame begin, frame clear).
**Left for S5:** display lists and batches (`gx_draw_vsh`, `gx_draw_batch_begin`, dlcache), nmap, nanim
(`gx_draw_indexed_fl`), the CPU path (`gx_draw_vertices`), and the `GXI_CPU`/`GXI_OLD` answers (inline the game side gets
them at once; S6 needs the CPU path as an event). Immediate draws with indexed attributes still read the game's arrays at
decode (legal inline; S5's span snapshot for S6).

**Gates (Azahar, dev build of the final code, B = gxone gxchunk gximmfl nmap nanim nspr gxfifo nmapfast npcmemo hitfast gxsubmit):**
- determ B against B + gxsplit=2, shots 780-785: gor_01 6/6, pik_00 6/6, battle 6/6 identical (36k / 22k / 10-12k
  colours). The `pause` scene does not reach its shots in determ_ab (both configs time out at 200 s); its copy is
  covered by the gxsplit=3 run.
- Register files (`pica_model`): B with `gxchunk=2 gximmfl=2` + gxsplit=2, to frame 900: gxchunk verify draws 29782 /
  29356 / 13734 differ 0 (gor_01 / pik_00 / battle); gximmfl front-end checks 58741 / 38153 / 59656, route differ 0,
  index differ 0.
- `gxsplit=3` (state of every draw event against `gx`): 0 mismatches in gor_01 (72511 checks), pik_00 (44273), battle
  (63304), pause (84110, incl. a GXCopyTex event), usu_00.

**Ring traffic per frame** (dev build, window ending 901): gor_01 440 events (220 state, 219 immediate, 1 copy), 68.8 KB
(state 34.6, immediate 34.2); pik_00 170 events, 26.9 KB; battle 91, 13.7 KB; pause 529, 121.7 KB (immediate 92.4).
Words compared by the state events: gor_01 41 K (206 K before the matrix/texture marks), pik_00 22.5 K, battle 15.2 K.

**PERF** (LTO non-retail, `gx_perf_ab --repeat 2 --from 841 --to 960`, `gxthreadstats=60` only), core-0 busy ms:

| Scene | B | B + gxsplit=2 | delta |
|---|---|---|---|
| gor_01 | 30.8 | 33.3 | +2.5 |
| pik_00 | 31.6 | 33.1 | +1.5 |
| battle | 13.2 | 13.9 | +0.7 |
| walk | 32.9 | 35.8 | +2.9 |

About 11 us per immediate draw event in gor_01: the state diff (41 K words), the slot copy, the plan lookup and batch
check on the game side and the decode bookkeeping. The first build cost +6.4 ms in gor_01 (the whole matrix range
compared at every matrix change, plus tick timers that are SVCs in Azahar); the slot marks and dropping the timers took
it to +2.5. This is the event cost that S6 keeps on core 0 for the immediate draws (est. at S1: 1-2 ms for the whole
frame); more of it can go with per-class marks for TEV/CHAN, a smaller slot (4 bytes, not 8), and no plan lookup on the
game side (the slot count from the pipe write pointer).

## Downstream of pose evaluation (2026-12-01, branch `posedown`)

Question: `ablate=poseeval` saves 7.7 ms (gor_01) and 8.2 ms (walk) of core-0 busy, but `animPoseMain` costs 0.25 ms in the window (0.75 ms for all 20 calls). What else disappears? Data only; no optimisation.

Method: Azahar, LTO non-retail build 954, Debug mode, config B (`gxone gxchunk gximmfl nmap nanim nspr gxfifo nmapfast npcmemo hitfast gxsubmit`), windows ending 842-961, `gx_perf_ab` run function, minimum of 2 runs, `gxthreadstats=60` only. New Debug tools (default off, one load and branch per site): `posecnt=1` (per-frame counts and tick sums, `[POSECOST]` lines every 60 frames; `port3ds/game/posecost.c`, `port3ds/include/port3ds/posecost.h`), and `ablate=pc_disp,pc_mtx,pc_mat,pc_nat,pc_idx,pc_flush`. The `posecnt` timers cost a lot (about 14 timer pairs per shape draw): gor_01 busy 36.5 ms with them against 30.7 clean. Use the counts from `posecnt`, and the clean ablation deltas for ms; the timer figures only rank the blocks.

### What disappears (counts per frame, gor_01 / walk, no ablation -> `poseeval`)

| Count | gor_01 | walk |
|---|---|---|
| `_animPoseDrawMtx` calls | 18 -> 18 | 18 -> 18 |
| `animPoseMain` calls in camDraw | 14 -> 0 (20 -> 6 in all) | 14 -> 0 |
| dispProc groups visible | 341 -> 86 | 364 -> 107 |
| renderProc shape draws | 227 -> 54 | 248 -> 73 |
| native (nanim) draws | 46 -> 46 | 61 -> 61 |
| draws through GX fan loops (all "paper" fallback) | 181 -> 8 | 187 -> 12 |
| fans / GX vertices of the fans | 345 / 1316 -> 172 / 624 | 769 / 3029 -> 594 / 2329 |

The pose is not skipped by the draw: all 18 poses are still drawn. Without evaluation the group visibility flags that `animPoseMain` sets stay clear for the paper-type poses, so **their whole draw goes**: about 175 shape draws per frame that nanim refuses (fallback reason `paper`, 173 per frame), each with its node matrix push, matrix block, material block, vertex layout and GX fan loop. The 46 / 61 nanim draws (624 / 2329 unique vertices) are unchanged. So the 7.7 / 8.2 ms is **not** vertex skinning or conversion; it is the per-shape-draw GX state work of the paper poses.

### Ablation deltas (core-0 busy ms, clean; delta = B - B+ablation, upper bound)

| Block (ablation) | gor_01 busy | delta | walk busy | delta | calls or vertices per frame (gor_01 / walk) | Pure vertex math core 2 could do? |
|---|---|---|---|---|---|---|
| B | 30.71 | - | 32.68 | - | - | - |
| all pose evaluation in camDraw (`poseeval`) | 22.80 | 7.9 | 24.58 | 8.1 | 14 poses evaluated; 175 shape draws vanish | no (see rows below) |
| the whole draw walk (`pc_disp`: dispProc, all 18 poses) | 20.55 | 10.2 | 21.35 | 11.3 | 341 / 364 groups, 227 / 248 shape draws | no: GX state and matrices |
| all vertex emission (`pc_nat`: nanim + GX fan loops dropped) | 25.42 | 5.3 | 26.58 | 6.1 | 46 + 181 / 61 + 187 draws; 624 + 1316 / 2329 + 3029 verts | partly (nanim part only) |
| nanim vertex convert, commit and index list (`pc_idx`) | 29.97 | 0.7 | 31.53 | 1.2 | 46 / 61 draws, 624 / 2329 unique verts, 840 / 3424 indices | **yes**: reads pos/nrm arrays, writes GPU vertex buffer |
| matrix block of renderProc (`pc_mtx`: view concat, inverse-transpose, two GXLoad*Mtx) | 29.04 | 1.7 | 31.50 | 1.2 | 231 / 248 shape draws | matrix math on node matrices + camera; GXLoad goes to the ring (CLIP class) |
| material block of renderProc (`pc_mat`: light, texture, TEV, fog setters) | 26.33 | 4.4 | 27.92 | 4.8 | 227 / 248 per frame | no: GX state calls (PICA state side, already S5 words) |
| DCFlushRange + GXInvalidateVtxCache (`pc_flush`) | 30.81 | -0.1 | 32.74 | -0.1 | 18 | no, 0 |

Timer figures (`posecnt`, inflated; gor_01, ms): `_animPoseDrawMtx` 15.4 of which dispProc 15.2, node matrix push 1.1, renderProc 13.0 (matrix block 4.1, material 3.5, layout 0.6, nanimDraw 2.1 with `nobj_draw` 1.7, `widen` 0.12, `gx_draw_indexed_fl` 1.36, `gx_imm_convert_plan` 0.33, GX fan loops 0.44, remainder about 2.2). Walk: pose 17.4, renderProc 14.9, `gx_imm_convert_plan` 0.93, widen 0.27, indexed 2.3. Per-frame `animPoseMain` evaluation in the window: 0.25 ms in both.

### Reading for S5

- The `poseeval` bound is the draw of the paper-pose shape draws, mostly GX state calls (material 4.4-4.8 ms and matrix block 1.2-1.7 ms for all draws) that the words side of gxsplit already covers (S1 gxwords 11.9 / 13.4 ms). It is not extra movable vertex work; `animprejob` on a hit saves only the 0.25 ms of evaluation plus the visibility flags, which the earlier measurement already showed.
- The only pure vertex math (inputs pose output arrays and the baked mesh; output GPU vertex buffer) is the nanim conversion: `gx_imm_convert_plan`, `widen` and the index fill, `pc_idx` 0.7 ms (gor_01) and 1.2 ms (walk), 624 / 2329 unique vertices per frame. That is the most S5 can move for characters: under 1.2 ms. The ratio scales with vertices (walk has 3.7 times the vertices of gor_01 but the delta is 1.7 times).
- The 175-187 paper-pose draws through GX fan loops cost 0.44 ms of fan loops in the timer run; the rest of their cost is the matrix and material work. Making nanim take paper poses (fallback `paper` 173 per frame) would remove those loops only; the state work stays.
- The matrix block (view x model concat, inverse-transpose) is per shape draw, 1.2-1.7 ms; it could move to core 2 if the event carried the model matrix and the camera view (inputs: `g_modeling_mtx`, camera view; output: two matrix loads). It is a candidate for S5 beside the conversion: together about 2-3 ms.

Checks: determ, base `port3ds` dev build against this branch dev build, config B, ablations off, gor_01, shots 780-785: 6 of 6 identical. GameCube build `configure.py --version G8ME01`, `ninja`: 100 %. The new switches are Debug-mode tools (no lifecycle entry needed).

## S4b result (2026-12-01): cutting the event cost (branch `cs_s4b`)

**What changed.** The state event no longer compares anything against a mirror. Every setter marks the 16-byte chunks of
`GxState` it wrote and the event copies only the marked chunks: `gx_cmarks` (all chunks below the texture block: vertex
description, formats, arrays, current matrix, projection, viewport, texgens, channels, lights, TEV, indirect; marks added to
about 40 setter sites in `gx_state.c` and `apply_layout` in `gx_memo.c`), plus the existing matrix-slot and texture marks. An
nmap delta marks the words it changes (`gxrd_apply_m`). The pixel-engine block is copied when its class is dirty; the copy
fields only with copy events and the first event; the state version travels in the event header. A marked chunk that came back
to its old value is sent again (rare). Pipe slots are copied as 4 bytes (the converter reads at most 4 bytes of a slot) and
rebuilt to 8-byte slots at decode (scratch buffer of 8192 slots; larger events take the direct route). The slot count comes from
the pipe write pointer (`imm_direct`), so the game side makes no plan lookup. New Debug tool `gxsplitabl` (with
`ablate=gxwords`): 1 no state event work, 2 no slot copy, 4 marks taken only, 8 chunks copied but nothing sent.

**Finding.** In Azahar the cost scales with memory accesses, not with words compared: the first S4 version cost 10 us per
state event for 87 words compared (ablation, gor_01, words side off: B 18.7 ms, +gxsplit=2 21.0, compare skipped 19.1,
copy and slots skipped 20.9). The cut therefore removes the mirror (half the loads), the per-chunk counters and the whole-range
compares (vdesc 9 K, arrays 7.9 K, xft 4.4 K, tail 3.5 K words per frame in gor_01).

**Gates (dev build, B = gxone gxchunk gximmfl nmap nanim nspr gxfifo nmapfast npcmemo hitfast gxsubmit).**
- determ B vs B+gxsplit=2, shots 780-785: gor_01 6/6, pik_00 6/6, battle 6/6 identical.
- Register compare (`gxchunk=2 gximmfl=2`, no gxsubmit, gxsplit=2, to frame 900): gxchunk verify draws 29782 / 29236 / 13734 differ 0
  (gor_01 / pik_00 / battle); gximmfl front-end checks 58471 / 38153 / 59656, route differ 0, index differ 0.
  (Note: `gxchunk=1` earlier in the string wins over a later `gxchunk=2`; with gxsubmit=1 the verify does not run.)
- `gxsplit=3` mismatches 0: gor_01, pik_00, battle, pause, usu_00 (the check now ignores the copy fields on draw events,
  the bounding box always).

**PERF** (LTO non-retail, `gx_perf_ab --repeat 2 --to 960`, `gxthreadstats=60`, core-0 busy ms):

| Scene | B | B + gxsplit=2 | delta now | delta S4 |
|---|---|---|---|---|
| gor_01 | 31.0 | 32.3 | +1.3 | +2.5 |
| pik_00 | 32.0 | 32.8 | +0.8 | +1.5 |
| walk | 33.0 | 34.6 | +1.6 | +2.9 |
| battle | 14.7 | 15.2 | +0.5 | +0.7 |

Per event, gor_01 (window ending 901, dev build): S4 440 events (220 state), 87 words compared and 14 written per event;
now 392 events (196 state, a state event is skipped when nothing changed), 29 state words and 8 slot words written per
event, none compared. Core-0 cost 5.7 us per event (S4) -> 3.3 us per event, 6.7 us per immediate draw (now). pik_00 about 4.7 us
per event. **The target of 3 us per event is not reached** (gor_01 close, pik_00 not); the rest was not split further
(the ablation was not re-run after the cut). With 745 boundaries and 5035 list calls per frame the full conversion would still
cost more than it pays on core 0 unless the remaining per-event work (ring reserve and commit, `gx_draw_imm_old`, `gx_batch_flush`,
header words, the marks scan of 5 words) is cut again or lists become one event per call batch.

**gx_wp indirection with gxsplit=0** (B, base 1f40ddb3 before the S4 merge against this branch, same LTO flags): busy gor_01 30.3 ->
30.9, pik_00 31.4 -> 32.0, walk 32.4 -> 33.0, battle 14.4 -> 14.7: **+0.6 ms (+0.3 battle), over the 0.2 limit.** Not fixed with a flag:
a flag still loads a global at every use. The indirection exists only while the switch exists. If gxsplit wins, the words side
reads the fixed `gx_split_w` (an address constant, no pointer load) and `gx_wp`, `GXWD` and the `gx_split_dec` tests go away; if it
loses, S4 is deleted. Either way the 0.6 ms is temporary; it also counts against the S4/S4b delta above only for gxsplit=0 runs.

## S5 result (2026-12-01): every draw through the ring, inline (branch `cs_s5`)

**Converted** (gxsplit=2/3; code in `gx_split.c`, hooks in `gx_dlcache.c`, `gx_draw.c`, `gx_ret.c`, `gx_nobj.c`, `gx_pipe.c`):
- Generic call event `EV_CALL` (state event, then a words-side function and its words) and `EV_CALLNS` (no state event).
- Display lists: a cached hit is one call event (`w_hit`): the words side draws the stream, or replays the vertices on the
  CPU path when the route says so (the replay moved word-side). Uncached / dynamic list decodes and the GxVertex path:
  every `gx_draw_vertices` draw is an `EV_VERTS` event with the decoded vertices copied (oversize: direct).
- Batches (dlcache and nmap meshes): the open's words part (`gx_draw_batch_begin`) is a call event; the close's draw
  part (`bat_close_w`: chunk draw, per-draw records, chunk build, counts) a no-state event. The game side keeps the
  batch table, validation and forming.
- nmap: `gx_ret_ctx`, `gx_ret_classes`, `gx_ret_ctx_after` are marks, not events: the after step and the context run
  before the next ring entry (header flags), the classes at the end of the next state event (forced when nothing
  changed); the context id stays word-side. Counter "nmap classes late" (a GX change between the classes call and its
  state event): 0. The `nmap=2` class check is a call event.
- nanim: one call event per mesh with the tuples (u16), the triangle list and the span copies of the arrays the tuples
  index (pos/nrm of the shared skinning buffers); widen and conversion on the words side.
- Immediate draws: the CPU path (`GXI_CPU`, and `GXI_OLD` met at decode) is decided and drawn by the words side from the
  slots (`gx_imm_cpu_w`); the game side gets `GXI_DONE`. Indexed attributes: the array spans the plan's indexed steps
  read are copied on the game side (`gx_imm_spans`, at most 8192 words an event; more: direct) and the decode points
  `gx_split_w.array_base` at the copies for that draw.
- Counter: draw boundaries outside an event (`ensure_state`, `bat_close_w`) = "direct-route draws", first 8 sites
  logged. Debug timing tools: `gxsplitabl=16` (draws not decoded from frame 800, every answer "drawn"), `+32` (state
  events not decoded either).

**Direct-route draws per frame: 0** in the steady windows of gor_01, pik_00, battle, usu_00, pause (walk not counted; no site logged
except battle: 113 oversize immediate events in the battle intro, frames about 720-783, span copies over 32 KB; one
direct site logged at frame 783; 0 after).

**Left for S6** (answers the game side still reads at once; correct only inline): a list hit's "shader drew it" bit
(batch forming reads `gx_vsh_last`), a batch open's result (and `gx_vsh_rec_decided`/`gx_vsh_dec_epoch`, `b->chunk`
read in `bat_open`), a nanim draw's GXI_* (its GX-path fallback). Words-side globals the game side still sets for the
decode: `gx_vsh_rec_hint`, `gx_bbx_hint`, `gx_vsh_noted`, list identity (`gx_pipe_in_list`/`cur_list`), `gx_bbox_active`.
Pointers carried by reference (stable until the decode only inline): dlcache entries (blob, `e_verts` expansion buffer),
batches, nmap class records and arenas. Words-side buffers shared with the game side: `s_verts` (CPU path), nobj
`s_exp`. Colour 1 indexed reads of the CPU path are not in the span copy.

**Gates (dev build, Azahar):**
- determ B vs B+gxsplit=2, shots 780-785: gor_01 6/6, pik_00 6/6, battle 6/6 identical; walk shots 900-905 (walking)
  6/6 identical.
- Register compare (`gxone=1 gxchunk=2 gximmfl=2 ... gxsplit=2`, no gxsubmit, to frame 900): gxchunk verify draws 29782 /
  29356 / 13616 differ 0 (gor_01 / pik_00 / battle); gximmfl front-end checks 58657 / 38211 / 59644, route differ 0,
  index differ 0.
- `gxsplit=3` mismatches 0: gor_01 (184564 checks), pik_00 (198065), battle (122910), usu_00 (126489), pause (176380).
- `nmap=2` + gxsplit=2: state differ 0, class differ 0 (gor_01 13740 checks, pik_00 18820); batch differ 0 / 18, the 18
  also without gxsplit (same build).
- GameCube build: no `src/` change.

**Ring traffic** (dev build, gxsplit=3 runs, window ending 901, per frame): gor_01 1706 entries (state 746, imm 197,
call 516, no-state 244), 234 KB (state 145 KB, imm 47 KB, spans 28 KB); pik_00 1771 entries, 318 KB (call 150 KB:
nanim tuples and spans); battle 847, 129 KB; usu_00 1108, 201 KB. The 256 KB ring wraps (drained) a few times a frame
inline; a threaded S6 ring must hold one frame: 512 KB (pik_00 318 KB).

**PERF** (one LTO non-retail build, `gx_perf_ab --repeat 2 --to 960`, `gxthreadstats=60` only), core-0 busy ms:

| Scene | B | B+gxsplit=2 | delta | B+gxsplit=2 `gxsplitabl=48` (game side alone) | B `ablate=gxwords` | event cost (game side alone - gxwords) | decode (B+gxsplit=2 - game side alone) |
|---|---|---|---|---|---|---|---|
| gor_01 | 31.1 | 35.9 | +4.8 | 25.9 | 19.2 | 6.7 | 10.0 |
| pik_00 | 32.2 | 37.3 | +5.1 | 27.2 | 20.2 | 7.0 | 10.1 |
| walk | 33.2 | 38.4 | +5.2 | 27.3 | 19.8 | 7.5 | 11.1 |
| battle | 14.7 | 17.2 | +2.5 | (17.4, invalid: no batch opened in the window) | 8.6 | - | - |

Event cost: about 3.9 us per ring entry in gor_01 (6.7 ms / 1706) and pik_00 (7.0 / 1771): **over the 3 us target**, and
the entry count is 2.3 times S1's 745 boundaries (state events 746: a state event before nearly every draw). Split of the
gor_01 event cost (earlier build, same design): state events about 4.2 ms (746 events, 27.6 K words copied), the rest
(ring writes, slot/tuple/span copies, the split branches) about 2.5 ms. Merging nmap's 5 events per part into 2 entries
and copying chunk runs in one loop did not move busy (36.1 -> 36.0, 36.1): the cost is the state volume, not the entry
count.

**Core 0 after S6 (estimate)** = game side alone (`gxsplitabl=48`: events written, nothing decoded) plus the hand-off:
gor_01 about 25.9 ms, pik_00 27.2, walk 27.3 (B: 31.1 / 32.2 / 33.2), so -5.2 / -5.0 / -5.9 ms; battle not measured
(the ablated run is invalid). Core 2 would take the decode, about 10-11 ms in the field scenes, plus render and job
worker 0. This is about half the S1 bound (gxwords 11.9-13.4 ms): the event cost eats 6.7-7.5 ms of it. Before S6 pays,
the state traffic must shrink: per-class marks for the pixel block, a compact matrix delta (the CLIP class was 55 KB a
frame at S1), and no state event for draws whose classes did not change.

## S5b result (2026-12-01): state traffic cut, and what the S5 numbers really held (branch `cs_s5b`)

**Correction to S5 first.** The S5 table (`--to 960`, default `--from 721`) averages four windows (ending 781, 841, 901, 961). The `gxsplitabl` bits act
from frame 800, so the window ending 781 is fully decoded and the one ending 841 is part decoded: the "game side alone" row was inflated.
With the clean windows only (901 and 961, `--from 841`) the base build (`port3ds`, S5) gives, gor_01: B 31.3, B+gxsplit=2 36.2, game side alone
(`gxsplitabl=48`) **21.4**, `ablate=gxwords` 19.4; pik_00 32.3 / 37.3 / 22.5 / 20.2; walk 33.5 / 39.2 / 22.7 / 20.2. So the event cost is **2.0 / 2.3 / 2.5 ms**
(not 6.7 / 7.0 / 7.5), the decode is 14.8 / 14.8 / 16.5 ms, and the S6 estimate for core 0 is about 21-23 ms, not 26-27. The old "state events about 4.2 ms" estimate does not
hold either. Ablation on gor_01 (clean windows, an intermediate build with only the pixel-block marks and the TLUT change; game side alone 21.4): no state event work (`gxsplitabl=49`) -1.1, no immediate events (`+128`) -1.3,
call events written without entry or state event (`+256`) -0.9, all three -2.3 (19.1). The state events' share is 1.1 ms; of that copying the words is 0.4 (`+4`) and the rest (about 0.7 ms,
1.4 us per event) is per-event fixed work.

**Measured first** (Debug `gxsplitstat=1`, new; per frame, gor_01, base build, words copied / words that differ from what the words side holds):
vdesc+arrays 4692/721, pos 5329/2447, nrm 1336/883, tex 81/7, pttex 37/0, xf rest 1214/195, texgen 158/58, chan 1632/233, tev 264/144, ind 341/0, texmaps 3862/721,
TLUT 2170/0, pixel block 7447/891, copy 383/2; total 28.9 K / 6.3 K (22 % differ), 769 state events, 86 of them with every copied word equal, 442 touching 5+ regions.
The pixel block (every PIX or SCI dirty class copied all of it), the TLUT loads (same object loaded again and again), the texture-valid flag and the 16-byte chunk
grain (a one-byte change cost 4 words) were the waste.

**Changes.**
- One mark for everything: a bit per 32-bit word of `GxState` (`gx_wm`, 40 words) with a summary (`gx_wsum`, 2 words). `gx_cmark`, `gx_xf_mark`, `gx_tex_mark`, `gx_pix_mark`
  are all this mark; the old chunk marks, matrix row marks and texture marks are gone. The state event copies only the marked words, as word runs
  (first word << 16 | count), one unmarked word between two marked ones included. The decoder copies runs of words. No format change otherwise.
- The pixel-engine block is marked per setter (no more whole-block copy on PIX/SCI); the viewport no longer sends the scissor block.
- `GXLoadTlut` marks only when the object differs (the dirty class stays: the palette's memory may change under the same object). The texture-valid flag is marked once.
- Not done, with the reason: a per-word matrix delta at the setter (`store_diff`: marks only changed words of a matrix or texture object). It cut words to 11.5 K but cost
  +3.5 to +4 ms on **B** itself (the branch per word on ARM11/Azahar; B gor_01 34.9 against 31.3) and was removed. A compare against the words side's copy was not tried (S4b removed the mirror; S6 cannot share it).

**Result.** Words copied per frame (gor_01 / pik_00 / walk): 28.9 K -> 13.0 K, 26.4 K -> 10.9 K, 30.1 K -> 13.7 K (-55 to -59 %); gor_01 by region now: vdesc 1681/721, pos 5329/2447, nrm 988/883,
xf rest 917/195, chan 915/233, texmaps 2009/721, pix 824/607, tev 185/143 (13.0 K / 6.0 K). State events per frame did not change (769 / 805 / 789): nearly one per draw (714 draws with a state), so
there is little to merge (the 50 to 90 extra events come from nmap steps). **Core-0 time did not move** (table): the saved words cost 0.1 ms (`gxsplitabl=4`: 21.4 -> 21.1 now, 0.4 before); the state events' fixed cost
(1.2 ms in total, `gxsplitabl=49`: 21.3 -> 20.2 on the final build) is what is left, and it does not depend on the words. The game side alone is 21.3 / 22.2 / 22.6 ms (clean), within 0.3 ms of the base build
(21.4 / 22.5 / 22.7): the target of 20-21 ms is not reached by state traffic; this branch saves 0.1-0.3 ms there.

**Gates (dev build of the final code, B = gxone gxchunk gximmfl nmap nanim nspr gxfifo nmapfast npcmemo hitfast gxsubmit):**
- determ B vs B+gxsplit=2: gor_01 6/6, pik_00 6/6, battle 6/6 (shots 780-785), walk 6/6 (shots 900-905) identical.
- Register compare (`gxone=1 gxchunk=2 gximmfl=2 nmap=1 nanim=1 nspr=1 gxfifo=1 nmapfast=1 npcmemo=1 hitfast=1 gxsplit=2`, to 960): gxchunk verify draws 29782 / 29363 / 13636 differ 0 (gor_01 / pik_00 / battle);
  gximmfl front-end checks 71611 / 43373 / 62290, route differ 0, index differ 0.
- `gxsplit=3` mismatches 0: gor_01 (253769 checks), pik_00 (234640), battle (152151), usu_00 (210400), pause (248048).

**PERF** (one LTO non-retail build, `gx_perf_ab`-style windows 781..961, `--repeat 2`, `gxthreadstats=60` only; "literal" = the S5 protocol, all four windows; "clean" = windows 901 and 961). Core-0 busy ms. Base = `port3ds` (S5), one run per cell; S5b = this branch, best of 2.

| Scene | config | base literal | base clean | S5b literal | S5b clean |
|---|---|---|---|---|---|
| gor_01 | B | 31.0 | 31.3 | 31.1 | 31.4 |
| gor_01 | B+gxsplit=2 | 35.9 | 36.2 | 35.4 | 35.7 |
| gor_01 | game side alone (`gxsplitabl=48`) | 25.8 | 21.4 | 25.6 | 21.3 |
| gor_01 | `ablate=gxwords` | 19.2 | 19.4 | 19.4 | 19.6 |
| pik_00 | B | 32.3 | 32.3 | 32.3 | 32.3 |
| pik_00 | B+gxsplit=2 | 37.3 | 37.3 | 36.8 | 36.8 |
| pik_00 | game side alone | 27.4 | 22.5 | 27.1 | 22.2 |
| pik_00 | `ablate=gxwords` | 20.2 | 20.2 | 20.2 | 20.3 |
| walk | B | 33.3 | 33.5 | 33.4 | 33.6 |
| walk | B+gxsplit=2 | 38.5 | 39.2 | 38.0 | 38.6 |
| walk | game side alone | 27.2 | 22.7 | 27.0 | 22.6 |
| walk | `ablate=gxwords` | 19.9 | 20.2 | 19.9 | 20.2 |

B+gxsplit=2 gains 0.5 / 0.5 / 0.5 ms in the literal protocol (0.5 / 0.5 / 0.6 clean); game side alone 0.1-0.3 ms (noise level, 0.3). Words/frame and entries: gor_01 28.9 K -> 13.0 K words, 1764 entries,
event cost (game side alone - gxwords, clean) 2.0 -> 1.7 ms = 1.0 us per entry; pik_00 26.4 K -> 10.9 K, 1774 entries, 2.3 -> 1.9 ms; walk 30.1 K -> 13.7 K, 1815 entries, 2.5 -> 2.4 ms.

**Where the rest is** (not done): per-event fixed work in `state_event` (the snapshot of 7 counters, the header, `ring_commit`'s two stats increments, `gx_dirty` and mirror stores: about 1.2 us per entry
in Azahar). A state event merged into the draw entry that follows (one header, one reserve, one commit, one decode dispatch; 714 of 769 events are followed at once by their draw) is the next cut; it changes
every draw kind's event layout. Immediate events (1.3 ms for 219 entries: `gx_imm_spans`, slot copies, plan checks) and call events (0.9 ms) are as large as the state events together.
Debug tools added (Debug mode only): `gxsplitstat=1`; `gxsplitabl` bits 1 and 4 now start at frame 800, 128 (no immediate event) and 256 (call events written without entry or state event).

## S6 result (2026-12-01): the gxback thread (`gxsplit=1`, branch `cs_s6`)

**What runs where.** `gxsplit=1` starts `gxback` (core 2, priority 0x2F; New 3DS only, else inline 2) and a 512 KB ring
(placement `gx split ring`, heap). The game thread writes the events as in S5; gxback decodes them through the unchanged
words side. On gxback `gx_split_dec` is 1 for good (`__thread`), `gx_wp` points at `gx_split_w` for good, `GXWD` is the
words side's word (on the game thread `GXWD` is `gx_dirty`, carried by the next state event). Hand-off as `gx_rec.c`:
published write and read indices (sequentially consistent), a sleeping flag, the event signalled only for a sleeping thread.
Every wait polls `gxsplitspin` times (default 4096), then sleeps 50 ms at a time on an event; 3 s without progress is
`plat_fatal` (no unbounded wait). Ring full: the game waits for room (bounded the same way; 0 waits seen).

**The S5 "still synchronous" list, item by item.**

| Item | Resolution |
|---|---|
| list hit's "shader drew it" bit (batch forming) | data-only on the game side: a hit of a trusted entry with a stream is a candidate (`form_add_d`, same run boundaries); the words side writes its draw result (ok, stream, layout, scales, cull, units) into the frame's form log (`w_hit`, slot in the event). `gx_dlcache_form_finalize` (game thread, after the frame end's wait) cuts each run at the members the shader did not draw and forms the batches through `form_end_body`, vertex state from the members' entries, arrays taken at the run start, `last_frame` = the run's frame. Used also inline (2/3), so the inline gates test it. A batch is usable from the next frame (without gxsplit a run formed early in a frame can open later in it) |
| batch open result, `gx_vsh_rec_decided`, `gx_vsh_dec_epoch`, `b->chunk` | moved word-side: `w_begin(b, tg)` does the chunk trust check, the decision check (`dec_epoch` is now a words-side field) and `gx_draw_batch_begin`; asynchronous. A refused open sets `s_wb_fail`: the close (`bat_close_w`) then draws the members called so far one by one as the per-list path does (`gx_draw_vsh`, else CPU replay, with each member's list as pipe context) |
| nanim GXI_* (GX-path fallback) | `GXI_OLD` is decided on the game side from game data (`gx_draw_indexed_old_g`: the caller draws through GX at once, no event); every other answer is the words side's: when the route says CPU, the words side draws the mesh on the CPU path itself (`gx_imm_cpu_indexed_w`: the unique vertices read once, the triangle list in chunks); asynchronous |
| `gx_vsh_rec_hint`, `gx_bbx_hint` | set word-side (`w_hit`, the refused-open close); the miss path's hint (gxlobj) is an event (`w_hint`) |
| `gx_vsh_noted` | words side only (set in `w_hit`); the game side's tests ignore it with gxsplit=1 |
| list identity (`gx_pipe_in_list`/`cur_list`), `gx_begin_caller` | snapshot: call and vertex events carry the pipe context (caller, in list, list, bytes); `gx_begin_caller` is `__thread`; on the words side `gx_pipe_in_list`/`gx_pipe_cur_list` answer the event's |
| `gx_bbox_active` (and the box) | fences: GXClearBoundingBox flushes the open batch and waits for the decode before it arms; GXReadBoundingBox waits before it reads |
| dlcache entries / blobs | lifetime: `free_blob` and `bat_kill` wait for the decode first (`gx_split_fence(GXF_RELEASE)`), so no pending event can name a freed entry, blob, stream or batch; `gx_batch_recent` reads the words side's own `wlast` (set in program order by `bat_close_w` and a `w_formed` event) |
| batches (`w_close`) | asynchronous; lifetime as above |
| nmap class records and arenas | `gx_ret_arena_free` waits for the decode |
| `s_verts` (CPU path), nobj `s_exp` | the words side has its own (`s_verts_w`, `s_exp_w`, `s_tri_w`) |
| colour-1 indexed reads of the CPU path | an immediate draw with an indexed colour 1 goes as a sync event by reference (the game waits; the words side reads the arrays in place) |
| `gx_batch_flush` from the words side | a no-op on the decoding thread (the game side flushes before it writes an event; on gxback it would race with forming) |

Other cross-thread state found on the way: `plat_gpu_stream_commit` (game: dlcache streams and batch index copies;
gxback: immediate chunks) is now under `s_dirty_lock` (with `stream_take_dirty`); **libctru 2.7.0's linear heap takes no
lock** (`linear.o` references no lock): every `linearAlloc`/`linearMemAlign`/`linearFree` now goes through one LightLock
in `plat/port_linstat.c` (`--wrap` in every build, retail too); `plat_gpu_stream_alloc` is an "any thread" function and
lost its `gxowner` site. `gx_dlcache_frame` runs on the game thread after the frame end's wait (`gx_perf_frame` skips it
with gxsplit=1). GXInit's words-side frame start, GXDrawDone's `plat_gpu_sync` and GXPeekARGB run on gxback as sync
calls. The copy registry's memory reports from the game thread wait for the decode and are queued (gxback drains them
before its next lookups); gxback applies its own. A memory release reported on the game thread waits for the decode.

**Fences and waits per frame** (steady windows): the frame end's wait (GXCopyDisp: gxback runs `gx_perf_frame` and the
frame end while the game waits) and the draw sync read; sync events 1 per frame (the copy disp); fences 0 in gor_01,
pik_00, battle (release 1 per window in battle), "words side on the game thread" 0, ring-full waits 0, by-reference 0 in
steady frames (battle intro: oversize events by reference). The `gxthread   split frame N:` line (just after the
gxthread line: that line is already at the log's 256-byte slot limit, so the fields are not appended to it) gives gxback's
busy us (wake to sleep, its short spins included), the game's sleep us in waits, syncs, fences, ring-full waits, sleeps,
events, KB per frame. `gx_perf_ab.py` prints them as `dec` and `wait`; `hw_baseline.py` parses them (column "split core-2 ms
(game wait)") and has configs `B` and `SP` = B + gxsplit=1; `console_session/next.json` step `SP` (best vs SP, gor_01,
pik_00, battle, gor_01w; retries 0; not run).

**Gates (Azahar, dev build, B = gxone gxchunk gximmfl nmap nanim nspr gxfifo nmapfast npcmemo hitfast gxsubmit):**
- determ B vs B+gxsplit=1: gor_01 6/6, pik_00 6/6, battle 6/6 (shots 780-785), walk 6/6 (shots 900-905) identical.
- `gxsplit=3` (inline, state compare at every draw event; the new forming, open and nanim paths included): mismatches 0,
  gor_01 190381 checks, pik_00 348192, battle 121298.
- `gxowner=1` with gxsplit=1, to frame 1021: 0 violations in gor_01, pik_00, battle (owner gxback: frame begin/end, vsh
  frame, tex frame end, clear, one block, chunk build, batch end, stream free now; owner game: seg_alloc, free_blob,
  stream free).
- stereo `stereo_ab.py` gor_01 (stereoforce=1), 780-781: 6/6 identical (EFB, left, right).
- pause (`start` at 700, a GXCopyTex event seen), to frame 1021: runs, 0 violations. `gpuhangtest=800 gpuhangrecover=1`:
  reset #1 done, runs on to 1081 at the same rates. Exit to HOME recipe: "menu: exit to the HOME Menu", no crash.
- nanim's words-side CPU fallback ran in all scenes (gor_01 12 meshes, pik_00 168, battle 1515 in total), and the battle
  and pik_00 shots stayed identical.
- GameCube build: no `src/` change.

**PERF** (one LTO non-retail build, `gx_perf_ab --repeat 2 --from 841 --to 960`, `gxthreadstats=60` only; ms per frame,
Azahar; busy = core-0 busy (frame - idle - fences); dec = gxback on core 2; walk and battle re-run once after a host-load
stall of the first pass):

| Scene | B frame | B busy | SP frame | SP core-0 busy | SP fences | SP core-2 dec | SP game sleeps |
|---|---|---|---|---|---|---|---|
| gor_01 | 34.3 | 31.6 | 33.4 | **20.9** | 1.2 | 17.8 | 1.0 |
| pik_00 | 37.8 | 32.6 | 33.4 | **21.8** | 1.2 | 16.3 | 1.0 |
| walk | 42.0 | 33.6 | 33.9 | **22.1** | 1.6 | 19.5 | 1.3 |
| battle | 17.6 | 13.4 | 17.1 | **8.5** | 1.0 | 8.3 | 0.8 |

Core 0 -10.7 / -10.8 / -11.5 / -4.9 ms against B. That is within 1-2 ms of the S1 gxwords bound (11.9 / 12.1 / 13.4 / 5.5)
and below the S5b estimate (21-23 ms core 0). gxback holds 16-20 ms in the field (more than the S1-moved 12-13 ms: decode,
the S5 per-event cost on the words side, and Azahar's polls). Both cores stay above 16.7 ms in the field scenes, so the
frame is still two vblanks (33.4); battle is one vblank plus (17.1). Azahar runs the cores interleaved and does not model
their speeds: only the console (step `SP`) can say whether core 2 has room beside the render thread (0.6 ms here without
its vblank wait) and job worker 0.

**Not done / left:**
- The spin count (`gxsplitspin`) is not tuned; the console decides spin against sleep (section 5 item 3).
- The gxback thread is not joined at exit (it sleeps on its event; exit to HOME is clean in Azahar).
- A batch formed in a frame is used from the next frame on (picture identical by the gates; batch counts per frame within
  2 % of B).
- Copy read-back on eviction (`copy_readback`) now writes game memory from gxback; the game does not read those bytes on
  the CPU, but it is not fenced.
- `gx_wp`/`GXWD` indirection and the inline modes (2, 3) remain until the console decides (S4b note).

## S2 result (2026-12-01): R2 deleted (branch `delr2`)

Owner decision 2026-12-01: delete the record path now, and no extra frame of latency (`gxpipeline` goes too).
Deleted: `gxthread` (modes 1, 2 and 3 were all the one record: ring, replay at fences, translator thread, verify),
`gxpipeline`, `gxthreadsplit`, `gxthreadsplitat`, `gxthreaddedup`, `gxthreadrel`, `gxthreadkb`, `gxrecfuse`,
`gxrecfuseparts`, `gxreclgroup`, `gxnull`, `gxphase` (12 switches); the translator thread, the `gx ring` placement (4 MB of
heap back), `gx_game` and its getters, the REC record branches of the setters, `gx_rec_*`, `gx_dlcache_spans`,
`gx_vsh_gimm_*`, `gx_draw_prim_ring`, and the tools' C3 config, HAZARD set, session `hazard` flag and the `G9a`/`G9b` steps.
Kept for gxsplit: the fence points are the `gx_split_fence(why)` calls (they were already there; the R2 fence call sites in
gx_misc.c were all under `gx_rec_on()` and are gone, so there is no separate no-op `gx_fence`), `GXF_*`, `gx_quiesce`
(was `gx_rec_quiesce`, the copy registry rule for gxback), the fence counters (`gx_frame_fence_add`), the event ring. The
file gx_rec.c is gx_frame.c now: the setters' mode word `gx_set_mode` (0, or 2 | `GX_SET_MODE_OWN` while a display list is
recorded, a primitive is open or gxown is on), the `gxstatededup` table, the memory hooks and the frame stats. The
`gxthread 0 frame N:` line lost the `translator` and `rec` fields (`gx_perf_ab.py`, `hw_baseline.py` and the console
session fake were changed with it); the `gxthread   split frame N:` line is as before.

## S8 result (2026-12-01): the gxback profile, and the first core-2 cut (branch `cs_s8`)

Branch `cs_s8` from `cs_s6` (gxsplit=1). Scope done: the measurement (step 1 of S8) and one hand-off cut. The large cuts
(prebuilt words per nmap part, class records for all draws) are not built: the profile below ranks them; they are the next
steps.

**New Debug tool `gxbprof=N`** (Debug mode only, with gxsplit=1; no lifecycle; `gx_split.c`, push/pop sites in `gx_draw.c`,
`gx_dlcache.c`, `gx_split.c`; `plat_gpu_words_now` in `gpu.c`). On gxback, a stage stack: every site pushes a stage and pops it;
time and frame-list words are exclusive (an inner stage stops its outer's clock). gxback logs `gxbprof` lines every N frames
(us / calls / words per frame per stage, and a `sum` line). The cost of one charge (one tick read, about 430 ticks = 1.6 us in
Azahar) is calibrated at start and taken off ("net"). The profile doubles gxback's busy in Azahar (about 13 K charges per
frame); the net sum is within 6 % of the clean busy (gor_01 LTO: net 16.5 ms, clean dec 17.5 ms), so the net numbers rank
the stages. Off: one load and branch per site. Outer stages: the event kinds, call events by function (log line
`gxbprof functions` gives the addresses; resolve with `nm` on the elf). Inner stages: `ens` (ensure_state with a dirty class;
`ens0` without), `vsh` (vsh_state with a part rebuilt; `vsh0` without), `route`, `rows` (light and uniform blocks), `emit`
(draw packets: plat_gpu_vsh_draw(l), imm_begin/end, per-draw batch draws; includes the back end's class blocks and the
pending uniform rows, which are written at the packet), `chunk` (plat_gpu_chunk_draw), `chunkb`, `replay`, `conv`
(gx_imm_convert_plan), `cpu`, `bend`; nmap steps `nctx`, `ncls`, `nafter`; `state` (EV_STATE decode); `idle` (the decode
loop between events and its spins).

**Profile, LTO non-retail build, B + gxsplit=1 + gxbprof=60, window ending 481 (battle: 601), net us per frame / calls:**

| Stage | gor_01 | pik_00 | walk | battle |
|---|---|---|---|---|
| emit (packets, class blocks, row flush) | 3421 / 734 | 1938 / 609 | 3784 / 767 | 1458 / 300 |
| ens (state build, dirty) | 1901 / 283 | 1066 / 173 | 2080 / 315 | 2290 / 113 |
| rows (light + uniform blocks) | 1724 / 479 | 1854 / 452 | 1714 / 479 | 627 / 178 |
| vsh (uniform block rebuild) | 1553 / 548 | 1750 / 507 | 1619 / 575 | 635 / 242 |
| chunk (chunk draw) | 1231 / 242 | 1966 / 357 | 1220 / 238 | 588 / 122 |
| route | 1095 / 734 | 938 / 609 | 1149 / 767 | 488 / 311 |
| idle (loop, spins) | 858 | 998 | 942 | 579 |
| disp (GXCopyDisp: frame end) | 762 / 1 | 753 / 1 | 791 / 1 | 548 / 1 |
| conv | 725 / 255 | 1649 / 157 | 1131 / 288 | 386 / 122 |
| ncls / nctx / nafter | 599 / 407 / 23 | 877 / 400 / 32 | 588 / 399 / 23 | 314 / 83 / 13 |
| state (EV_STATE decode) | 569 / 758 | 530 / 805 | 596 / 778 | 245 / 358 |
| imm (EV_IMM rest) | 562 / 209 | 247 / 87 | 609 / 231 | 200 / 63 |
| w_hit / w_begin / w_close / w_nanim (own part) | 343 / 287 / 116 / 168 | 138 / 415 / 169 / 509 | 353 / 280 / 113 / 278 | 71 / 165 / 61 / 215 |
| ens0 + vsh0 + bend | 119 | 118 | 119 | 63 |
| **net sum** | **16472** | **16355** | **17798** | **9527** |

Words written per frame (gor_01): 32.3 K by `emit` (44 per packet: class blocks, layout, rows, packet), 42.4 K by `chunk`
(175 per chunk: the copied chunk); pik_00 14.5 K and 66.0 K.

**Reading.**
- No single stage holds the core-2 time: the per-draw chain (ens + vsh + route + rows + emit) is 9.7 ms in gor_01 for 734
  draws, about 13 us per draw; the chunk draw 5 us per batch. Every stage is already memoized (class interning, `s_urow` row
  dedup, group and record hints, nmapfast row masks); a cut of one stage gives at most 1-3 ms.
- The cost is in state changes, not in draws: `ens0` and `vsh0` (no change) cost under 0.1 us each. A build (`ens`) costs
  6.7 us (gor_01), 6.2 (pik_00), 20 us (battle); a uniform rebuild 2.8-3.5 us.
- So the largest cut is the one that skips the state-change chain for a repeated transition: **prebuilt words per nmap
  part** (CORESPLIT S8 plan item 1): for a native part, the words of w_begin (ens + vsh + route + rows) plus the chunk are
  the same every frame while the part's inputs (class record ids, uniform block id parts, matrix, cull, chunk id) are the
  same. Bound from this profile: the native parts' share of ens + vsh + rows + route + chunk + ncls/nctx (gor_01 229 parts,
  pik_00 313): est. 3-5 ms of 16.5. Not built (the words depend on the back end's "what the GPU holds" state `s_om`,
  `s_vg`; the cache key must include it, or the block must start from a known state).
- Second: **class records for every draw** (the nmap GxClsRec install for list hits and immediate draws): `ens` 1.1-2.3 ms.
- `gxcall` (built, PENDING-CONSOLE probe) would cut most of `chunk` (the copy of 42-66 K words per frame).

**Cut 1: `gxsplitpub=N` (TEMPORARY, default 0).** gxback stores its read index every N events, at the end of each run of
events, and at once while the game waits for a position (before: a sequentially consistent store after every event). Word
output is unchanged by construction (only the hand-off moves).

| Scene | dec B+gxsplit=1 | dec + gxsplitpub=64 | core-0 busy before / after |
|---|---|---|---|
| gor_01 | 17.5 | 17.3 | 20.3 / 20.2 |
| pik_00 | 16.5 | 16.5 | 21.7 / 21.7 |
| walk | 18.9 | 18.9 | 21.2 / 21.2 |
| battle (windows 121-241: battle intro) | 15.2 | 15.6 | 17.6 / 18.0 |

(LTO non-retail, `gx_perf_ab --repeat 2`, direct boot defaults, `gxthreadstats=60` only.) No gain in Azahar (within noise
0.3 ms): Azahar does not model the barrier pair of a store. The console decides (step `SP` with gxsplitpub=0 / 64).

**Gates (dev build of the final code, Azahar):**
- determ B+gxsplit=1 against B+gxsplit=1+gxsplitpub=64: gor_01 6/6, pik_00 6/6, battle 6/6 (shots 185-190), walk 6/6
  (shots 300-305) identical.
- determ B+gxsplit=1 against B+gxsplit=1+gxbprof=60: gor_01 6/6 identical (the profile changes no word).
- `gxsplit=3` mismatches 0: gor_01 (125346 checks), pik_00 (109806), battle (68391), to frame 700.
- GameCube build: no `src/` change.

**Not done:** the prebuilt per-part words, class records for all draws, row dedup beyond `s_urow`, batching of equal-state
parts. Core 2 stays at 16.5-19 ms in the field (Azahar); the target of under 16.7 ms is not reached by this branch.

## S7 result (2026-12-01): what remains on core 0 with `gxsplit=1` (branch `cs_s7`)

Method: Azahar, LTO non-retail build, config B + `gxsplit=1` ("SP"), direct boot, `gx_perf_ab.py --from 120 --to 240`. Ablations use `ablate=` (clean run, no timers). Per-callback ticks come from `gametime=1` with a new Debug-only timer (see below). Ablation deltas are upper bounds: a removed block also removes the draws and state that depend on it.

**New tool (Debug mode only, switch `gametime=1`, no lifecycle entry):** `dispDraw` times each draw callback by address, camera and render mode, and prints `[GAMETIME] cb <key> us <n> calls <n>` every `gxthreadstats` frames (`port3ds/game/gametime.c`, `src/driver/dispdrv.c`, TARGET_PORT only). Off: one load and branch per callback. No game state is read or written.

### Ranking (core-0 ms per frame, SP; busy 20.3-21.9 gor_01, 21.7 pik_00)

| Block | gor_01 | pik_00 | Basis |
|---|---|---|---|
| all draw callbacks (`ablate=cball`) | 16.3 (busy 4.6) | 14.4 (busy 7.3) | ablation |
| `npcDisp` (NPC and paper poses, 13.5 calls on cam 4) | 5.9 abl / 5.2 timer | 1.4 abl / 1.4 timer | ablation, cb timer |
| `mapDispMapObj` | 2.8 abl / 2.4 timer | 7.2 abl / 8.4 timer | ablation, cb timer |
| `mapDispMapGrp` (22 calls) | 3.6 abl / 3.1 timer | - | ablation, cb timer |
| `shadowDisp` (one call, cam 4 mode 9: cylinder shadows) | 3.0 abl / 2.2 timer | 1.2 abl / 1.4 timer | ablation, cb timer |
| `poseeval` (animPoseMain gone: paper draws vanish) | 6.0 | - (walk 5.6) | ablation |
| `mobjDisp` | 1.1 | 1.7 | ablation |
| `marioDisp` + `partyDisp` | 1.2 | 1.2 | cb timer |
| `statusWinDisp` | 0.5 | 0.5 | cb timer |
| `marioMain` logic (rays; `partyMain` 0.9-1.8, `marioMove` 0.7-1.6) | 2.2 (abl 3.5) | 4.2 (partyMain abl 2.2) | timer, ablation |
| `mapDisp` (the game's) | 0.93 | 1.6 | timer |
| `evtmgr` | 0.34 | 0.5 | timer |
| `dispSort` | 0.29 | 0.4 | timer |
| `npcMain`, `mobjMain`, `mapMain`, `psnd` | 0.3, 0.27, 0.23, 0.15 | 0.2-0.3 | timer |

Ablations of `mapDisp`, `npc` and `evtmgr` are not usable: they also remove the draws or crash the frame (busy 44 ms for `evtmgr`). Battle runs were disturbed by host load (base 18.1 ms against 8.5 in S6) and are not ranked.

Reading: core 0 is 75-80 % draw callbacks (16.3 of 20.9 ms in gor_01). Game logic is 4-6 ms. Within the callbacks the largest items are the NPC and paper-pose draw (5-6 ms), the map callbacks (6-7 ms in both field scenes) and the cylinder shadows (2-3 ms). The shadow call alone is 2.2 ms for 8 shadows: each does three passes, each pass about 10 state setters and 3-4 `GXCallDisplayList` calls. Event counts per frame (gor_01): 1764 events, 193 KB ring, 13000 state words written, 529 call events; layout memo hits 0 % (the vertex arrays change with every shape draw).

### Job switches on SP (A/B, min of 2, core-0 busy ms)

| Config | gor_01 | pik_00 |
|---|---|---|
| SP | 20.3 | 21.7 |
| `mapdispjob=1` | 20.3 | 21.4 |
| `mapdispjob=1 jobw1=1` | 20.2 | 21.2 |
| `mapmtxjob=1 jobw1=1` | 20.3 | 21.8 |
| `sortjob=1 jobw1=1` | 20.3 | 21.6 |
| `animprejob=1` (with or without `jobw1`) | 20.6 | 21.7 |
| all five | 20.6 | 21.2 |

Azahar shows at most 0.5 ms (pik_00, `mapdispjob`). `mapDisp` (0.9-1.6 ms) and `dispSort` (0.3-0.4 ms) are small to start with. These switches stay as they are (existing ledger rows); the console decides. determ, SP against SP + all five: pik_00 6/6 and battle 6/6 identical (shots 185-190 after the warp); the gor_01 line was not captured in the log tail.

### Not done, and why

No new identity-safe cut was built. The two candidates from the plan (`sortjob`, `mapmtxjob`) already exist and measure 0 in Azahar. The blocks that hold the ms are GX-state and list-call traffic of the draw callbacks, and cutting them needs one of:
1. **Shadow volumes** (2-3 ms gor_01): one event per shadow instead of 3 passes x about 10 setters and 3-4 list calls (an event kind for "volume pass" on the words side; touches `gx_split.c`, owned by S8).
2. **Paper-pose shape draws** (5-6 ms): the matrix block and the material block per shape draw (173 per frame) as one event with the node matrix and the camera view (`PORT_3DS_CORESPLIT.md` "Downstream of pose evaluation": 2-3 ms movable). Also `gx_split.c`.
3. **Map "format" GX parts** (16 per frame in gor_01, about 1.9 ms): native path for old-format map files (S8 list).
A frame-to-frame ray cache for `shadowDisp` (0.5 ms) and Mario (about 2.8 ms standing only) needs a collision-world version counter that does not exist yet.

Gates: GC build `configure.py --version G8ME01`, `ninja`: 100 % (dispdrv.c changed under TARGET_PORT only). LTO core-0 busy before/after: unchanged (no cut). Console: nothing to push.

## S9 result (2026-12-01): the bound of prebuilt words per nmap part (branch `cs_s9`)

Branch `cs_s9` from `port3ds`. Scope done: the ablation upper bound of ranked cut 1 (S8). The feature is not built; the
numbers below are the reason.

**Ablation (Debug mode, measurement only, picture changes): `ablate=nmapw` and `ablate=nmapwc`** (`ablate.c`; `w_begin` in
`gx_dlcache.c`, `gx_draw_batch_begin` in `gx_draw.c`, `dec_state` / `dec_one` in `gx_split.c`). With gxsplit=1, a batch open
that belongs to a native nmap part (its class mark came just before) and that has run in full once is "warm": its open skips
`ensure_state`, `vsh_state`, the unit and guard checks and the uniform rows. The route bookkeeping still runs. `nmapwc` also
drops the class, context and after marks from frame 700. The state-event decode, the chunk copy and the packet words stay.
This is an upper bound of what a prebuilt block can save, less its replay cost (a key check and a copy of about 44 words per
draw, 32 K words per frame in gor_01).

LTO non-retail build, config B + gxsplit=1, `gx_perf_ab --repeat 2`, `gxthreadstats=60` only. Core-2 decode ms per frame
(A / ablated):

| Scene | nmapw (windows 121-241) | nmapwc (windows 520-640) |
|---|---|---|
| gor_01 | 24.6 / 22.7 (1.9) | 24.8 / 24.4 (0.4, noise) |
| pik_00 | 16.6 / 15.0 (1.6) | 16.6 / 14.0 (2.6) |
| battle | not run | 10.3 / 9.4 (0.9) |

The gor_01 baseline here is 24.6 ms, not the 16.5-19 ms of S8: the host was loaded by other runs, so only the A/B delta
counts. `gxbprof=60` (gor_01, window ending 481, net sum 22.5 ms, loaded host) against `nmapw`: rows 1194 -> 120 us,
vsh 1558 -> 775, emit 1473 -> 1151, ens 1903 -> 1501, chunk 1248 -> 1015; net sum 21.6 ms (about 0.9 ms in the profile,
the profile itself adds noise).

**Decision.** The bound is above 0.5 ms (1.6-2.6 ms of decode in pik_00, 1.9 in gor_01 with nmapw), so the rule allows a
build. It is not built in this branch, for three reasons:
- The bound is optimistic: it keeps no replay cost, and it leaves the route bookkeeping and the matrix-keyed group in
  place, which a cache hit must also repeat. A realistic gain is 1-1.5 ms. That brings core 2 from 16.5-19 ms to about
  15-17.5 ms: the target of 16.7 ms is not safe from this cut alone.
- The words depend on the back end's held state (`s_om`, `s_vg` in `plat/gpu.c`: held class ids, pending uniform rows,
  light and constant ids, sequence numbers, stereo variant). A cache keyed by (part inputs, held-state signature) must
  also repeat the side effects (pending-row marks, held ids, group counts). The part sequence repeats from frame to frame, so
  the key can be the pair (previous held signature, this part's record ids and matrix id); this needs a frame-list capture
  and replay layer inside `plat/gpu.c` with a determ proof of identical words. That is a design step of its own.
- Cheaper cuts inside the same chain may come first: `rows` (1.2 ms) and `vsh` (1.6 ms) are the largest parts of the bound.
  A class-keyed skip of the uniform-block rebuild would take most of them without a word cache.

**Not done / next:** the switch `nmapwords` and its ledger row (not added: nothing new behaves differently when off; the
ablation is a Debug tool under the Debug-mode master switch). Gates not run for the same reason: the ablation off changes
no word (one load and branch per site).

## S10 result (2026-12-02): class-keyed skip of `rows` and `vsh` (branch `cs_s10`): bound is real, the cut is not safe to build

Branch `cs_s10` from `port3ds`. Scope done: the ablation bound and a census of what a skip could remove. The feature is not
built; no switch and no ledger row (nothing behaves differently when off).

**New Debug tool `ablate=nmapvr`** (`ablate.c`, `gx_draw_batch_begin`): like `nmapw`, but ens and the checks still run; only
`vsh_state` and the uniform rows are skipped for a warm native part. Picture changes (measurement only).

LTO non-retail, B + gxsplit=1, `gx_perf_ab --repeat 2`, windows 121-241, core-2 dec ms (A / nmapvr):
gor_01 21.1 / 19.7 (1.4), pik_00 16.6 / 15.0 (1.6). Host loaded (as S9): read the delta only.

**Census (gor_01, LTO, gxbprof=60, per frame):** `vsh_state_dirty` rebuilds 536; the rebuild changed the published block in
463 (86 %), left it equal in 68; only 73 rebuilds are caused by a class install alone (no clip or texture-row dirty bit).
Batch opens 248; opens whose uniform block id equals the one the back end holds (no rows to write) 32. Class installs:
78 `same`, 150 `installed`.

**Reading.** The bound of 1.4-1.6 ms removes work whose result is needed: nearly every rebuild changes the block (a new
matrix per part, texture rows), so the rows words differ from what the GPU holds and must still be written. A skip keyed
on "inputs equal to the last rebuild for the same held state" can only remove the redundant part: 68 rebuilds at about
2.8 us (0.2 ms) and 32 row calls (under 0.1 ms) per frame, below the 0.5 ms rule. The rest needs the content of the block
for a part to be known without a rebuild: the prebuilt-words cache of S9 (key: previous held block, record ids, matrix
id), with its own replay cost and a block id that is stable across frames (ids are new on every change today). That is
the design step S9 named; it is not a class-keyed skip. Gates not run (no code path changed when the ablation is off).
Core 2 stays at 16.5-19 ms in the field.

## S11 result (2026-12-02): shadow volumes as one event (branch `cs_s11`, switch `gxmacro`)

Branch `cs_s11` from `port3ds`. Built: switch `gxmacro=1` (TEMPORARY, default 0, ledger row in PORT_3DS_SWITCHES.md; needs
gxsplit and nmap=1). Azahar only; the console decides.

**Bound first (Debug `ablate=shvol`: the volume passes of `cylinderShadowDraw` left out; `shvols`: setters left out, list
calls kept). LTO, B + gxsplit=1, `gx_perf_ab --repeat 2`, windows 121-241, ms (A / ablated):**

| Scene | core-0 busy shvol | core-2 dec shvol | busy shvols | dec shvols |
|---|---|---|---|---|
| gor_01 | 23.3 / 17.9 (5.4) | 20.8 / 16.0 (4.8) | 25.3 / 26.4 (noise) | 22.1 / 21.8 (0.3) |
| pik_00 | 21.2 / 20.3 (0.9) | 16.6 / 15.6 (1.0) | 21.2 / 21.1 | 16.6 / 16.2 (0.4) |

Above 0.5 ms, so built. The setters cost nothing on core 0 (gxfifo fast path); the cost is the list calls. gxbprof and the
`gxsplit` line (gor_01, A): the shadow lists are not cache hits. 162 vertex events per frame (the game side decodes the
list into a GxVertex array and copies it into the ring, 437 KB of the 635 KB per frame, which is more than the 512 KB
ring), 63 `w_hit` events, 57 state events.

**What was built.** `port3ds/include/port3ds/gx_macro.h` (game-agnostic), `gx_split.c` (`gx_macro_*`, `w_macro`),
`gx_ret.c` (`gx_ret_state_delta`), `src/driver/shadowdrv.c` under TARGET_PORT (`cylinderShadowDraw`: the three passes'
constant setters as bake functions, the variant of each shadow, play or record). A macro is three passes; the constant state
of each is baked once (the nmap bake), the inputs are the matrix, TEV colour 0 and material colour 0. The first shadow of
each of the 7 shapes (variants: cube, no decay, skipped, decay with or without inner and outer top) in a loop of
`cylinderShadowDraw` is drawn the old way and its ring entries are recorded (state events replaced by pass markers). Every
other shadow writes one call event (matrix, two colours, macro, template). gxback applies each pass's state to its copy
(delta compare and store, dirty classes and version bumps as `gx_ret_apply`: once per changed pass) and decodes the
recorded events between them. The game side applies the same states to `gx` with no marks and no dirty bits and sets the
versions of the last state event; the next state event finds nothing. Not recorded or played (old way): offscreen camera,
display list recording, bbox, gxsplit off, a sync / by-reference / direct-route event inside the recording, a bake refused.
The batch open at the end of a shadow is closed at the start of the next one (the next list call would do it).

**A/B (LTO non-retail, B + gxsplit=1 against + gxmacro=1, `--repeat 2`, ms):**

| Scene | core-0 busy | core-2 dec |
|---|---|---|
| gor_01 | 23.2 / 18.2 (-5.0) | 20.8 / 18.7 (-2.1) |
| pik_00 | 21.1 / 20.5 (-0.6) | 16.6 / 16.6 (0) |
| battle | 22.8 / 22.8 (0; few shadows) | 25.6 / 25.5 |

Host loaded (A of gor_01 was 25.3 in another run): read the deltas. gxbprof=60 gor_01 (net us per frame, B -> macro):
sum 17474 -> 15747; `verts` 3089 us / 162 calls gone (the replayed draws are charged to `rows`, `emit` and the macro's
function: rows 1057 -> 1700, emit 2895 -> 3289, fn `w_macro` 367 us / 17 per frame); `w_hit` 63 -> 21 per frame; events per
frame 1712 -> 1475; ring bytes 635 KB -> 178 KB; ring-full waits 3 -> 0 per frame; 17-18 plays and 2 recordings per frame.
Core 2 gains 2 ms because the ring copy and the game-side decode of the vertex arrays go; the draws themselves still run
there.

**Gates (dev build, Azahar):** determ B+gxsplit=1 against + gxmacro=1: gor_01 6/6, pik_00 6/6, battle 6/6 identical (shots
185-190). `gxsplit=3` with gxmacro=1, to frame 541: gor_01 305629 checks, pik_00 493541 checks, mismatches 1 in each, the same
single mismatch the base build shows without gxmacro (frame 1, state byte 4958, before any shadow; checked on the same build
with gxmacro off); the macro adds none. The GameCube build: the `src/` change is all under `#ifdef TARGET_PORT` (not
built here: no disc images in the worktree). Words are identical in steady state by construction (the same events,
replayed); the check is the picture (determ) and the state compare. Not done: gxdump / GPU command diff.

**Not reached.** gor_01 core 0 on the console was 32-38 ms: about 5 Azahar ms is 2 ms console at the 2.4 ratio, so core 0
stays above 33 ms from this cut alone; core 2 gains about 2 Azahar ms.

## S12 result (2026-12-02): paper-pose shape draws (branch `cs_s12`, switch `gxmtxev`): the one-event design does not hold

Branch `cs_s12` from `port3ds` (with split3fix merged). Azahar only, LTO non-retail, B + gxsplit=1 ("SP"), gor_01, windows 121-241,
`gx_perf_ab --repeat 2`. Result: the cut that was built (matrix block as one event) gives no gain. Nothing else was built.

**Draw path.** `dispProc` -> `renderProc` (`src/driver/animdrv.c`), once per shape draw (211 per frame in gor_01: 165 through GX
fan loops, 46 native). Per draw: node matrix push, matrix block (MTXConcat, MTXInvXpose, two loads), material block (light,
texture, last-stage blend and fog, TEV), vertex layout (memo), then nanim or the fan loops.

**Bounds (new Debug ablations `ablate=pc_light,pc_tex,pc_blend,pc_tev,pc_ptype,pc_layout,pc_fan`; core-0 busy / core-2 dec, ms,
base 25.3 / 22.1; the host was loaded, read the deltas; they overlap, because a removed block also removes state changes):**
pc_mat 16.9 / 15.5 (-8.4 / -6.6), pc_mtx 20.6 / 17.4 (-4.7 / -4.7), pc_light 22.2 / 20.1, pc_tex 18.6 / 16.5, pc_blend 24.4 / 21.4,
pc_tev 19.6 / 18.2, pc_fan 18.9 / 14.0, pc_ptype and pc_layout 0, poseeval (all 173 paper draws) 14.8 / 12.9 (-10.5 / -9.2).

**Where core 0 goes (`posecnt=1` timers, inflated, per frame):** renderProc 11.9 ms for 211 draws: matrix block 2.1, material 5.7
(texture 1.6, light 1.3, TEV 0.9, blend and fog 0.4), layout 0.7, nanim checks and nobj 1.0, fan loops 0.4, node push 1.1; about
3.6 ms is left over (the state and immediate events, written lazily at the next GX call). There is no single block: the cost is
about 45 us (Azahar) of small game-side computations per draw. The setters themselves are cheap (gxfifo). Core 2 for these
draws is the per-draw chain (ens, vsh, route, rows, emit, about 53 us per draw), which a game-side event does not touch.
`gxsplitstat` timers (new, game thread): state events 750-950 per frame, immediate events 200 per frame.

**Why the macro of S11 does not fit.** The recorded draws of a macro are the same every use. A paper draw's immediate event
carries copies of the pose's position and normal arrays (spans), which change every frame; the material block reads lights,
camera, texture animation and pose flags, so a baked material delta needs a key of all of them (not safe to prove by determ
alone). The matrix block is the one clean input set (view, model).

**Built: `gxmtxev=1`** (TEMPORARY, default 0, ledger row). `gx_macro_mtxcat` (`gx_macro.h`, `gx_split.c`): one call event with
the view and the model (24 words); gxback computes position matrix 0 and normal matrix 0 with the same functions and writes
them to its state (xf version, clip class, state version as two loads do). The game side sets its copy to a pattern no later
load equals. `gxsplit=3` computes the real values for the state compare. Known difference: a singular normal matrix leaves
the old one (the old code loaded stack garbage; the draw is empty).

**A/B (LTO, ms, core-0 busy / core-2 dec, SP / SP+gxmtxev=1):** gor_01 23.5 / 20.9 against 24.4 / 21.7; pik_00 21.3 / 16.6
against 21.2 / 16.8; walk 25.5 / 21.7 against 25.3 / 22.2. No gain on core 0 (the event costs what the compute saves in Azahar)
and core 2 gains nothing from it. battle: the LTO build faults in Azahar (unmapped Read32 0x3F800000, 550 lines) in A and B and in
the pre-edit base build, so it is not measured (pre-existing, not chased).

**Gates run:** determ SP against SP+gxmtxev=1: gor_01, pik_00, battle (shots 185-190), walk (300-305): 6 of 6 identical each.
**Not run:** gxmacro=1 combined, gxsplit=3, gxbprof before and after, the GameCube build (the `src/` change is macros and
TARGET_PORT code; not built here). Not worth running: the switch does not help.

**Recommendation.** Remove `gxmtxev` (or leave off). The paper-pose cost is spread over per-draw game code; the only cuts left

**Removed (branch `cs_s12b`):** `gxmtxev` and `gx_macro_mtxcat` are deleted (no gain: A/B equal). The ablation tokens and the posecnt and gxsplitstat timers stay (Debug only).
are many small memos (light for paper lights, texture key) of about 1 ms each, or the prebuilt-words cache of S9 for core 2.

## Note 2026-12-03: core 2 split

The decode thread (gxback) cannot be run twice over halves of the ring with identical words: see docs/PORT_3DS_60FPS_PATH.md, "Core 2 split (2026-12-03)". Built instead: switch `c2par` (the nanim vertex conversion on a worker on core 1), and a console A/B of `gpucore=1`, in `console_session/c2split.json`.
