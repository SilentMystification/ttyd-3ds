# Switch ledger (2026-11-30)

The record that docs/AGENT_RULES.md, "Switch lifecycle", asks for: every switch the port reads, with where it is read, its
default, its kind, the evidence so far, and its removal verdict. Read-only audit of branch `port3ds` at `91068404` (merge of
`pacing`); no build, no emulator, no console run was made for it.

Rule (owner, 2026-11-30): every A/B switch is temporary. Azahar is a sanity check only (it runs, the picture is identical,
the rough size of the effect). The console decides every A/B. The winning path stays as plain code with no switch; the
losing path and its code are deleted, its `=2` verify mode too. User options and Debug-mode tools stay.

## How the list was made

- `grep` of `plat_switch_int`, `plat_switch_has`, `plat_switch_value` in `port3ds/`, `src/`, `libs/` (230 call sites), of
  the test helpers `tst_sw_int/has/value` (`port3ds/game/test_*.c`, `port3ds/gcdebug/gcdebug.c`), of qtmbench's own
  `sw_int/has/value` (`libs/ctr-devkit/qtmbench/source/main.c`), and of `raw_value`/`scan` in `port3ds/plat/switches.c`.
  Keys built at run time are listed too (`marioat2..N`, `shotat`/`fxshots`/`btlshots` through `shot_list`).
- 253 distinct literal names (252 plus `pacing`), plus 7 built keys and master switches = 260 rows. 11 of them belong to qtmbench (a separate
  CIA), 1 (`stopframe`) only to the GameCube debug DOL.
- Options (`plat_opt_get`, `options.txt`) are listed in their own table (kind U). No option aliases an A/B switch.
- Evidence comes from docs/PORT_3DS_GX_PERF.md, PORT_3DS_GX_NATIVE.md, PORT_3DS_NATIVE_RENDER.md, PORT_3DS_TESTING.md,
  PORT_3DS_60FPS.md, PORT_3DS_JOBS.md, PORT_3DS_GAMEPAR.md, PORT_3DS_AUDIO.md, PORT_3DS_QTM.md, PORT_3DS_CONSOLE_RUNBOOK.md,
  docs/console_pulls/20261130*, docs/handoffs/*, and git history. "Added" is the first commit whose diff adds the quoted name.

## Stage 1 status (2026-12-03)

Owner go of 2026-12-03 (docs/PORT_3DS_PICA_RENDER_DESIGN.md, "Owner decisions", stage 1). Branch `stage1`.

- Removed (the on path is plain code, the switch read is gone): `tex16`, `vramtable`, `texqtm`, `gxsplitref` (only the Debug `=2` check is read), `gxmacro`, `nmapcov` (constant 2), `npaper`.
- SP is the default: `gxone gxchunk gximmfl nmap nanim nspr gxfifo nmapfast npcmemo hitfast gxsubmit gxsplit` default to 1 through `plat_path_sp()` (switches.c). The internal switch `gxpath=d` sets all of those defaults to 0 (the old D path, for comparison). A named switch still overrides its own default (`nmap=2` and the other verify modes work as before). The D path code is not deleted: it is the reference of the verify modes and the fallback for a console without core 2.
- Kept as switches: `vshslim` (wins on D, loses on SP), `texetc1`, `stereo`, `vsync`, `logsd`, all Debug, stat and ablate switches.
- Tools: the `hw_baseline.py` configs are relative to the old D path now (each gets `gxpath=d`); `SP` is `""`, `B` is `gxsplit=0`.

## Keys

Kind:

| Kind | Meaning | Verdict |
|---|---|---|
| A | A/B experiment (a code path behind the switch) | REMOVE-KEEP, REMOVE-DELETE or PENDING-CONSOLE |
| Ap | Parameter of an A switch (a size, a count, a core): it becomes a constant when its parent's verdict is final, or goes with the parent | follows the parent |
| U | User option in the options menu | KEEP |
| D | Debug-mode tool: stats, logs, probes, verify-only switches, bisect aids | KEEP (a D switch whose only code is a deleted path goes with it) |
| T | Test harness input (warps, scripts, shots, crash and hang tests) | KEEP |

Verdict:

| Verdict | Meaning |
|---|---|
| REMOVE-KEEP | Decided (owner decision or console result). Delete the switch, keep the on path as plain code, delete the off path and the `=2` verify |
| REMOVE-DELETE | Decided (console result). Delete the switch and its code |
| PENDING-CONSOLE | Needs a console A/B. The "lean" column says which way the Azahar sanity evidence points; it decides nothing |
| KEEP | U, D, T |

Facts used (console, New 3DS, 2026-11-30, build #745 `457015be`, docs/console_pulls/20261130_baseline):

- gor_01: D 17.3 ms frame, core 0 9.2 ms, render 5.1 ms. K (`gxone=1 gxchunk=1`) 17.5 / 11.7 / 2.6: K costs about +2.5 ms on core 0
  (11.9 vs 9.4 in the window means; 11.7 vs 9.2 in baseline.md) for -2.3 ms render, frame not better. pik_00 D 17.2 / 9.0 / 3.8.
- C3 (`gxthread=2 gxpipeline=1`) hangs the GPU on the console in gor_01 (frame 856) and pik_00 (frame 835). Owner-questions 15
  answered: do not flip `gxthread=2`.
- Azahar's timing overstates CPU cost about 2.4x against the console; Azahar ms are ratios only.
- qtmbench (docs/console_pulls/20261130_qtmbench): the PICA reads textures, vertices, indices and command lists from QTM; GPU data
  in linear memory slows the CPU 1.3-1.9x; `svcStoreProcessDataCache` 24 us against 1.0-2.1 ms for a 2 MB flush; memory fill
  into linear or QTM gives wrong pixels; GPU-write then CPU invalidate read 100 % stale (test or sequence wrong).
- Owner decisions: `gxbatch=1 gxstatecache=1` defaults (2026-11-24, GX_PERF.md "Core-2 round 2: results"); "Defaults on, exact
  textures" (2026-11-27, GX_PERF.md section of that name): `gxdirty gxdirect gximmdirect gxsdl gxrecfuse gxreclgroup texasync
  texfast` on and `tex16=0`; native renderers (2026-11-28): identity rule for nanim/nspr, native items take the shader path
  from frame 1.

## Commands

Shorthands used in the A table. Scenes `S4` = `gor_01,pik_00,usu_00,battle`; `S3` = `gor_01,pik_00,battle`.

| Name | Command |
|---|---|
| `DAB(a;b)` | Azahar identity: `tools/port3ds/determ_ab.py --a "a" --b "b" --scenes S4` (shots 780-785, byte for byte) |
| `PAB(a;b)` | Azahar magnitude: `tools/port3ds/gx_perf_ab.py --repeat 2 --scenes S4 --a "a" --b "b"` |
| `HWB(cfgs)` | Console timing (owner-gated): `N3DS_IP=192.168.8.221 tools/port3ds/hw_baseline.py --scenes S3 --configs cfgs` (3 windows from frame 781: frame, core-0 busy, render) |
| `+name="..."` | A config to add to `CONFIGS` in `tools/port3ds/hw_baseline.py` before the run (not done here: doc-only scope) |
| `CDET(a;b)` | Console identity: for X in a, b: `$D restart "fastboot map=gor_01 story=30 determ shots=1 shotfrom=780 shotmax=10 X livelog"`, `python3 tools/port3ds/run_hw.py --no-send --until "shot shots/00789.ppm" --timeout 300`, `$D files get @/shots/*.ppm -o build/hw-determ/<switch>/<a or b>/`; shots 780-785 of A and B byte for byte (determ_ab.py's compare). `$D` as in the runbook, section 0 |
| `LOADP(cfg)` | Console load cost: `$D restart "fastboot map=gor_01 story=30 loadprof gxthreadstats=60 cfg livelog"`, `run_hw.py --no-send --until "[LOADPROF]" --timeout 300`; compare the `[LOADPROF]` line and the worst frame after the warp against the same run without cfg |
| `AUD(cfg)` | Console audio: `$D restart "fastboot map=gor_01 story=30 ndspstats=10 audiostats=1 wavdump=60 cfg livelog"`; `[NDSPV]` and `audio:` lines, `audio.wav` through `files get` and the PORT_3DS_AUDIO.md compare (`tools/port3ds/audio_compare.py`) |

Existing hw_baseline configs (`hw_baseline.py --configs list`): `D K I g1 kg1 parD allD old noqtm recheap vramtex gpustore
gpuclean gpuplace gpuplacek gpuall efb608` and the group configs below. Done (branch consolecfg): `gpucore1`, `par`,
`all` were rebased on D as `g1`, `parD`, `allD` (the old names are aliases of the new); `C3` and the hazard mechanism
(`"hazard": true`, `--with-hazard`) were deleted with the record path (R2). The `+name`
configs of the table below are in `CONFIGS` now (as is `efb608`).

Proposed group configs (one console pair settles a group when the group result is clear; if the group gain or loss is
mixed, split it):

| Config | Switches | Group lean |
|---|---|---|
| `+front0` | `gxfogcache=0 gxunlit=0 gxstatedelta=0 gxurow=0 gxmerge=0 gxflushrender=0` | KEEP all (D faster or equal: remove the switches, keep on) |
| `+vsh0` | `gxvshlit=0 gxvshtg=0 gxvshbbox=0 gxvshs16=0 gxvshimm=0` | KEEP all |
| `+gxvsh0` | `gxvsh=0` | KEEP |
| `+trust0` | `gxtrust=0 textrust=0` (textrust=0 also turns texasync off) | KEEP |
| `+copy0` | `copyfull=0 copyevict=0` | KEEP |
| `+lean1` | `gxstatever=1 gxstatededup=1` | DELETE both (B not faster: delete) |
| `+sync1` | `gpusyncall=1` | DELETE |

## A and Ap switches

Columns: Read at (file:line of the first read), Def (default), Added, Evidence (Az = Azahar, Con = console), Verdict, lean
(PENDING only), Azahar sanity, Console decides, Hot (the cached flag is tested per call or per draw).

### GX front end (`port3ds/game/gx/`)

| Switch | Read at | Def | Kind | Does | Added | Evidence | Verdict | Azahar sanity | Console decides | Hot |
|---|---|---|---|---|---|---|---|---|---|---|
| `gxdirty` | - (gx_draw.c `gx_opts_init` sets `gx_opt_dirty` 1, or 2 under `gxone=2`) | 1 | A | setters return early on unchanged values, only dirty state classes rebuilt; 2 verify | 7c407f5b 11-24 | Az identity gates (GX_PERF "gxdirty remaining gates", 11-26 gates); owner 11-27 on; Con D runs with it; R1 Az old/new build, defaults: 24/24 shots identical (gor_01 pik_00 battle aaa_00) on base 333c6372, 18/18 (gor_01 battle aaa_00) on base 815e01e3 (rebased since), where pik_00 shots fail in both builds (`no linear memory`) | **REMOVED 0727eecb (R1)**: the on path is plain code; the full-rebuild path and the `gxstatever` snapshot it used are deleted; the verify runs only as `gxone=2`'s | - | none (owner); `old` row of D2 shows the set | was: setters, `build_state`, `vsh_state` per draw |
| `gximmdirect` | - | 1 | A | GXEnd converts a shader-path draw straight into the ring, no GxVertex; 2 verify | df0a3544 11-26 | Az identity (stage 4); about neutral at gxthread=0; owner 11-27; R1 Az old/new build, defaults: 24/24 shots identical (gor_01 pik_00 battle aaa_00) on base 333c6372, 18/18 (gor_01 battle aaa_00) on base 815e01e3 (rebased since), where pik_00 shots fail in both builds (`no linear memory`) | **REMOVED 0727eecb (R1)**: on path plain code; `=2` (`gx_imm_verify`, the record's vertex-state hash) and the `gxonehop`/`gxone` lines that forced it deleted | - | none (owner) | was: `GXEnd`, `draw_from_reader`, `imm_direct` per primitive |
| `gxstatever` | gx_draw.c `gx_opts_init` | 0 | A | matrix loads do not bump the state version (its unchanged-state skip of the build worked only with `gxdirty=0` and went in R1) | 2a1dd421 11-22 | Az: fewer rebuilds, no time saved (GX_PERF.md 262); GX_NATIVE.md section 5 lists it obsolete | PENDING-CONSOLE, lean DELETE | `DAB(;gxstatever=1)`, `PAB(;gxstatever=1)` | `HWB(D,lean1)` | yes: `touch_xf` per matrix load |
| `gxfogcache` | gx_draw.c:112 | 1 | A | fog LUT rebuilt only on a parameter change, sent by id | 2a1dd421 11-22 | Az identity (GX_PERF.md 1025) | PENDING-CONSOLE, lean KEEP | `DAB(gxfogcache=0;)` | `HWB(D,front0)` | no (`build_fog` on change) |
| `gxfogramp` | gx_draw.c:113 | 1 | A | fog through a ramp texture on eye depth (fog start far below a far plane) | dd961394 11-26 | correctness fix; no A/B record found | PENDING-CONSOLE, lean KEEP | `DAB(gxfogramp=0;)` (expect differences: 0 is the old fog) | `CDET(gxfogramp=0;)` by eye; no timing needed | no |
| `gxunlit` | gx_draw.c:114 | 1 | A | unlit channels skip `channel_color` and the eye normal (CPU path) | 2a1dd421 11-22 | Az identity (GX_PERF.md 1026) | PENDING-CONSOLE, lean KEEP | `DAB(gxunlit=0;)` | `HWB(D,front0)` | yes: `transform()` per CPU vertex |
| `gxvshimm` | gx_draw.c:115 | 1 | A | immediate draws and decoded lists may take the shader path | 45850616 11-22 | Az identity, default since round 2 (GX_PERF.md 411-417) | PENDING-CONSOLE, lean KEEP | `DAB(gxvshimm=0;)` | `HWB(D,vsh0)` | yes: `gx_draw_imm_route` per immediate draw |
| `gxvshbbox` | gx_draw.c:116 | 1 | A | an armed-bbox draw stays on the shader, box from `xf_position`; 2 verify | 499f6eb6 11-22 | Az eki_00 50 -> 33 ms (GX_PERF.md 470); doc line 461 still says default 0 (stale) | PENDING-CONSOLE, lean KEEP | `DAB(gxvshbbox=0;)` plus eki_00 | `HWB(D,vsh0)` | per armed draw (rare) |
| `gxbbox` | gx_draw.c:1711 | exact | A | bbox alternatives `cache`, `hull`, `corners` | 2a1d583d 11-23 | Az: no cached list took any of the three paths in any scene (60FPS.md 239) | PENDING-CONSOLE, lean DELETE | none can show it (no sample) | none can show it: owner call proposed (delete the three alternatives) | per armed draw |
| `gxvshlit` | gx_draw.c:118 | 1 | A | colour channel 0 lit in the shader | 499f6eb6 11-22 | Az usu_00 235 -> 102 ms, identity (GX_PERF.md 468) | PENDING-CONSOLE, lean KEEP | `DAB(gxvshlit=0;)` | `HWB(D,vsh0)` | per draw (`vsh_light_block`) |
| `gxvshtg` | gx_draw.c:119 | 1 | A | texgen from position/normal and MTX3x4 in the shader | 499f6eb6 11-22 | Az pik_00 172 -> 140 ms, identity (GX_PERF.md 469) | PENDING-CONSOLE, lean KEEP | `DAB(gxvshtg=0;)` | `HWB(D,vsh0)` | yes: `vsh_prepare`, `assign_units` per draw |
| `gxfifo` | gx_draw.c:141 | 0 | A | 36 hot setters compare packed arguments, one mode word; 2 verify | 56f59f76 11-27 | Az: 1 against 0 C1 -2.1..-3.1 ms, K -1.2..-2.9; but 0 costs +1.0..+1.2 ms against the base build (open); identity 24/24, gw_diff 160/160 | **DEFAULT ON since stage 1 (2026-12-03)**: SP is the default path; the switch default is 1, `gxpath=d` brings the D path back for comparison; the `=2` verify modes stay. Was: PENDING-CONSOLE, lean KEEP; measure after batch R2 (the record path changes the setter layout) | `DAB(;gxfifo=1)`, `PAB(;gxfifo=1)` | `+fifo="gxfifo=1"`, `HWB(D,fifo)`; also K + fifo if K stays | yes: dispatch in 36 setters (`gx_rec_fast.fifo`) |
| `gxsplit` | gx_split.c `gx_split_ring_init` (from `gx_opts_init`) | 0 | A | **TEMPORARY** (core split S4-S6, docs/PORT_3DS_CORESPLIT.md). 1 (S6, branch `cs_s6`): the decode runs on the `gxback` thread (core 2, 0x2F) from a 512 KB ring (`gx split ring` placement, heap); the game waits only at fences (draw sync read, GXDrawDone, bbox, peek, GXInit, memory release, dlcache/nmap frees), at GXCopyDisp, and for oversize draws sent by reference; list hits, batch opens and nanim draws are asynchronous (batch runs formed at the frame end from the words side's results; a refused open drawn member by member at the close; the nanim CPU fallback drawn by the words side); `gxthread   split frame N:` line (core-2 busy, waits); falls back to 2 without core 2. 2: GX events through a bounded 256 KB ring, decoded inline on the game thread: immediate draws (gximmfl path), GXCopyTex, GXCopyDisp; S5 (`cs_s5`): every draw (list hits, batches, gx_draw_vertices, nanim, nmap context/classes/after, the imm CPU path; indexed arrays copied as spans). Debug `gxsplitabl` bits 16 (draws not decoded from frame 800, answers "drawn") and 32 (state events not decoded either) measure the game side alone, 1 (no state event work), 4 (runs written, words not copied), 128 (no immediate event), 256 (call events: words written, no entry); Debug `gxsplitstat=1` counts state words copied and differing per GxState region (S5b); the words side reads only the events' state copy (`gx_split_w`, `GXW`, `GXWD`); 3: as 2 plus a state compare at every draw event (`gxsplit check` lines, mismatches in the `gxsplit frame` line). | branch `cs_s4` 12-01 | Az 12-01 on B: DAB gor_01 pik_00 battle 18/18 identical; `gxchunk=2 gximmfl=2` + gxsplit=2 differ 0; gxsplit=3 gor_01 pik_00 battle pause usu_00 0 mismatches; PAB busy +2.5 / +1.5 / +0.7 / +2.9 ms (gor_01 / pik_00 / battle / walk) | **DEFAULT ON since stage 1 (2026-12-03)**: SP is the default path; the switch default is 1, `gxpath=d` brings the D path back for comparison; the `=2` verify modes stay. Was: PENDING (not a console A/B yet: S6 `gxsplit=1` thread is the measured form; =2 and =3 are its proof and go with the S6 decision) | `DAB(B;B gxsplit=2)`, `gxsplit=3` run | with S6 (`SP` config) | yes: `gx_wp`/`GXWD` indirection in the words side, matrix and texture slot marks in the setters |
| `gxsplitspin` | gx_split.c `gx_split_ring_init` | 4096 | A | **TEMPORARY** (with gxsplit=1): polls of the other thread's ring index before a wait sleeps (game thread) or the gxback thread sleeps; 0 sleeps at once | branch `cs_s6` 12-01 | Az: not varied | PENDING-CONSOLE (spin against sleep on real cores, CORESPLIT section 5 item 3) | none (console only) | `SP` with gxsplitspin=0 / 4096 / 16384 (goes with the gxsplit decision) | per wait (a few per frame) |
| `gxsplitpub` | gx_split.c `gx_split_ring_init` | 0 | A | **TEMPORARY** (core split S8, with gxsplit=1): the gxback thread stores its read index every N events (and at the end of each run of events, and at once while the game thread waits for a position) instead of after every event; 0/1 = after every event (the S6 code). Words written are the same by construction (only the hand-off changes) | branch `cs_s8` 12-01 | see docs/PORT_3DS_CORESPLIT.md "S8 result" | PENDING-CONSOLE (a store is a barrier pair on the console; Azahar does not model it) | `PAB(B gxsplit=1;B gxsplit=1 gxsplitpub=64)` | `SP` with gxsplitpub=0 / 64 (goes with the gxsplit decision) | per event on gxback |
| `gxsplitref` | gx_split.c `gx_split_ring_init` | 0 | A | **TEMPORARY** (with gxsplit=1): vertex events of kept arrays carry a pointer instead of a copy: the decoded `GxVertex` arrays of display-list primitives that are not in the display-list cache (shadow volume lists: port opcodes / raw primitives) are kept by a memo in gx_pipe.c (validated on core 0 by state words, a hash of the list bytes and of the array elements read), and full-record cache entries replayed on the game side. Replacing an array waits for the words side (`gx_split_fence`), so core 2 never reads a freed array. 2 (Debug): the event carries a hash gxback checks, and every hit is decoded again and compared (`gxsplit ref per frame` line, mismatches expected 0). Pixels and game state are the same by construction | branch `ringref` 12-02 | Az: ring 618 -> 187 KB per frame, mode 2 mismatches 0; clean timing and identity not run (docs/PORT_3DS_60FPS_PATH.md "Ring by reference") | **REMOVED stage 1 (2026-12-03, owner go; console gor_01: SP + tex16 + vramtable + texqtm + gxmacro 26.8 fps against D 21.3)**: plain code: by reference always; only the Debug `gxsplitref=2` hash check is still read. Was: PENDING-CONSOLE (core-0 busy, ring KB) | `SPTQR` (step SPX of next_after_1202.json) | `SP` + tex16 + vramtable + texqtm with gxsplitref=1 | per list primitive (shadow volumes) |
| `gxmacro` | gx_split.c `gx_macro_enabled` | 0 | A | **TEMPORARY** (core split S11, with gxsplit and nmap=1): the cylinder shadow volumes (three passes of state and list calls each) as one call event per shadow: the first shadow of a shape in a loop is drawn the old way and recorded, the others send the matrix and two colours and gxback replays the recorded draws between the passes' baked states (`port3ds/gx_macro.h`, `shadowdrv.c` under TARGET_PORT). Debug `ablate=shvol` / `shvols` are the bounds. | branch `cs_s11` 12-02 | see docs/PORT_3DS_CORESPLIT.md "S11 result" | **REMOVED stage 1 (2026-12-03, owner go; console gor_01: SP + tex16 + vramtable + texqtm + gxmacro 26.8 fps against D 21.3)**: plain code: on whenever `gxsplit` and `nmap` are on. Was: PENDING-CONSOLE | `PAB(SP;SP gxmacro=1)`, `DAB(SP;SP gxmacro=1)` | `SP` with gxmacro=0 / 1 | per shadow on core 0 |
| `gxsdl` | - | 1 | A | decoded leading state calls of a missed list kept (no LEB128 decode next time) | 1ea83607 11-26 | Az identity; owner 11-27 on; R1 Az old/new build, defaults: 24/24 shots identical (gor_01 pik_00 battle aaa_00) on base 333c6372, 18/18 (gor_01 battle aaa_00) on base 815e01e3 (rebased since), where pik_00 shots fail in both builds (`no linear memory`) | **REMOVED 0727eecb (R1)**: `gx_sdl_run` always runs | - | none (owner) | was: `gx_call_list` per list call |
| `gxstatecache` | gx_frame.c `gx_frame_init` (`=2` only) | 1 | A | compiled TEV setups kept and reused; 2 verify | 3e9f1ac7 11-24 | Az -5..-8 % busy, identity; owner 11-24 on; R1 Az old/new build, defaults: 24/24 shots identical (gor_01 pik_00 battle aaa_00) on base 333c6372, 18/18 (gor_01 battle aaa_00) on base 815e01e3 (rebased since), where pik_00 shots fail in both builds (`no linear memory`) | **REMOVED 0727eecb (R1)**: the TEV memo always runs; only `gxstatecache=2` (verify, Debug mode) is still read, until gxlobj and nmap are decided | - | none (owner) | was: per TEV build (`build_tev`) |
| `gxstatededup` | gx_frame.c `gx_frame_init` | 0 | A | a state call already in force returns early (table) | 4e2e2bcf 11-24 | Az loss +11..+14 % core-0 busy (TESTING.md 212, 60FPS.md 208); blocks nmap and gxfifo | PENDING-CONSOLE, lean DELETE | `PAB(;gxstatededup=1)` | `HWB(D,lean1)` | yes: `rec()` in every setter, `load_tex_obj_body`, `GXLoadTlut`, `GXProject` |
| `gxonehop` | gpu.c:6498 (the gx_draw.c read went in R1; the gx_rec.c read went in R2) | 0 | A | game thread writes the shader path's PICA words, render thread copies runs; 2 verify | 3dc7d695 11-26 | Az identity 30/30, stereo 18/18, gw_diff equal (GX_PERF.md stage 5); base of gxone (K) | PENDING-CONSOLE, follows K | `DAB(;gxonehop=1)` | `+oh="gxonehop=1"`, `HWB(D,oh,K)` | yes: 70 tests of `s_onehop` in every `plat_gpu_*` draw/state call |
| `gxlobj` | gx_lobj.c:10 | 0 | A | one ListObj index replaces the address tables; 2 verify | 8088f721 11-27 | Az identity 72/72, gw_diff equal; timing not recorded | PENDING-CONSOLE | `DAB(;gxlobj=1)`, `PAB(;gxlobj=1)` | `+lobj="gxlobj=1"`, `HWB(D,lobj)` | yes: `call_slow_body`, `chain_first` per list call |
| `gxvsh` | gx_vsh.c:225 | 1 | A | vertex-shader path (0 = every vertex on the CPU) | 78cc0050 11-22 | Az large gain, `vsh_accept`; CPU path stays for ineligible draws (GX_NATIVE.md section 5) | PENDING-CONSOLE, lean KEEP (remove the global off only) | `DAB(gxvsh=0;)` | `HWB(D,gxvsh0)` | yes: route per immediate draw, `call_slow_body`, `gx_draw_vertices` |
| `gxvshk` | gx_vsh.c:226 | 30 | Ap | hysteresis frames before a group takes the shader | 78cc0050 11-22 | owner 11-28: native items from frame 1 (affects gximmnow, not K for GX draws) | PENDING-CONSOLE (constant 30 unless gximmnow wins) | - | with gximmnow | no |
| `gxvshs16` | gx_vsh.c:229 | 1 | A | s16 stream attributes where exact | 78cc0050 11-22 | Az identity | PENDING-CONSOLE, lean KEEP | `DAB(gxvshs16=0;)` | `HWB(D,vsh0)` | per stream build (miss) |
| `gxvshkb` | gx_vsh.c:230 | 6144 | Ap | stream memory | 78cc0050 11-22 | parent gxvsh | PENDING (constant) | - | - | no |
| `gxvshib` | gx_vsh.c:231 | 1536 | Ap | index segment memory | c1f3814a 11-27 | parent gxvsh | PENDING (constant) | - | - | no |
| `gxvshdecal` | gx_vsh.c:232 | 1 | A | a decal-like CPU draw links earlier groups to one path | 78cc0050 11-22 | 0 "breaks the offload rules" (TESTING.md 166): correctness | PENDING-CONSOLE, lean KEEP | `DAB(gxvshdecal=0;)` (expect seams) | `CDET(gxvshdecal=0;)`; no timing | yes: `gx_vsh_route` per draw |
| `gximmnow` | gx_vsh.c:233 | 0 | A | a new immediate record starts decided (shader from frame 1) | 53c73c78 11-27 | owner 11-28 allows first-frame differences for native items; not identical in the first 30 frames by design | PENDING-CONSOLE | `DAB(I;I gximmnow=1)` (780-785 steady: identical) | `+immnow="gximmnow=1"`, `HWB(D,immnow)` plus a load-time frame check `LOADP(gximmnow=1)` | per immediate record (`rec_for`) |
| `gxcache` | gx_dlcache.c:189 | 1 | A | display-list cache of decoded vertices; 2 verify | 8fd2e7f0 11-22 | Az 0 mismatches in 310 K hits; base of gxbatch, gxsdl, dlspread, nmap | PENDING-CONSOLE, lean KEEP | `DAB(gxcache=0;)` | `+gxcache0="gxcache=0"`, `HWB(D,gxcache0)` | yes: per list call |
| `gxcachekb` | gx_dlcache.c:196 | 8192 | Ap | cache budget | 8fd2e7f0 11-22 | parent gxcache | PENDING (constant) | - | - | no |
| `gxtrust` | gx_dlcache.c:197 | 1 | A | cache hits in covered, unchanged memory skip the hash | 85826db8 11-22 | Az identity, `gxcache=2` sweep | PENDING-CONSOLE, lean KEEP | `DAB(gxtrust=0;)` | `HWB(D,trust0)` | yes: `call_slow_body` per list call |
| `dlspread` | gx_dlcache.c:199 | 0 | A | at most N new cache entries per frame (map-load hitch) | 490345e7 11-26 | Az identity; merge d6f023e2 set it back to 0: "cost 0.4-0.9 s per map load, no gain measured". **TESTING.md 222 and GX_PERF.md 1734 still say default 1500 (stale)** | PENDING-CONSOLE, lean DELETE | `DAB(;dlspread=1500)` | `LOADP(dlspread=1500)` | per cache miss |
| `gxbatch` | gx_dlcache.c `bat_init` (`=2` only) | 1 | A | prebuilt batches of cached lists; 2 verify | 8d8e1c93 11-23 | Az -6..-30 % busy, identity; owner 11-24 on; R1 Az old/new build, defaults: 24/24 shots identical (gor_01 pik_00 battle aaa_00) on base 333c6372, 18/18 (gor_01 battle aaa_00) on base 815e01e3 (rebased since), where pik_00 shots fail in both builds (`no linear memory`) | **REMOVED 0727eecb (R1)**: on wherever the cache allows it (`gxcache=1`, no `gxscribble`, no `gxthread=3`); only `gxbatch=2` (verify, Debug mode) is still read, until gxlobj and nmap are decided | - | none (owner) | `s_bat_on` stays (the cache conditions and `=2`) |
| `gxbatchkb` | - | 512 | Ap | batch index memory | 8d8e1c93 11-23 | parent gxbatch | **REMOVED 0727eecb (R1)**: constant `BAT_INDEX_KB` 512 | - | - | no |
| `nmap` | gx_ret.c:69 | 0 | A | native map renderer (retained parts); 2 verify | f425f466 11-28 | code only, never run (handoffs/nmap.md); needs K | **DEFAULT ON since stage 1 (2026-12-03)**: SP is the default path; the switch default is 1, `gxpath=d` brings the D path back for comparison; the `=2` verify modes stay. Was: PENDING-CONSOLE | `DAB(K;K nmap=1)`, `PAB(K;K nmap=1)`, `nmap=2` verify run | `+nmapK="gxone=1 gxchunk=1 nmap=1"`, `HWB(D,K,nmapK)` | per map part |
| `nmapkb` | gx_ret.c:104 | 1024 | Ap | nmap arena | f425f466 11-28 | parent nmap | follows nmap | - | - | no |
| `nmapfast` | gx_ret.c `gx_ret_init` | 0 | A | per-part shortcuts, same words written: uniform block parts (`vsh_const_sync`, `plat_gpu_vsh_const_d`), chunk-draw scale rows; 2 verify | 2026-12-01 | Az dev: uniform block 6.5 -> 3.6 us, chunk draw 6.3 -> 5.5, vsh_state +0.45 per native part; determ gor_01/pik_00 identical; nmap=2 verify differ 0 | **DEFAULT ON since stage 1 (2026-12-03)**: SP is the default path; the switch default is 1, `gxpath=d` brings the D path back for comparison; the `=2` verify modes stay. Was: PENDING-CONSOLE | `DAB(K;K nmap=1 nmapfast=1)` | - | per native part |
| `nmapcov` (0, 1, 2) | gx_ret.c `gx_ret_init`, mapdrv.c `nmapBakeMesh` | 0 | A | nmap parts with 65..1024 packed lists (the old limit was 64; these were the `format` parts of gor_01 and pik_00) are native; the GX fallback list copy is the same batch limit (gxbatch 1024 members). Value 2 adds: objects with a TEV callback (and no other per-frame flag) are native parts, the callback runs again each frame on the baked state (mapdrv.c `nmapReplayCallback`; pik_00 train, `envAddTev` 7); an object whose display-list or callback flags a map script changed after the build is built again (at most 3 times) | 2026-12-01 | Az dev: `nmap=2` state/class differ 0 gor_01, pik_00; determ N vs N+nmapcov=1 and 2 (results in 60FPS_PATH.md, "nmap coverage") | **REMOVED stage 1 (2026-12-03, owner go; console gor_01: SP + tex16 + vramtable + texqtm + gxmacro 26.8 fps against D 21.3)**: plain code: `gx_ret_cov` is the constant 2. Was: PENDING-CONSOLE | `DAB(N;N nmapcov=2)` | - | per part with more than 64 lists |
| `nanim` | animdrv.c:5819 | 0 | A | native character draws in renderProc; 2 verify | 067ab005 11-28 | code only, never run (handoffs/nanim.md); needs gximmfl | **DEFAULT ON since stage 1 (2026-12-03)**: SP is the default path; the switch default is 1, `gxpath=d` brings the D path back for comparison; the `=2` verify modes stay. Was: PENDING-CONSOLE | `DAB(I;I nanim=1)` (geometry-equivalent rule), `nanim=2` verify | `+nanimI="gxone=1 gxchunk=1 gximmfl=1 nanim=1"`, `HWB(D,I,nanimI)`; `CDET(I;I nanim=1)` | per shape draw (`s_nanim` lazy test) |
| `nspr` | gx_nspr.c (`gx_nspr_init`) | 0 | A | sprite runs: consecutive GX_QUADS sprites with no GX call between them drawn as one primitive; 2 verify | branch nspr 11-30 | Az 11-30 (dev build): nspr=2 verify differ 0 in gor_01, pik_00, battle (18679/18450/21886 checks); determ gor_01,pik_00 identical; but 0 sprites join in these scenes (every sprite ends its run by a GX state call), so draw counts and GX ms are equal to nspr=0; needs gxthread=0 | **DEFAULT ON since stage 1 (2026-12-03)**: SP is the default path; the switch default is 1, `gxpath=d` brings the D path back for comparison; the `=2` verify modes stay. Was: PENDING-CONSOLE | `DAB(;nspr=1)` with scenes `gor_01,battle,pause`, `nspr=2` verify run | `+nspr="nspr=1"`, `HWB(D,nspr)` (scene `pause` added); `CDET(;nspr=1)` | yes: one test at each GX_QUADS GXEnd (`gx_nspr_mode`); removal: delete `gx_nspr_mode` tests, `gx_nspr.c`, `gx_nspr_run.h`, `nspr_test` and the hooks listed in PORT_3DS_NATIVE_RENDER.md "Step 5 as built" (keep nothing of the `=2` verify) |
| `npaper` | animdrv.c `nanimDrawBody` (lazy) | 0 | A | **TEMPORARY**: paper-turn poses (`ANIM_POSE_FLAG_PERA`) take the nanim native route. The flag only changes the modeling matrix the game loads before the draw, never the vertex arrays, so the native draw is the same as for any pose. Type flag, overlay and pose-data-not-base still fall back (the `nobj paperwhy` line splits `NOBJ_F_PAPER` by test). Needs `nanim=1` | branch `npaper` 12-02 | Az gor_01: paper fallbacks 173 -> 0, native draws 46 -> 219; busy 20.2 -> 20.0, dec 19.5 -> 17.7; determ 6 of 6 identical (60FPS_PATH.md "Paper poses native") | **REMOVED stage 1 (2026-12-03, owner go; console gor_01: SP + tex16 + vramtable + texqtm + gxmacro 26.8 fps against D 21.3)**: plain code: PERA poses always take the native route. Was: PENDING-CONSOLE | `SPTQRP` (step SPX of next_after_1202.json) | `SPTQR` + npaper=1 | per shape draw (one cached flag) |
| `npcmemo` | gx_memo.c (`memo_init`, lazy at the first call) | 0 | A | identity-safe skips of the game's repeated setter runs: `mapSetMaterialTev` (and the `GXSetTevOp` inside it), `mapSetMaterialLight` (unlit case), `animSetMaterial_Texture`, and one direct write of renderProc's vertex layout in place of its 13 calls; the key holds every input, the guard is the GX state words the call wrote; 2 verify (runs the game's calls, compares the whole GX state, `differ`) | branch `npcmemo` 12-01 | Az verify gor_01, pik_00, battle: differ 0 (docs/PORT_3DS_60FPS_PATH.md, "npcmemo"); Az identity DAB below | **DEFAULT ON since stage 1 (2026-12-03)**: SP is the default path; the switch default is 1, `gxpath=d` brings the D path back for comparison; the `=2` verify modes stay. Was: PENDING-CONSOLE | `DAB(N;N npcmemo=1)` (N = `gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1`), `npcmemo=2` verify | `+npcmemoN="gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1 npcmemo=1"`, `HWB(N,npcmemoN)` | per material call (one load of the mode word, then a key compare and a region compare) |
| `hitfast` | hitdrv.c (`hitfastMode`, first ray or first map load) | 0 | A | `hitCheckVecFilter`: a squared sphere reject (0.1 % slack) before the filter callback and the square root, and a per-triangle box + quantised-normal reject before the exact ray test (`HitBox`, 32 B a triangle, `memalign`, filled in `hitCalcVtxPosition`, freed in `hitReInit`); the filters are pure, so skipping their call is not visible; 2 verify (both paths on every ray, the original's answer is used, `[HITFAST]` counts differ) | branch `hitfast` 12-01 | Az verify gor_01, pik_00, battle: differ 0 (60FPS_PATH.md, "hitfast"); Az DAB gor_01, pik_00 (walking, 900-905) identical; Az ray census gor_01 50 to 30 us a ray, pik_00 about 67 to 59 | **DEFAULT ON since stage 1 (2026-12-03)**: SP is the default path; the switch default is 1, `gxpath=d` brings the D path back for comparison; the `=2` verify modes stay. Was: PENDING-CONSOLE | `DAB(N;N hitfast=1)` with the walking padscript, `hitfast=2` verify | `+hitfastN="gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1 hitfast=1"`, `HWB(N,hitfastN)` | per ray (one load of the mode) |
| `textrust` | gx_tex.c:2025 | 1 | A | trusted textures skip the per-frame hash | 07a258d2 11-23 | Az hashes 62-189 -> 0, busy -4..-6 %, identity (60FPS.md 198); texasync needs it | PENDING-CONSOLE, lean KEEP | `DAB(textrust=0;)` | `HWB(D,trust0)` | yes: `handle_for_impl`, `fast_try` per texture load |
| `texcompact` | gx_tex.c:2026 | 0 | A | 4-bit and L8 formats where exact; 2 verify | d54f4dee 11-26 | Az in sets S7/S8 only; no separate result | PENDING-CONSOLE | `DAB(;texcompact=1)` | `+compact="texcompact=1"`, `HWB(D,compact)` plus `texstats` KB | per upload |
| `tex16` | gx_tex.c:2027 | 0 | A | 0 exact formats (RGB8/RGBA8 where 16 bit loses bits); 1 old 16-bit choice | e18bc6d5 11-27 | owner 11-27 "exact textures" | **REMOVED stage 1 (2026-12-03, owner go; console gor_01: SP + tex16 + vramtable + texqtm + gxmacro 26.8 fps against D 21.3)**: plain code: RGB565 / RGBA5551 always; the exact-format code and the `texexact` stats line are deleted. Was: REMOVE-KEEP (keep `tex16=0`, delete the 16-bit-always choice) | `DAB(tex16=1;)` | none (owner); `old` in D2 shows memory cost | per upload |
| `copyevict` | gx_tex.c:2033 | 1 | A | per-frame age eviction of copy slots | ae0ab193 11-25 | bug fix; no A/B record | PENDING-CONSOLE, lean KEEP | `DAB(copyevict=0;)` | `HWB(D,copy0)` plus heap lines | per frame |
| `texfast` | gx_tex.c:2037 | 1 | A | 256-slot lookup in front of the texture cache scan; 2 verify | cf94601b 11-26 | Az identity; owner 11-27 on | REMOVE-KEEP | `DAB(texfast=0;)` | none (owner) | yes: `fast_try` per texture load |
| `texetc1` | gx_tex.c `pick_format_ex`, `etc1_tile_level` | 0 | A | opaque non-grey textures of 64..512 texels a side without a mip chain as ETC1 (4 bit), 0/255-alpha ones as ETC1A4 (8 bit); port-side encoder, cached by hash (2 MB); lossy, near-identical | branch `texbw` 12-01 | Az: gor_01 / pik_00 / battle no crash; vs default mean abs diff 1.0-2.0, 0.5-0.7 % of pixels differ by > 16, max 117; sampled-bytes proxy -66 % / -73 % / -56 % (docs: texbw report) | PENDING-CONSOLE | `DAB(;texetc1=1)` | `HWB(D,etc1)` with `texbw=60`; GPU ms decides; `texframe=1` for encode time | per upload |
| `texmip` | gx_tex.c `wants_mips`, `gx_tex_unit_sampler` | 0 | A | a mip chain (box filter) for a texture the game gave none and samples with plain GX_LINEAR (>= 64x64); the sampler reads it by LOD (game min/mag filters kept); off for copies, indirect and tiny | branch `texbw` 12-01 | Az: no crash; vs default mean abs diff 0.4-1.1, max 58-203 (minified edges change) | PENDING-CONSOLE | `DAB(;texmip=1)` | `HWB(D,mip)`; GPU ms decides | per upload; per sampler setup |
| `texbw` | plat/gpu.c `bw_note`, plat/vramtex.c `vt_bw_line` | 0 | D | Debug counters every N frames: draw calls, texture samples, sampled KB (draws x level-0 bytes) by linear / VRAM / format / mip, distinct bound KB, top 5 textures; `texetc1` encode totals | branch `texbw` 12-01 | - | KEEP (Debug tool) | - | - | no (Debug only) |
| (`texcompact=1`, existing row) | | | | task (a) `tex16=1`-exact: the default (`tex16=0`) already stores RGB565 / RGBA5551 only when lossless; `texcompact=1` adds L8 / L4 / LA4 / RGBA4 where exact. No new switch added. | | | | | | |
| `texasync` | gx_tex.c:2038 | 1 | A | texture decode on the job worker | aa1219db 11-26 | Az identity, convhash 85/85; owner 11-27 on | REMOVE-KEEP | `DAB(texasync=0;)` | none (owner) | per texture miss |
| `texlodbias` | gx_tex.c:1855 | 0 | Ap | LOD bias in linear/mip/nearest modes (tuning of the texfilter option) | 98e4275d 11-22 | no A/B record | PENDING-CONSOLE (constant 0 unless the console picture needs a bias) | - | by eye on the console with `texfilter=mip` | no |

### Back end (`port3ds/plat/gpu.c`, `stereo.c`, `vramtex.c`, `memplace.c`)

| Switch | Read at | Def | Kind | Does | Added | Evidence | Verdict | Azahar sanity | Console decides | Hot |
|---|---|---|---|---|---|---|---|---|---|---|
| `gxdirect` | gpu.c:6497 | 1 | A | render thread writes PICA words from kept blocks, not citro3d; 2 verify | 54716872 11-25 | Az identity; owner 11-27 on; Con D runs with it | REMOVE-KEEP (the `direct_init` failure fallback to citro3d goes: make it fatal or keep only the citro3d path that CPU draws need) | `DAB(gxdirect=0;)` | none (owner) | yes: `apply_state`, `direct_draw`, `direct_unif_flush`, `vsh_apply_const` per draw |
| `gxone` | gpu.c:6502 | 0 | A | interned class ids, own PICA encoders, translation on core 0; 2 verify | 03b32c87 11-27 | Az identity 24/24; Az G no gain (core 0 +1.3..+3.9 ms) | **DEFAULT ON since stage 1 (2026-12-03)**: SP is the default path; the switch default is 1, `gxpath=d` brings the D path back for comparison; the `=2` verify modes stay. Was: PENDING-CONSOLE, follows K | `DAB(;gxone=1)` | `+G="gxone=1"`, `HWB(D,G,K)` | yes: `oh_draw`, `plat_gpu_set_state_dirty` per draw |
| `gxchunk` | gpu.c:6513 | 0 | A | one prebuilt PICA chunk per batch, frame list on core 0; 2 verify | 14153202 11-27 | **Con gor_01 K: frame 17.5 vs 17.3, core 0 +2.5 ms, render -2.3 ms: no gain**; Az no gain; nmap/nanim are built on it | **DEFAULT ON since stage 1 (2026-12-03)**: SP is the default path; the switch default is 1, `gxpath=d` brings the D path back for comparison; the `=2` verify modes stay. Was: PENDING-CONSOLE (K alone loses; keep only if nmap/nanim on K win) | `DAB(;K)`, `PAB(;K)` | `HWB(D,K,I,nmapK,nanimI)`; console verify run of runbook D1 (`gxchunk=2 gximmfl=2`, `differ 0`, no hang) | yes: `oh_draw`, `submit` per draw/record |
| `gxchunkkb` | gpu.c:4924 | 256 | Ap | chunk store | 14153202 11-27 | parent gxchunk | follows gxchunk | - | - | no |
| `gximmfl` | gpu.c:6537 | 0 | A | immediate draws straight into the frame list; 2 verify | 53c73c78 11-27 | Az I against K -0.2..-1.1 ms core 0, frame same; identity 24/24 | **DEFAULT ON since stage 1 (2026-12-03)**: SP is the default path; the switch default is 1, `gxpath=d` brings the D path back for comparison; the `=2` verify modes stay. Was: PENDING-CONSOLE, follows K | `DAB(K;I)` | `HWB(K,I)` | yes: `plat_gpu_imm_end` per immediate draw |
| `gxckheld` | gpu.c `plat_gpu_init` (`s_ckheld`) | 0 | A | needs gxchunk. A copied chunk sends its head (the first draw's layout block, 4 scale rows, cull word) only where `oh_draw` would: layout when the GPU does not hold the stream and layout, the scale rows whose values change, the cull word when the mode differs; the rest of the chunk as before. Stats: `gxckheld frame N` line. Verify: `gxone=1 gxchunk=2 gxckheld=1` (register model at every chunk draw) | branch `kslow` 12-01 | docs/PORT_3DS_KSLOW.md (Azahar identity, verify, words) | PENDING-CONSOLE | `DAB(K;K gxckheld=1)`, `gxchunk=2` verify | `+Kheld="gxone=1 gxchunk=1 gxckheld=1"`, step KH of `console_session/next.json` (D, K, Kheld). Winner 1: the head rule is plain code in `plat_gpu_chunk_draw` (delete `s_ckheld`, the full-copy branch stays only for gxcall). Winner 0: delete `s_ckheld`, `s_ckhst`, `CkHdr.lay_n/sc_n`, the held branch, the `Kheld` config | per chunk use (one load of the switch) |
| `gxonehopkb` | gpu.c:5113, 6338 | 512 | Ap | word arena per record (frame list = 2x) | 3dc7d695 11-26 | parent gxonehop | follows gxonehop | - | - | no |
| `gxmerge` | gpu.c:6377 | 1 | A | consecutive draws share one draw command | b1dd46b0 11-22 | Az identity (draw counts) | PENDING-CONSOLE, lean KEEP | `DAB(gxmerge=0;)` | `HWB(D,front0)` | yes: `plat_gpu_draw`, `plat_gpu_vsh_draw(l)`, `plat_gpu_imm_end` per draw |
| `copyfull` | gpu.c:6378 | 1 | A | a copy fills its whole power-of-two texture | ae0ab193 11-25 | bug fix (e31fb632); no A/B record | PENDING-CONSOLE, lean KEEP | `DAB(copyfull=0;)` with `fx=indirect` | `CDET(copyfull=0;)` (START menu, gor_01) | per copy |
| `efb608` | gpu.c:6379 | 0 | A | 608-row EFB target instead of 1024 (VRAM) | a6f499ce 11-26 | Az not identical: 13-125 isolated pixels a frame (QTM.md 242); owner 11-30 allows "few pixels"; runbook D6 | PENDING-CONSOLE | `DAB(;efb608)` (expect small differences) | `CDET(;efb608)` by eye + `+efb608="efb608"`, `HWB(D,efb608)` (VRAM free, render) | no |
| `rot` | gpu.c:6376 | 0 | A | screen orientation mode (from the gputest pattern) | 64a3562a 11-21 | console builds run the default rot=0; no written console check of the orientation found | PENDING-CONSOLE, lean KEEP (rot=0) | - | one look at the console with `gputest` (red top left, green top right, blue bottom left) settles it; no timing | yes: `rot_rows`, `vsh_const_rows`, `vsh_cull` per draw |
| `gxsync` | gpu.c:6490 | absent | D | no render thread: records replayed on the game thread (thread-bug isolation) | 64a3562a 11-21 | debug aid | KEEP | - | - | per record |
| `gxflushrender` | gpu.c:6491 | 1 | A | stream ranges flushed by the render thread before replay | b099510f 11-22 | Az identity; GX_PERF.md 1408: these flushes duplicate `C3D_FrameEnd(0)`'s whole-heap flush | PENDING-CONSOLE, lean KEEP (with gpuclean in mind) | `DAB(gxflushrender=0;)` | `HWB(D,front0)`; decide together with `gpuclean` | per stream |
| `gxstatedelta` | gpu.c:6492 | 1 | A | state changes recorded as changed words | b099510f 11-22 | Az record 486 -> 178 KB a frame (MULTICORE.md 80) | PENDING-CONSOLE, lean KEEP | `DAB(gxstatedelta=0;)` | `HWB(D,front0)` | yes: `plat_gpu_set_state(_dirty)` per state change |
| `gxurow` | gpu.c:6493 | 1 | A | render thread skips uniform rows equal to the last set | d747e38a 11-23 | Az identity | PENDING-CONSOLE, lean KEEP | `DAB(gxurow=0;)` | `HWB(D,front0)` | yes: `vunif_u` per uniform row |
| `vshslim` | gpu.c (`plat_gpu_init`, `vsh_bool_bits`) | 0 | A | the shader path skips texture units whose rows are all zero (shader bools tg0-tg2); same pixels, fewer instructions per vertex | 2026-12-02 | Az identity (`determ_ab.py`) | PENDING-CONSOLE | `DAB(vshslim=1;)` | `console_session/vshslim.json` (probe `costvtx_slim_*`, gor_01 vsA/vsB) | yes: `vsh_bool_bits` per uniform block change |
| `gxsubmit` | gpu.c `plat_gpu_init` (`s_ns`) | 0 | A | needs K (`gxone=1 gxchunk=1`; else ignored with a log line). 1: a record with only a steady frame's commands (runs of words, clears, vsh flush, lighting uniforms, mono marks) is submitted without citro3d: fixed head/clear/present PICA blocks (captured once from citro3d's setters) between the runs, the port's own `gxCmdQueue_s`, swap in its callback; other records (copies, CPU-path draws, states, captures, stereo, the first after a GPU reset or APT restore) take the old path, after a citro3d state dirty. 2: old path everywhere, the native lists built beside and compared through `pica_model` (differ count in the `gxsubmit=2 verify` line). Stats: `gxsubmit=N, 300 frames:` line (native frames, old-path reasons) | branch `gxsubmit` 12-01 | Az 12-01 (dev build): `DAB(K;K gxsubmit=1)` and `DAB(I;I gxsubmit=1)` 18/18 identical (gor_01 pik_00 battle; about 80 % of records native, 4-5 GX entries a frame); `gxsubmit=2` differ 0 (gor_01 293090 checks, pik_00 295546, battle 111128, K and I); pacing=1 gor_01 30 pace lines dropped 0; pause (copy) and stereoforce=1 (300/300 stereo) take the old path, counted; gpuhangtest=800 gpuhangrecover=1 resets and goes on natively; exit to HOME: no crash. citro3d's full APT dirty-all on the return to its path changed 82 pixels (determ): only the dirty flags block captures drop are marked again | **DEFAULT ON since stage 1 (2026-12-03)**: SP is the default path; the switch default is 1, `gxpath=d` brings the D path back for comparison; the `=2` verify modes stay. Was: PENDING-CONSOLE | `DAB(K;K gxsubmit=1)`, `DAB(I;I gxsubmit=1)`, `gxsubmit=2` verify run | `+KS="gxone=1 gxchunk=1 gxsubmit=1"`, `+IS="gxone=1 gxchunk=1 gximmfl=1 gxsubmit=1"`, `HWB(K,KS,I,IS)` (step GS of `console_session/ab_20261201.json`). Winner 1: the native submit becomes the only path for steady frames (2.6: delete the unused citro3d replay parts), delete `s_ns` and the `=2` verify. Winner 0: delete the `gxsubmit` section of gpu.c, `present_to`'s cap mode, `plat_gpudump_record_list`/`plat_gpudump_list_hook`, the `KS`/`IS` configs | per record (`ns_shape` scan) |
| `gxonelist` | gpu.c `ns_build`, `oh_need_room` (`s_onelist`) | 0 | A | **TEMPORARY** (stage 2, needs gxsubmit=1, gxcall=0). 1: a native frame is one command list: the runs of words are copied behind the block words, no list end between them, a framebuffer flush / invalidate / early-depth clear before a clear and before the present quad after draws. 2: as 1, and the record is cut once at the middle of the last frame's list words (streaming: the first half is submitted while the recording side writes the second). GPU time of a frame is the sum of its queues. Also added (no switch): `gxthread   gpu idle per frame` line, `gpuprof: GX entries` line | branch `gpuparity` 12-03 | Az: determ gor_01 and battle 6 of 6 identical (gxonelist=1); gor_01 frame: lists 4 -> 1, FINALIZE 5 -> 1; mode 2 not run in Azahar | PENDING-CONSOLE | `S2A..S2E` of `console_session/stage2.json` | `S2A` against `S2B`, `S2C` | per record (ns_build) |
| `sincosfast` | mtx_sdk.c (generated by tools/port3ds/gen_mtx.py, `port_sincos_sw`) | 0 | A | 0: newlib `sinf` + `cosf` per rotation; 1: `port_sincosf` (one shared Cody-Waite reduction, float polynomials, <= 0.81 ulp, not GameCube-identical; owner 11-30 allows) | branch `sincos`, 11-30 | host exhaustive max 0.81 ulp (0 results > 1 ulp); Azahar: runs, no crash (determ differs by design); ARM11 speed unmeasured | PENDING-CONSOLE | `DAB(;sincosfast=1)` expected to DIFFER (last-bit matrices); run gor_01 and look | console microbench `calib` rows `sincosf_newlib_pair` vs `sincosf_port_pair` (`calibonly=sincosf`, `calibpmu`), then `HWB(D,+sincos="sincosfast=1")` if the microbench wins. Winner 1: keep `port_sincosf`, delete the switch and the `sinf`/`cosf` branch. Winner 0: delete port_sincosf, switch, calib rows, gen_mtx change | per rotation matrix (163-310 per frame) |
| `gxmtxev` (0; TEMPORARY) | branch `cs_s12`, 2026-12-02 | Azahar determ SP against SP+gxmtxev=1: gor_01, pik_00, battle, walk 6 of 6 identical; A/B (LTO) core-0 busy gor_01 23.5 / 24.4 ms, pik_00 21.3 ms: equal | no gain: A/B equal (S12 result) | **REMOVED** (branch `cs_s12b`): `gx_macro_mtxcat`, its `w_mtxcat` handler, the switch read and the game-side pattern fill (`gx_split.c`, `gx_macro.h`), and the call in `animdrv.c` renderProc |
| `vstrideold` (0 short4 position, 1 old short3; default 0) | branch `vstride`, 2026-12-01 | Azahar determinism and stride rule: see commit; console hang A/B PENDING (step HS in ab_20261201.json, pik_00 x5 each) | - | Winner 0: delete `plat_vsh_stride_old`, `PLAT_VSH_POS_S16_BYTES` (use 8) and the old branches in `plat_vsh_layout_n`, `vsh_apply_layout`, `gx_vsh_stream_fill`. Winner 1: delete the short4 code (position stays 6 bytes). |
| `gpusyncall` | gpu.c:6494 | 0 | A | every render record waits for a vblank (old behaviour) | d747e38a 11-23 | the old path before Step 1 | PENDING-CONSOLE, lean DELETE | `PAB(;gpusyncall=1)` | `HWB(D,sync1)` | per record |
| `gpufence` | gpu.c:6496 | 1 | A | game thread waits for the GPU before refilling a record's arenas | d747e38a 11-23 | correctness of the hand-over; texdt and gxchunk need it | PENDING-CONSOLE, lean KEEP | `DAB(gpufence=0;)` | `+fence0="gpufence=0"`, `HWB(D,fence0)` + hang lines | per record |
| `gpuclean` | gpu.c:6349 | 0 | A | one linear-heap store per record instead of citro3d's whole-heap GSP flush | 3e0f34cb 11-30 | code only (handoffs/gpuplace.md); qtmbench: store 24 us vs flush 1.0-2.1 ms | PENDING-CONSOLE (hardware-only: cache behaviour) | `DAB(;gpuclean=1)` (runs, identical) | `HWB(D,gpuclean,gpustore)`; `CDET(;gpuclean=1)` (stale data shows as wrong pixels or a hang) | per record |
| `gpustore` | gpu.c:6350 | 0 | A | `svcStoreProcessDataCache` instead of GSP flushes for GPU-read buffers | 3e0f34cb 11-30 | as gpuclean | PENDING-CONSOLE (hardware-only) | `DAB(;gpustore=1)` | `HWB(D,gpustore)`; `CDET(;gpustore=1)` | per stream alloc, per texture clean |
| `peekinval` | gpu.c:6351 | 0 | A | GXPeekARGB invalidates the pixel's line before the CPU reads the EFB | 3e0f34cb 11-30 | correctness fix candidate; qtmbench coherency test 100 % stale (test or sequence wrong) | PENDING-CONSOLE (hardware-only behaviour) | `DAB(;peekinval=1)` | console: a scene that uses GXPeekARGB with `peekinval=0/1`, values logged; gpuplace handoff "measurement runs" | per peek |
| `gpuplace` | memplace.c:377 | 0 | A | tier policy: GPU data in QTM/VRAM, CPU-only data out | 3e0f34cb 11-30 | code only; qtmbench: GPU data in linear slows the CPU 1.3-1.9x | PENDING-CONSOLE (hardware-only) | `DAB(;gpuplace=1)` (Azahar's QTM copies fail: runs only) | `HWB(D,gpuplace,gpuplacek,gpuall)`; `CDET(;gpuplace=1)` | no (placement at boot) |
| `qtmgpu` | memplace.c | absent | A | allows GPU placements in QTM (`gpuplace` and `texqtm` imply it) | 4763675e 11-22 | Con qtmbench: the PICA reads QTM (tex, vtx, idx, cmd); fill into QTM wrong (finding 7) | PENDING-CONSOLE (hardware-only; decide with gpuplace, which implies it) | - | with `gpuplace` | no |
| `noqtm` | memplace.c:403 | absent | A | per-frame buffers stay in FCRAM | f1e55283 11-22 | QTM question 2 (QTM.md 295) | PENDING-CONSOLE (hardware-only) | - | `HWB(D,noqtm)` | no |
| `vramtex` | vramtex.c:127 | 0 | A | hottest textures get a VRAM copy | d8c598b6 11-23 | Az identity required; QTM.md tests 5-7; qtmbench: textures in linear 1.6x slower for the GPU | PENDING-CONSOLE (hardware-only) | `DAB(;vramtex=1)` | `HWB(D,vramtex)`; `CDET(;vramtex=1)` | per texture bind |
| `vramtexreserve` | vramtex.c:132, gpu.c:6463 | 512 | Ap | VRAM left for copy targets (also the gpuplace VRAM budget) | d8c598b6 11-23 | parents vramtex and gpuplace | follows both | - | - | no |
| `vramtexmax` | vramtex.c:133 | 256 | Ap | largest texture taken (KB) | d8c598b6 11-23 | parent vramtex | follows vramtex | - | - | no |
| `vramtexrate` | vramtex.c:138 | 256 | Ap | KB promoted a frame | d8c598b6 11-23 | parent vramtex | follows vramtex | - | - | no |
| `vramtexkb` | vramtex.c:139 | 6144 | Ap | tier cap | d8c598b6 11-23 | parent vramtex | follows vramtex | - | - | no |
| `vramtable` | gpu.c (`plat_gpu_init`), memplace.c (`plat_vtable_build`), vramtex.c | 0 | A | one fixed VRAM table at boot (EFB packed, scratch, copy-target slots, stereo, texture tier); no VRAM allocation outside it; implies `efbpack=2` and `vramtex`; promotion of every texture bound in the last 60 frames, ranked by bytes sampled | branch `vramtable`, 12-01 | Azahar: boot table logged, `determ_ab` gor_01 / pik_00 identical to 0, copy targets and textures in VRAM (see the commit message) | **REMOVED stage 1 (2026-12-03, owner go; console gor_01: SP + tex16 + vramtable + texqtm + gxmacro 26.8 fps against D 21.3)**: plain code: the fixed VRAM table is always on (`plat_vtable_wanted` returns 1); `vramtablect` stays a Debug size tool. Was: PENDING-CONSOLE (hardware-only: GPU read speed from VRAM) | `DAB(;vramtable=1)` | `HWB(D,E2,vramtable)` with `vramstats=60 texstats=60`; a stereo look (`stereoforce=1`) | per texture bind and per copy target |
| `vramtablect` | memplace.c | `1024:2,64:1` (12-01 owner: two 1 MB format-3 slots for the prologue copies, peak 1088 KB; the 2 MB format-0 target stays linear; measured sizes in use: 1024, 64, 2048; Azahar prologue to frame 8400: both 1 MB targets in slots, peak 2048 KB, refused 1 = the 2 MB one; determ prologue vramtable=0 vs 1 48/48, gor_01 6/6 identical) | Ap | copy-target slot recipe `KB:count,...` (KB a power of two, 4..2048) | branch `vramtable`, 12-01 | parent vramtable | follows vramtable | - | - | no |
| `texqtm` | memplace.c (`plat_qtm_texpool`), vramtex.c | 0 | A | the QTM left after the placements (1024 KiB; 2048 with `place=gx_record:heap`) is a second arena of the texture tier: promotion by bytes sampled, VRAM arenas first, then QTM; the CPU copies in (`memcpy` + flush, 256 KiB a frame); works with and without `vramtable=1` (alone: QTM-only tier); implies `qtmgpu`. Logs: `[MEM] QTM layout`, `vramtex: QTM pool`, `textier:` with `vramstats=N` | branch `qtmtex` 12-02 | Azahar: `determ_ab` gor_01 D vs `texqtm=1 vramtable=1` 6/6 identical, 17 textures in QTM | **REMOVED stage 1 (2026-12-03, owner go; console gor_01: SP + tex16 + vramtable + texqtm + gxmacro 26.8 fps against D 21.3)**: plain code: the QTM texture pool is always on. Was: PENDING-CONSOLE (hardware-only: texture reads from FCRAM 6 to 8 ns a pixel, from QTM or VRAM 3.9) | `DAB(;texqtm=1 vramtable=1)` | `tools/port3ds/console_session/qtmtex.json` (D, DVT, DVQ, DVQ2, then the format switch) | per texture bind; render thread copies at most 256 KiB a frame |
| `texdt` | gpu.c:1405 | 0 | A | texture tiling by DisplayTransfer; 2 verify | 9bfa598b 11-27 | Az about -10 ms per big map-load frame, barely used with texasync (runbook D3) | PENDING-CONSOLE (hardware-only: transfer engine) | `DAB(;texdt=1)`, `texdt=2` verify | runbook D3: `texdt=2` BAD 0 in 4 scenes, `LOADP(texdt=1)`, `CDET(;texdt=1)` | per texture upload |
| `texdtarena` | gpu.c:1414 | 512 | Ap | staging arena KB | 9bfa598b 11-27 | parent texdt | follows texdt | - | - | no |
| `texdtflip` | gpu.c:1422 | 1 | Ap | `GX_TRANSFER_FLIP_VERT` convention | 9bfa598b 11-27 | parent texdt; the `dt_tile_*` probe decides | follows texdt (constant from the probe) | - | gpuprobe `dt_tile_*` | no |
| `texdtmin` | gpu.c:1423 | 2048 | Ap | smallest texture tiled by transfer | 9bfa598b 11-27 | parent texdt | follows texdt | - | - | no |
| `gpucore` | gpu.c:6565 | 2 (N3DS) | A | render thread core | 2ee254d1 11-22 | owner 2026-11-27 core split: render to core 1; Az gpucore=1 numbers suspect (GSP completions to core 0); console pairs 4/5 not run | PENDING-CONSOLE | - (Azahar cannot show it) | `HWB(D,g1)` and `HWB(K,kg1)` | no |
| `stereosep` | stereo.c:94 | 6 | Ap | parallax at infinity (px) | a2b24cc9 11-22 | stereo tuning | PENDING-CONSOLE (constant after a console 3D view) | `stereo_ab.py` runs | by eye on the console, slider up | no |
| `stereoconv` | stereo.c:97 | 50 | Ap | convergence percentile | a2b24cc9 11-22 | stereo tuning | as stereosep | - | as stereosep | no |
| `stereogrid` | stereo.c:100 | 40x24 | Ap | depth grid and warp mesh size | a2b24cc9 11-22 | stereo tuning | as stereosep | - | as stereosep, plus `stereostats` render ms | no |

### Game-side parallel work, loads, audio, threads (`port3ds/game/`, `port3ds/plat/`, `src/driver/`)

| Switch | Read at | Def | Kind | Does | Added | Evidence | Verdict | Azahar sanity | Console decides | Hot |
|---|---|---|---|---|---|---|---|---|---|---|
| `mapdispjob` | mapdrv.c:2941 | 0 | A | mapDisp per-object outcomes on jobs; 2 compare | fe3cfbd3 11-27 | Az net 0 (runbook pair 6); identity 6/6 x4 | PENDING-CONSOLE | `DAB(;mapdispjob=1)` | `HWB(D,parD)` | per mapDisp call |
| `mapdispgrain` | mapdrv.c:2942 | 32 | Ap | chunk size | fe3cfbd3 11-27 | parent mapdispjob | follows mapdispjob | - | - | no |
| `mapnameidx` | nameidx.c:58 | 0 | A | hash index for map/hit/light name lookups; 2 compare | d4b1d32c 11-27 | Az -0.25..-0.4 ms; identity 6/6 x4 | PENDING-CONSOLE | `DAB(;mapnameidx=1)` | `HWB(D,parD)` | per name lookup |
| `jobw1` | job.c:306 | 0 | A | job worker 1 on core 1 | 585af760 11-27 | Az about 0; identity | PENDING-CONSOLE | `DAB(;jobw1=1)` | `HWB(D,parD)`; `jobprobe=1 jobstats=60 gamecnt=120` run | no |
| `jobcore1`, `jobprio1` | job.c:307-308 | 1, 0x2F | Ap | worker 1 core and priority | 585af760 11-27 | parent jobw1 | follows jobw1 | - | - | no |
| `jobs` | job.c:299 | 1 | A | 0: every job runs inline (baseline) | a6a6c64f 11-22 | Az identity, convhash 85/85 | PENDING-CONSOLE, lean KEEP | `DAB(jobs=0;)` | `+jobs0="jobs=0"`, `HWB(D,jobs0)` + `LOADP(jobs=0)` | no |
| `jobspin`, `jobtakeover` | job.c:289-290 | 30, 300 us | Ap | idle spin, batch takeover delay | 585af760 11-27 | parent jobs | PENDING (constants after the console jobprobe run) | - | `jobprobe=1 jobstats=60` | per job wait |
| `jobcore`, `jobprio` | job.c:297-298 | 2, 0x30 | Ap | worker 0 core and priority | a6a6c64f 11-22 | Az: jobprio=0x2E no gain (GAMEPAR.md 91) | PENDING (constants) | - | - | no |
| `cpulimit` | boot.c:228 | 80 | Ap | core 1 time limit (%) | e0e33e4e 11-21 | Con probe: core 1 at 80 % runs 1.26x slower; STAR3D_NOTES: measure on the console | PENDING-CONSOLE | - | `+cpu90="cpulimit=90"` (or the value tried), `HWB(g1,...)` with core-1 load | no |
| `yieldsleep` | os_thread.c:308 | absent (100 us when given) | A | OSYieldThread sleeps when no thread is ready | fbc447b8 11-22 | "off until measured on hardware" (TESTING.md 226) | PENDING-CONSOLE | `DAB(;yieldsleep)` | `+ys="yieldsleep"`, `HWB(D,ys)`, `LOADP(yieldsleep)` | per yield (lazy test) |
| `dvdsettle` | vi.c:709 | 1 | A | a load frame waits for queued DVD reads (max 250 ms) | 39cc5596 11-22 | Az gor_01 load 79 -> 63 frames; "judge on hardware" (JOBS.md 161) | PENDING-CONSOLE, lean KEEP | - | `LOADP(dvdsettle=0)` | per load frame |
| `vsync` | vi.c (`port_vi_set_vsync0`), live | 1 | measurement | `vsync=0` (Debug mode only): no retrace wait, one virtual retrace per game frame, present does not wait for the last swap; real fps in the `vsync0:` log line; game may run faster than real time; audio keeps its own clock | vsync0 12-02 | compile only | PENDING-CONSOLE | `set vsync=0` live | - | per frame |
| `aramfast` | ar.c:53 | absent | A | ARAM DMA callbacks after 20 us whatever the size | 39cc5596 11-22 | Az saves 7 ms per battle start only; gwdump identical (JOBS.md 165-168) | PENDING-CONSOLE | `DAB(;aramfast)` battle | `LOADP(aramfast)` with `battle=1 btlauto=perfect` | per ARAM DMA |
| `arqspin` | ar.c:197 | absent | A | ARQ waits poll (old behaviour) | e80bd158 11-22 | the A/B baseline of the sleep fix | PENDING-CONSOLE, lean DELETE | - | `LOADP(arqspin)` | per ARQ wait |
| `discbatch` | disc.c:142 | absent | A | merge queued continuing disc requests | 39cc5596 11-22 | Az: merges nothing (queue one deep) (TESTING.md 153) | PENDING-CONSOLE, lean DELETE | - | `LOADP(discbatch)` | per disc read |
| `discra` | disc.c:225 | 0 | A | disc read-ahead KB | 39cc5596 11-22 | Az "measured as a loss" (TESTING.md 152) | PENDING-CONSOLE, lean DELETE | - | `LOADP(discra=256)` | per disc read |
| `ndspvoices` | plat/audio.c:1027 | 0 | A | dry ADPCM voices on NDSP channels | 33f4bbf2 11-22 | Az A/B ok (AUDIO.md 115) | PENDING-CONSOLE | audio_compare A/B | `AUD(ndspvoices=1)` against `AUD()`; core-0 busy from `HWB(D,+nv="ndspvoices=1 ndspstreams=1")` | per MusyX frame |
| `ndspstreams` | game/audio.c:475, plat/audio.c:1051 | 0 | A | music streams on NDSP channels (needs ndspvoices) | 28918256 11-22 | Az A/B ok (AUDIO.md 165) | PENDING-CONSOLE | as above | `AUD(ndspvoices=1 ndspstreams=1)` | per frame |
| `ndspcachekb` | plat/audio.c:1038 | 4096 | Ap | voice sample cache KB | 33f4bbf2 11-22 | parent ndspvoices | follows ndspvoices | - | - | no |
| `audiobatch` | plat/audio.c:1245 | 1 | A | refill once N buffers are free, one flush | 28918256 11-22 | Az 2 halves the flushes (0.57 -> 0.28 s in 80 s), +10 ms latency; "measure on the console" (AUDIO.md 209) | PENDING-CONSOLE | - | `AUD(audiobatch=2)`: `flush ticks` | per audio buffer |

### Added by the wip triage (2026-11-30, branch `wiptriage`; docs/PORT_3DS_WIP_TRIAGE.md)

Temporary A/B switches from the merged wip branches. All default off; at the default the code path is the one before
the merge (Azahar sanity: determ_ab defaults, port3ds against wiptriage, see the triage doc). None has been run on the
console or measured in Azahar after the merge. Each follows the switch lifecycle: console A/B, then remove.

| Switch | Read at | Def | Kind | Does | Added | Evidence | Verdict | Azahar sanity | Console decides | Hot |
|---|---|---|---|---|---|---|---|---|---|---|
| `gxstereo` | gpu.c:7278 | 0 | A | 1: no stereo marks in records started with 3D off; 2 counts; 3: empty marks, tail start written once at the record end (needs gxone=1); 4 verifies 3 through the register model. Needs gxonehop=1 | 013934e3, 6e5764ab 11-28 (wip/gxstereo2) | code only, never run; gates in GX_PERF.md "Step 6 of the native plan" | PENDING-CONSOLE | `stereo_ab.py` K vs K `gxstereo=1`/`3`; determ mono K vs KS | `HWB(K,K gxstereo=1)` mono and with the 3D slider up | per record start, per mark |
| `stereo` | stereo.c `stereo_init`, gpu.c `submit` (`Record.st_on`), `oh_record_start`, `render_record` | 1 | A | master stereo toggle, with the `stereo3d` option (both must be on). 0 (or the option off): no stereo marks in any record (every K path: gxone, gxchunk, gximmfl, native nmap/nanim/nspr, gxsplit, gxsubmit; the same `st_off` as gxstereo=1), no slider read and no stereo check per frame except one cached flag, no right eye target, snapshot, depth sample target, depth copy or warp mesh (never made; made later and freed again when the option changes), no VRAM table block for them, `gfxSet3D(false)`. The flag is copied into each record at its start; a change of the option applies at the next record. Option off to on with `vramtable=1` and master off at boot: applies at the next start (log line). Log: `stereo: master off (...)` | branch `stereooff` 12-02 | build only; Azahar baseline crashed at frame 1 in this session, so no identity run | PENDING-CONSOLE | `DAB(K;K stereo=0)` mono, and the 3D slider up with `stereo=0` must stay mono | `HWB(K,K stereo=0)` (isolates the stereo share of the K constant, GPUCOST.md rank 1) | per record start (one flag copy) |
| `aramgen` | plat/audio.c:1088 | 0 | A | ARAM write stamps; a voice start skips the cached sample's compare with ARAM; 2 compares and counts disagreements. Needs ndspvoices=1 | 7900da1a 11-27 (wip/aramlin) | code only | PENDING-CONSOLE | `aramgen=2` disagreements 0 | `AUD(ndspvoices=1 aramgen=1)` core-0 busy | per ARAM write, per voice start |
| `dlcblob` | gx_dlcache.c:220 | 0 | A | display-list cache entry blobs keep compact vertices (only the described attributes); 2 checks each expansion | 9d27c6f3 11-27 (wip/dlcblob) | code only; saves heap (108 -> 24-36 bytes a cached vertex) | PENDING-CONSOLE | `dlcblob=2` errors 0, `gxcache=2` mismatches 0 | heap free (`HWB(D,D dlcblob=1)`), frame | per cache miss (pack), per CPU replay (expand) |
| `dlcjob` | gx_dlcache.c:2224 | 0 | A | cache entry builds (vertex copy, stream layout and bytes) as ring jobs on worker 0, installed one frame later; 2 compares. Off with dlcblob | bf0fd492 11-28 (wip/dlcjobs) | code only; targets the map-load hitch | PENDING-CONSOLE | `dlcjob=2` mismatched 0 | load hitch, `HWB(K,K dlcjob=1)` | per cache miss |
| `dlcjobkb` | gx_dlcache.c:2237 | 1536 | Ap | dlcjob staging half KB | bf0fd492 11-28 | parent dlcjob | follows dlcjob | - | - | no |
| `sortjob` | system.c:758 | 0 | A | qqsort n >= 256 sorts both subranges in parallel (port copy of fsort); 2 compares the permutation | 8320afcd 11-27 (wip/sortjob) | code only | PENDING-CONSOLE | `sortjob=2` mismatches 0 | `HWB(D,parD sortjob=1)` | per dispSort |
| `mapmtxjob` | mapdrv.c:1881 | 0 | A | mapReCalcMatrix subtrees on the job workers; 2 compares with the serial walk | 8ba061c9 11-27 (wip/flushmtx) | code only | PENDING-CONSOLE | `mapmtxjob=2` mismatches 0 | `HWB(D,parD mapmtxjob=1)` | per mapReCalcMatrix |
| `mapmtxseg` | mapdrv.c:1882 | 8 | Ap | siblings per mapmtxjob segment | 8ba061c9 11-27 | parent mapmtxjob | follows mapmtxjob | - | - | no |
| `animprejob` | animdrv.c:4798 | 0 | A | poses evaluated early on job worker 0, reused by animPoseMain when the key matches; 2 compares each reuse | 5b26d126 11-28 (wip/gamepar2) | code only | PENDING-CONSOLE | `animprejob=2` mismatches 0 | `HWB(D,parD animprejob=1)` | per animPoseMain |
| `animprewin` | animdrv.c:4799 | 0 | Ap | animprejob window: 0 camDraw, 1 from marioStMain | 5b26d126 11-28 | parent animprejob | follows animprejob | - | - | no |
| `gxcall` | gpu.c:7239 | 0 | A | GX native step 5: whole batch chunks called from the frame list (CMDBUF jump) instead of copied; 2 expands the calls into gxchunk=2's compare | 38a0ccd3 11-28 (wip/gxcall) | host test 8577 calls equal; Azahar is no evidence for jump semantics (gpuprobe `cmdlist` on the console first) | PENDING-CONSOLE | `gxcall=2` differ 0 | `HWB(K,K gxcall=1)` after gpuprobe cmdlist | per chunk use |
| `gxvshlit2` | gx_draw.c:121 | 0 | A | vertex shader: channel 1, lit alpha, ambient from the vertex, specular attenuation; 2 runs vsh_emu | 366f3769 11-28 (wip/vshround2) | code only | PENDING-CONSOLE | `vsh_accept.py`, census `L` | `HWB(D,D gxvshlit2=1)` | per draw route |
| `gxvshpost` | gx_draw.c:122 | 0 | A | vertex shader: post-transform texture matrices; 2 runs vsh_emu | 366f3769 11-28 | code only | PENDING-CONSOLE | `vsh_accept.py`, census `p` | `HWB(D,D gxvshpost=1)` | per draw route |
| `gxvshpal` | gx_draw.c:123 | 0 | A | vertex shader: per-vertex position matrices of unlit ring draws (matrix palette); 2 runs vsh_emu | 366f3769 11-28 | code only | PENDING-CONSOLE | `vsh_accept.py` win_00 | `HWB(D,D gxvshpal=1)` win_00 | per draw route |

Not switches: `stereostats=N` gained a `stereostats per eye` line (D, wip/gxstereo); `mapdispjob=1` now lists only the
objects with work (6940f77c, wip/gamepar2; same switch); calibration mode gained timing-model rows (wip/whyslow);
`run_azahar.py` reads `TTYD_AZAHAR_CPU_CLOCK` (tool).

## D, T and U switches (KEEP)

### D: Debug-mode tools (stats, logs, probes, verify, bisect)

| Switch | Read at | Def | Does |
|---|---|---|---|
| `debug`, `retail`, `retailkeep` | switches.c:163-175 | - | Debug-mode master switch for this launch; `retailkeep` names switches still read with Debug mode off |
| `gxstats` | gx_perf.c:129 | 0 | per-call GX timers every N frames |
| `gxbprof` | gx_split.c `gx_split_ring_init` | 0 | with gxsplit=1: the gxback stage profile, `gxbprof` lines every N frames (exclusive us, calls, frame-list words per decode stage; calibrated charge cost taken off). About 1.4 us per charge in Azahar: use the ranking, not the absolute busy |
| `gxthreadstats` | gx_frame.c `gx_frame_init`, gx_dlcache.c:844, gpu.c:3037 | 0 | the `gxthread N frame` lines (cheap). **Keep the line name when gxthread is deleted: gx_perf_ab.py and hw_baseline.py parse it** |
| `gxown`, `gxownmode`, `gxownskip` | gx_own.c:323, 344, 345 | 0, 1, -1 | GX attribution census, verify, ablation  |
| `gxvsh_check` | gx_vsh.c:228 | 0 | logs every pass group of frame N |
| `gxbbox_verify` | gx_draw.c:1716 | 0 | exact box beside the chosen one (goes with the gxbbox alternatives) |
| `gxdump`, `gxdumpcopy` | gx_draw.c:3047, 3048; gpu.c:6487 | 0, - | GX dump at frame N; EFB copy dumps |
| `gxdepthshot` | gpu.c:6484 | absent | shots also save the depth buffer |
| `texstats`, `texcensus`, `texframe`, `texverify` | gx_tex.c:2024, 1869, 2035, 2032 | 0 | texture counters, census, per-frame line, trust verify |
| `vramstats` | vramtex.c:126 | 0 | VRAM tier and bind lines |
| `texfmtlog` | gx_tex.c (`gx_tex_init`, `fmtlog_frame_end`), gx_draw.c (`tex_units_from`) | 0 | Debug mode only. `texfmtlog=N`: every N frames (1: 120) log the textures looked up in the frame just ended by GC format -> PICA format, place (lin / vram / qtm) and size bucket, and the top 8 by bytes bound. Diagnostic tool (docs/PORT_3DS_GPUCOST.md section 5.4), stays |
| `stereostats`, `stereolog` | stereo.c:107, gpu.c:2512 | 0, -1 | stereo timing, draw order of stereo frames |
| `gpudump`, `gpudrawcut`, `gpudrawrec`, `gpudrawskip` | gpudump.c:214-219 | -1 | PICA list dump of frame N; hang bisect filters |
| `gpuhangloc` | gpu.c (hangloc_*) | 0 | TEMPORARY (added 2026-11-30, branch `hangloc`; Debug mode only). Cuts each frame's command list into chunks of N draws (one GX entry each, up to 20 per record) and, on a GPU hang, logs the chunk the GPU stops in and writes `gpuhang/hang_f<F>_r<R>_loc.txt`. Console run: `tools/port3ds/console_session/hangloc.json`. Remove after the hang is located (code in gpu.c: `hangloc_*`, `s_hl_*`, the calls in render_record, mid_frame_drain, ck_submit and the two hang paths); removal commit: pending |
| `gpuprof` | gpu.c (`gp_*`, `s_gp_*`, beside hangloc_*) | 0 | Debug tool (Debug mode only; stays; no A/B). `gpuprof=N` reuses gpuhangloc's chunking (N draws per GX entry; gpuhangloc=M overrides N) and times each chunk: a sampler thread reads the GX queue's `lastEntry` every 100 us, stamps each entry's completion tick, and when the queue has finished turns the frame into GPU us per chunk (timing error up to 100 us; the split adds one GX entry per chunk). The render thread keeps a shadow of the PICA registers (render target, texture 0, blend, depth, primitive, vertex count; byte masks honoured) and sums per chunk. Every 60 frames the log has a `gpuprof: N=...` line (GPU ms/frame: chunk lists and other entries), the 10 slowest chunks (record, draw range, verts, primitive type, render target, largest texture with format and VRAM or linear, blend, depth test and write) and a pass table (ms, draws, verts per frame by render target size, depth, blend, texture). The pass table stands in for owner ids: gxown owners exist on the game thread and a record replays later. Console run: `tools/port3ds/console_session/gpuprof.json` | per 60 frames |
| `gputest` | gpu.c:6575 | absent | orientation pattern at boot |
| `pmu`, `pmuev` | pmu.c:93, 101 | 0, rotate | ARM11 counters |
| `jobstats`, `jobcheck` | job.c:287-288, port_swap.c:154 | 0 | job counters; split conversion compared inline |
| `gamecnt`, `jobprobe` | gamecnt.c:46, 48 | 0 | hot-loop counters; job wake round trip |
| `loadstats`, `convhash`, `loadprof` | port_swap.c:297-298, loadprof.c:54 | absent | load conversion lines, hashes, load profile |
| `ndspstats`, `ndspevlog`, `audiostats`, `wavdump` | plat/audio.c:1028, 1052, 1244, 1239; game/audio.c:474 | 0 | NDSP counters, event log, output line, WAV dump |
| `sdstats` | sdio.c:414 | 0 | SD service counters |
| `cardstats` | card.c:428 | absent | memory card counters |
| `yieldstats` | os_thread.c:312 | 0 | OS thread baton shares |
| `heaplog`, `framemark`, `bgreport`, `heartbeat` | vi.c:496, 577, 586, 595 | 0 | heap lines, frame marks, thread/heap report at frame N, heartbeat |
| `memmap` | memmap_dump.c:101 | absent | memory map dump |
| `evtdump`, `npctrace` | debug_dump.c:23, 93 | 0, - | running event scripts at frame N; NPC move trace |
| `padlog` | pad.c:96 | absent | 3DS keys and GC buttons on change |
| `loglevel`, `livelog` | log.c:178, boot.c:393 | -, absent | log level; live log over TCP |
| `logsd` | log.c (plat_log_init) | 0 (or the Debug option "Log to SD card") | `logsd=1`: write `latest.log` on the card; 0 (default): the log lives in RAM and the live log, the PC reads the RAM log over devupdate (`files get @/latest.log`); a crash always writes `crash.txt` and, without `logsd`, `crashlog.txt` (the last 64 KB of the log). The switch wins over the option |
| `wdog`, `crashwait` | crash.c:130, 131 | 10, 300 | watchdog limit, crash screen wait |
| `devupdate`, `nodevupdate`, `devupdateport`, `devupdatetoken` | devupdate.c:61, 64, 92, 316 | - | update server on/off, port, token |
| `gpuprobe`, `probe`, `probefresh`, `probesafe`, `probeselftest`, `probetimeout` | gpuprobe_mode.c:31, 96-101 | - | hardware GPU probe mode |
| `calib`, `calibonly`, `calibms`, `calibpmu` | calib_mode.c:76, 513, 830, 850 | -, -, 120, - | calibration benchmarks |
| `place` | memplace.c:303 | - | forces a placement's tier (A/B infrastructure for placement switches) |
| `gxsync` | gpu.c:6490 | absent | no render thread (listed above, back end) |
| `hitlog`, `npcpos`, `syslog` | test_systems.c:675, 288, 238 | absent | hit objects in front of Mario, NPC positions, systems test log |
| `rngtrace` | test_mode.c:274 | - | RNG call trace in a frame range |
| `btllist` | test_gallery.c:556 | absent | per-map NPC count and battle tables |

### T: test harness inputs

| Switch | Read at | Does |
|---|---|---|
| `seed=N` | test_mode.c `tst_seed_apply` (boot, `map=` warp in vi.c / gcdebug.c, `battle=` start in test_gallery.c) | seeds the game's RNG (MSL `srand`) at boot and again at each direct start, so the map starts from the same RNG state whatever the boot's frame count; `determ` implies `seed=1`. Logs `seed: N (boot and warp)`. Without it nothing changes. KEEP (test switch, not a user option). Test tools add `seed=1` to every run that names no seed (run_azahar.py, run_hw.py, hw_baseline.py, console_session/session.py; determ_ab, gx_perf_ab, region_smoke go through run_azahar.py) |
| `map`, `story`, `party`, `warpingame`, `storyjump` | vi.c:234, 219, 219, 258, 177; test_mode.c:369 | warp and story set-up |
| `fastboot` | vi.c:200 | mash through title cards |
| `scenes`, `scenedwell` | test_scenes.c (`scenes_read`); vi.c `warp_switch` takes the first scene | KEEP (T, added 2026-12-01, branch `liveab`). `scenes=<scene>;<scene>;...` (a scene is `<map>[,<bero>]`, `battle` or `battle:<map>:<setup>`), `scenedwell=F` frames per scene after it is up (default 300, least 60): one boot walks the list, logs `scene K/N: <scene> at game frame F`, `scene K/N: up at game frame F` and `scenes: done at game frame F`. Default off: one load and a branch per frame |
| `sweep` | vi.c:285 | map sweep (`map_sweep.py`) |
| `bench` | vi.c:614 | `bench F-T` timing line (works with Debug mode off through retailkeep) |
| `dvdsettle` | - | (A, above) |
| `lang`, `hz` | os_region.c:39, 69 | PAL language, 50 Hz preselect |
| `determ`, `gwdump`, `gwdumpfrom`, `gwdumpto` | input.c:126, test_mode.c:49-52 | deterministic mode, GlobalWork dumps |
| `padscript`, `padfile`, `padrec` | input.c:58, 139, 162 | scripted pad, pad file playback, recording |
| `shots`, `shotmax`, `shotfrom`, `scrshot`, `shotbottom` | gpu.c:6482-6485, stereo.c:108, menu.c:736 | EFB shots, top-screen shots, bottom-screen shots |
| `shotat`, `fxshots`, `btlshots` | test_gallery.c:130-135 | gallery shot frames |
| `fx`, `fxargs`, `fxgap`, `fxwait` | test_gallery.c:201-222 | effect spawns |
| `battle`, `battlewait`, `btlauto`, `btlmoves`, `btlstep` | test_gallery.c:594, 599; test_battle.c:72-80 | battle starts and autopilot |
| `marioat`, `marioat2..N`, `marioatwait`, `hp`, `items`, `gsw`, `gswf`, `coins`, `piantas`, `swwatch`, `hitpos` | test_systems.c:239-327 | systems test set-up |
| `mash`, `msgstep`, `msgdelay`, `msgkeys`, `nomash` | test_systems.c:469-543 | message autopilot |
| `fonttest` | test_font.c:171 | SJIS font test |
| `stereoforce`, `stereosep` (Ap above) | stereo.c:91 | simulated 3D slider |
| `gxclearrgb`, `gxscribble`, `vramfail` | gx_misc.c:384, gx_dlcache.c:198, vramtex.c:128 / gpu.c:1714 | clear colour, cache scribble test, forced linear copy targets |
| `linfail` | gpu.c `plat_linfail` (stream_alloc, tex_init_lin, mip init, tex_create_target) | TEMPORARY (added 2026-12-01, Debug only, default 0): every Nth linear allocation fails; remove after the allocation-failure audit (PORT_3DS_60FPS_PATH item 1.4) is accepted |
| `gpuhangtest`, `gpuhangrecover`, `gpuhangtimes` | gpudump.c:215, gpu.c:6559-6560 | pretend GPU hang and recovery |
| `crashtest`, `crashframe`, `crashaddr`, `crashshot` | crash.c:135-142 | crash handler tests |
| `lowmem` | boot.c:448 | boot with less than the required heap |
| `svinstall` | boot.c:406 | installs the ctr-devkit supervisor (console 2026-11-30: bricks game boot until removed, console_pulls/20261130_luma) |
| `texfilter` | gx_tex.c:1858 | forces the texture filter option (U `texfilter`) |
| `resmode` | gpu.c `plat_gpu_init` | forces the resolution mode option (U `resmode`; 0..4: 4 Performance, the 400x304 EFB of stage 11), read once at boot. Replaces the A/B switch `efbnative` (branch `resmodes`, 12-01; its 608x240 mode is gone). The test tools add `resmode=0` to every run that names no mode (run_azahar.py, run_hw.py, hw_baseline.py `run_switches`, console_session/session.py `entry_for`), so a saved option never changes a test; hw_baseline configs `R0`..`R3`, `BR0`..`BR3` |
| `stopframe` | gcdebug.c:602 | GameCube debug DOL only |
| qtmbench: `quick`, `budget`, `trials`, `window`, `chase`, `nopte`, `nocore1`, `nocore2`, `autoexit`, `only`, `norun` | qtmbench/source/main.c:185-256 | qtmbench CIA (separate tool; also reads `gpucore`, `devupdateport`, `gpuprobe`, `probe*`) |

### U: user options (options.txt, `plat_opt_get`)

| Key | Where | Def |
|---|---|---|
| `debugmode` (old key `retail`) | options.c:67, switches.c:145 | auto |
| `devupdate` ("Dev server", Debug tab) | devupdate.c:58 | unset |
| `pad_a` .. `pad_start`, `cstick` | options_ttyd.c:50-58 | GC layout, C-stick nub |
| `stereo3d`, `hud`, `texfilter`, `quality` | options_ttyd.c:61-65 | on, full, game, auto |
| `resmode` ("Resolution", Settings and Display tabs; applies after Reboot Game) | gpu.c `plat_gpu_init`; options.h `PLAT_OPT_RES_*` | 0 GC Native (4 Performance: 400x304 EFB, the 60 fps mode) |
| `volume` | options_ttyd.c:67 | 100 |
| `language` (PAL) | options_ttyd.c:74 | 0 |

## Counts

| Verdict | A | Ap | D | T | U | Total |
|---|---|---|---|---|---|---|
| REMOVE-KEEP | 9 (5 removed in R1; gxrecfuse and gxreclgroup went with R2) | 1 (gxbatchkb, removed in R1) | | | | 10 |
| REMOVED in R2 (see the removal record) | 2 (gxthread, gxpipeline) | 6 (gxthreadsplit, gxthreadsplitat, gxthreaddedup, gxthreadrel, gxthreadkb, gxrecfuseparts) | 2 (gxnull, gxphase) | | | 12 |
| PENDING-CONSOLE | 60 (`pacing` decided and removed; with `gxckheld`) | 27 | | | | 87 |
| KEEP | | | 72 | 77 (11 of them qtmbench's) | 18 option keys | 149 switches + 18 keys |
| Total | 71 | 28 | 72 | 77 | | 248 switches |

Of the 60 PENDING A switches the evidence leans KEEP for 24, DELETE for 8 (`gxstatever`, `gxbbox`, `gxstatededup`,
`dlspread`, `gpusyncall`, `arqspin`, `discbatch`, `discra`); the other 28 have no lean (new, hardware-only, or tied to K).

## Dependency chains

- `gxone=1` implies `gxonehop=1`, which implies `gxdirect=1`; `gxone=2` raises the internal `gx_opt_dirty` to 2
  (the dirty-class checks that were `gxdirty=2`; R1).
- `gxchunk` needs `gxone=1` (not 2), `gpufence=1`, no `gpudrawcut`/`gpudrawskip`; its frame list is `2 x gxonehopkb`; `gpuplace`
  reserves the frame-list placement when `gxchunk` is on (`plat_gpu_place_manifest`).
- `gximmfl` needs `gxchunk`; `nanim` needs `gximmfl` (`nobj_available`).
- `gxckheld` needs `gxchunk` (else ignored); with `gxcall` it acts only on the uses that are copied, not called.
- `nmap` needs `gxone=1`, `gxchunk` 1 or 2, `gxcache` + `gxbatch` on, `gxstatededup=0`.
- `gxlobj` acts in the cache (`gxcache` > 0) (its game-side index in the record's dedup went with R2).
- Batches (no switch since R1) are off with `gxcache` != 1 or `gxscribble`. The pre-decoded state calls (gxsdl, no
  switch since R1) run on a cache miss; `dlspread` acts through `gxcache=1`.
- `gxfifo` is active only with no `gxstatededup`, no display list being recorded and no open primitive.
- `texasync` needs `textrust=1`; `texdt` needs `gpufence=1`.
- `gxvsh=0` makes `gxvshimm`, `gxvshlit`, `gxvshtg`, `gxvshbbox`, `gxvshs16`, `gxvshdecal`, `gxvshk`, `gxvshkb`, `gxvshib` moot.
- `gpuclean` implies `gpustore`; `gpuplace` implies `qtmgpu`; `vramfail=1` turns `vramtex` off; `vramtexreserve` is also the
  gpuplace VRAM budget (gpu.c:6463), so it outlives `vramtex` if gpuplace stays.
- `ndspstreams` needs `ndspvoices`; `mapdispjob`, `texasync` and `jobw1` run through `plat_job` (`jobs=0` runs them inline).
- Verify modes used as gates by pending switches: `gxbatch=2`, `gxcache=2` (gxlobj, nmap), the dirty-class verify (through
  `gxone=2`), `gxstatecache=2`. They stay until their dependents are decided, then go with their switch. Since R1 `gxbatch=2`
  and `gxstatecache=2` are the only values of those switches still read.
- Tools: `hw_baseline.py` has no `C3` config and no HAZARD set since R2; `old` turns off switches that R3 deletes (R1's left it
  in 0727eecb). `gx_perf_ab.py` and `hw_baseline.py` parse the `gxthread 0 frame N: game us: frame .. busy .. fences .. idle ..
  | render ..` line (the `translator` and `rec` fields went with R2) and the `gxthread   split frame` line.

## Removal batches and order

One agent per batch. Each batch: delete the switch reads, the losing path, the `=2` verify (unless a gate above still needs it),
the switch rows in PORT_3DS_TESTING.md, and fill the "Removed in" column below. Gate for every batch: build dev and release,
`DAB` of the default config, the new build against the build before (must be byte-identical), and a short sweep `--area tik`.

| Batch | Switches | Files | After | Notes | Removed in |
|---|---|---|---|---|---|
| R1 GX front, owner-decided | `gxdirty`, `gximmdirect`, `gxsdl`, `gxstatecache`, `gxbatch`, `gxbatchkb` | gx_draw.c (`gx_opts_init`, `build_state`, `vsh_state`, `ensure_state_body`), gx_state.c (setter bodies), gx_pipe.c (`GXEnd`, `draw_from_reader`, `imm_direct`), gx_nobj.c, gx_dlcache.c (`bat_init`), gx_rec.c (`gx_rec_fast_update`, `gx_rec_init` top; the file is gx_frame.c now) | - | keep `gx_opt_dirty` as an internal level that `gxone=2` can raise; keep `gxbatch=2` and `gxstatecache=2` until gxlobj/nmap are decided; drop the `gxonehop`/`gxone` lines that force gximmdirect | 0727eecb |
| R2 record path, console-decided (**done 2026-12-01, branch `delr2`**; see the removal record) | `gxthread`, `gxpipeline`, `gxthreadsplit`, `gxthreadsplitat`, `gxthreaddedup`, `gxthreadrel`, `gxthreadkb`, `gxrecfuse`, `gxrecfuseparts`, `gxreclgroup`, `gxnull`, `gxphase` | gx_rec.c (ring, translator thread, fences, `consume`, dedup, fuse, list groups), gx_internal.h and gx_state.c (REC macros, `gx_rec_fast.w`), gx_pipe.c (`run_pending_raw`), gx_dlcache.c, gx_misc.c (`gx_copy_disp`), gx_perf.c, gx_own.c, gx_ret.c, gx_draw.c (`gx_opts_init` checks), memplace (`gx ring` placement), tools/port3ds/hw_baseline.py (rebase `C3`-based configs), runbook | R1 (both edit `gx_rec_fast_update` and `gx_rec_init`) | keep the `gxthread N frame` stats line and its name; frees the 4 MB ring; the largest speed item: the setters lose their inlined record path (GX_PERF.md 1497). Then re-measure `gxfifo` | |
| R3 back end and textures, owner-decided | `gxdirect`, `texfast`, `texasync`, `tex16` | plat/gpu.c (`plat_gpu_init`, `direct_init`, `apply_state`, `direct_*`), gx_tex.c (`gx_tex_init`, `fast_try`, `handle_for_*`, `pick_format_ex`) | - (disjoint from R2; may run beside it) | `gxonehop` forces `gxdirect=1`: drop that line; `texasync` keeps its `textrust` coupling until textrust is decided | |
| P1 native GX (after console K/I/nmap/nanim runs) | leaves first: `nanim`, `nmap`, `nmapkb`, then `gximmfl`, `gximmnow`, `gxchunk`, `gxchunkkb`, `gxone`, `gxonehop`, `gxonehopkb`, `gxlobj`, `gxfifo` | gpu.c (gxonehop, gxone, gxchunk, gximmfl sections), pica_enc.c, pica_model.c, gx_draw.c, gx_vsh.c, gx_ret.c, gx_nobj*.c, animdrv.c, mapdrv.c, gx_lobj.c, gx_state.c | R1, R2 | if K loses with nmap/nanim too: delete the whole chain, top-down from nanim; if it wins: keep it and then delete the per-draw paths it replaces | |
| P2 GX defaults on (after `front0`, `vsh0`, `gxvsh0`, `trust0`, `copy0`, `gxcache0`, `fence0`) | `gxfogcache`, `gxfogramp`, `gxunlit`, `gxvsh`, `gxvshimm`, `gxvshlit`, `gxvshtg`, `gxvshbbox`, `gxvshs16`, `gxvshdecal`, `gxvshk`, `gxvshkb`, `gxvshib`, `gxcache`, `gxcachekb`, `gxtrust`, `textrust`, `gxmerge`, `gxurow`, `gxstatedelta`, `gxflushrender`, `gpufence`, `copyfull`, `copyevict`, `rot` | gx_draw.c, gx_vsh.c, gx_dlcache.c, gx_tex.c, gpu.c (`rot_rows`, `vsh_cull`, `efb_to_target_rect`) | R1-R3 | `gxflushrender` with `gpuclean` (P4); `rot` after one `gputest` look | |
| P3 lean-delete set (after `lean1`, `sync1`, LOADP runs) | `gxstatever`, `gxstatededup`, `gxbbox` (+ `gxbbox_verify`), `dlspread`, `gpusyncall`, `texcompact`, `texlodbias` | gx_draw.c, gx_state.c, gx_rec.c, gx_misc.c, gx_dlcache.c, gx_tex.c, gpu.c | R1, R2 (gxstatededup sits in `dd_same` and the REC macros) | `gxbbox` needs an owner call, not a console run | |
| P4 GPU memory and coherency (hardware-only) | `gpuplace`, `qtmgpu`, `noqtm`, `gpustore`, `gpuclean`, `peekinval`, `vramtex` + 4 params, `efb608`, `texdt` + 3 params | memplace.c, gpu.c, vramtex.c, stereo.c | R3 (gpu.c) | `place` (D) stays as the placement tool | |
| P5 cores, game parallel | `gpucore`, `cpulimit`, `jobs`, `jobw1`, `jobcore`, `jobprio`, `jobcore1`, `jobprio1`, `jobspin`, `jobtakeover`, `mapnameidx`, `mapdispjob`, `mapdispgrain`, `yieldsleep` | job.c, boot.c, gpu.c, vblank.c, menu.c, nameidx.c, mapdrv.c, os_thread.c | R2 (the hw configs) | needs the rebased `g1`, `parD`, `allD` configs; (`pacing` is plain code) | |
| P6 loads and audio | `dvdsettle`, `aramfast`, `arqspin`, `discbatch`, `discra`, `ndspvoices`, `ndspstreams`, `ndspcachekb`, `audiobatch` | vi.c, ar.c, disc.c, game/audio.c, plat/audio.c | - | LOADP and AUD runs | |
| P7 stereo tuning | `stereosep`, `stereoconv`, `stereogrid` | stereo.c | - | console 3D view by the owner | |

## Hot path

No hot path calls `plat_switch_*` itself: every per-call or per-frame caller caches the value at its first use (a static set
from -1). `plat_switch_value`/`plat_switch_int` are not cached and scan the switch text, but only at init. The per-call cost
that removal takes away is the cached flag's test, the dead branch, and the code-size of the off path (L1-I is 16 KB).
Lazy first-use tests stay in per-call code until removal: `nanimDraw` (per shape draw), `portMapDispJob`, `OSYieldThread`
(`yieldsleep`), `dma_ticks` (`aramfast`), `port_spin` (`arqspin`), `PADRead` (`padlog`).

Top 10 by calls per frame (gor_01/pik_00 counts from GX_NATIVE.md section 1 and the gate tables):

| # | Switch | Where the flag is tested | Per frame | What removal gives |
|---|---|---|---|---|
| 1 | `gxthread` (`gx_rec_mode`, `gx_rec_fast.w`) | the record word in every GX setter, `gx_rec_list`, `gx_rec_state_list`, fences | ~18-21 K setter calls, ~5 K list calls | **done in R2**: the record path left the 121 setters; 4 MB ring freed |
| 2 | `gxonehop` (`s_onehop`) | 70 tests in every `plat_gpu_*` state, uniform and draw call | every draw and state change | one path in the back end |
| 3 | `gxfifo` (`gx_rec_fast.fifo`) | dispatch in 36 hot setters | ~22 K setter calls | Azahar: `gxfifo=0` costs +1.0-1.2 ms against the base build |
| 4 | `gxdirty` (`gx_opt_dirty`) | setters (`touch`, `chan_*`, viewport), `build_state`, `vsh_state`, `ensure_state_body` | every setter and draw | no full-rebuild branch (done, R1 0727eecb: the setters' test is gone; one `== 2` test per state build stays for `gxone=2`) |
| 5 | `gxstatededup` (`gx_opt_statededup`) | `rec()` in the setters, texture object loads, `GXProject` | every setter | one less test per setter; unblocks gxfifo and nmap |
| 6 | `gximmdirect` (`gx_opt_immdirect`) | `GXEnd`, `draw_from_reader`, `imm_direct` | ~1 150 immediate draws (pik_00) | no GxVertex decode branch (done, R1 0727eecb) |
| 7 | `gxcache`, `gxbatch`, `gxtrust`, `gxlobj` (`s_enabled`, `s_bat_on`, `s_trust`, `s_lobj`) | `gx_dlcache_call`, `call_slow_body`, `chain_first` | ~5 K list calls | one cache path |
| 8 | `gxdirect` (`s_direct`) | `apply_state`, `direct_draw`, `direct_unif_flush`, `vsh_apply_const` (render thread) | every draw | no citro3d draw branch |
| 9 | `gxone`, `gxchunk`, `gximmfl` (`s_one`, `s_chunk`, `s_immfl`) | `oh_draw`, `plat_gpu_set_state_dirty`, `submit` | every draw | one draw writer |
| 10 | `gxmerge` (`s_merge`) | `plat_gpu_draw`, `plat_gpu_vsh_draw`, `plat_gpu_vsh_drawl`, `plat_gpu_imm_end` | every draw | merge always on |

Also per draw or per call: `gxurow` (`vunif_u` per uniform row), `rot` (`rot_rows`, `vsh_const_rows`, `vsh_cull`), `gxvsh` and
`gxvshimm` (route per immediate draw), `gxvshdecal` (`gx_vsh_route`), `gxvshtg` (`vsh_prepare`), `gxstatever` (`touch_xf` per
matrix load), `gxsdl` (`gx_call_list`; removed in R1), `texfast`/`textrust` (`fast_try`, `handle_for_impl` per texture load), `gxunlit`
(`transform` per CPU vertex), `gxstatedelta` (per state set).

## Found during the audit

1. **`dlspread` default:** the code reads `dlspread` with default 0 (gx_dlcache.c:199). Commit e18bc6d5 set 1500; merge d6f023e2
   (2026-11-27) set it back to 0 ("cost 0.4-0.9 s per map load, no gain measured"). PORT_3DS_TESTING.md line 222, the "Default
   GX switch set" paragraph and PORT_3DS_GX_PERF.md line 1734 still say 1500, and hw_baseline's `old` config turns it off as if
   it were on. So console D ran with `dlspread=0`. Fixed (branch consolecfg): the docs say 0, `old` no longer sets it.
2. `gxvshbbox`: PORT_3DS_GX_PERF.md line 461 says default 0; the code default is 1. Fixed (branch consolecfg).
3. hw_baseline configs `C3`, `gpucore1`, `par`, `all` are built on the console-hanging C3; the runbook's D1 pairs 1, 4, 6, 7,
   D4 (pik_00 heap check on C3) and D5 (retail on C3) need a D base before the next console session. Fixed (branch
   consolecfg): runbook D1, D2, D4, D5 and the session manifest are on D; the smoke list is
   `tools/port3ds/console_session/smoke.json`.
4. `gxrecfuse` and `gxreclgroup` were owner-decided "on" but no-ops at `gxthread=0`; they went with gxthread (R2).
5. The two `=2` verify modes of K (`gxchunk=2`, `gximmfl=2`) were never run on the console (runbook D1 item).

## Owner calls proposed

For the planner to ask (AskUserQuestion), not decided here:

1. Delete the whole record path (`gxthread` and 11 children, batch R2) on the strength of the C3 console hang and D's 9.2 ms core 0? (Owner 2026-12-01: yes; done, branch `delr2`.)
2. Delete the `gxbbox` alternatives (`cache`, `hull`, `corners`): no scene ever takes them, so no console run can decide them.
3. Group runs (`front0`, `vsh0`, `lean1` and the others above): accept one console pair per group as the decision for every member?

## Removal record

Fill one row per switch when its batch lands (the AGENT_RULES "removal commit" column).

| Switch | Added | A/B status | Decision | Removal |
|---|---|---|---|---|
| `pacing` (0 old, 1 new; default 0) | branch `pacing`, 2026-11-30 | Console A/B 2026-12-01 (build 964, defaults): gor_01 render thread 14.9 -> 9.2 ms, frame 50.5 -> 50.2 ms; battle frame 39.5 -> 34.3 ms, shown 25 -> 27 per 60 vblanks | 1 wins | branch `pacingwin` 2026-12-01: `s_pacing` and the `!s_pacing` terms deleted, `pace_before_present` unconditional, counters kept, `P`/`KP` dropped from hw_baseline.py and collect.py, manifests PC/GP updated (PC: D vs K; KPS = `gxone=1 gxchunk=1 gxsubmit=1`). Azahar: determ gor_01 6/6 identical to the old build with `pacing=1`; gor_01 and battle run, dropped 0; exit to HOME ends clean |
| `gxthread` (0-3; default 0) | 9f1a7f9b, 2026-11-22 | Con: C3 (`gxthread=2 gxpipeline=1`) hangs the console GPU (gor_01 f856, pik_00 f835); D (0) core 0 9.2 ms; GX_NATIVE.md section 5: obsolete | owner 2026-12-01: delete, plus no extra frame of latency | **REMOVED** (branch `delr2`, 2026-12-01): the record ring, the translator thread (`gxtranslate`, core 2), `gx_game` (the shadow state), the REC record branches in the setters, `consume`, the dedup of the record, `gx_rec_call/list/prim/prim_direct/raw/state_list`, the fences of the record (`gx_rec_fence`, `excl_begin/end`: the call sites in gx_misc.c were all under `gx_rec_on()`; the fence points of gxsplit are `gx_split_fence`), the verify mode 3 (getter, list-byte and late-read checks), `gx_draw_prim_ring`, `gx_vsh_gimm_*`, `gx_imm_rec_ok/count`, `gx_dlcache_spans`, the `gx ring` placement (4 MB of heap back), `PLAT_PMU_TRANSLATOR`/`PLAT_PMU_PRESENT`. gx_rec.c is now gx_frame.c (the setters' mode word `gx_set_mode`, the statededup table, the memory hooks, `gx_quiesce`, the frame stats). gxthread=1 was a mode of the same record (the game thread replayed the ring at fences): it went too. `gxthreadstats` stays (the line is `gxthread 0 frame N:` without the `translator` and `rec` fields). |
| `gxpipeline` (0) | 39fe54cc, 2026-11-22 | Con: part of the C3 hang | owner 2026-12-01: no pipelining (no extra frame of latency) | **REMOVED** (branch `delr2`) with gxthread |
| `gxthreadsplit` (1), `gxthreadsplitat` (-1) | 9f1a7f9b, 2026-11-22 | children of gxthread=2 | with gxthread | **REMOVED** (branch `delr2`): the hill-climbing split of direct and recorded lists |
| `gxthreaddedup` (1) | 39fe54cc, 2026-11-22 | child | with gxthread | **REMOVED** (branch `delr2`): the record's dedup table (`s_dd`, state-list tables). The apply-side table of `gxstatededup` (`gx_dd_apply_same`, `gx_dd_probe`) stays |
| `gxthreadrel` (1), `gxthreadkb` (4096) | 9f1a7f9b, 2026-11-22 | children | with gxthread | **REMOVED** (branch `delr2`): the release fence of the record and the ring size |
| `gxrecfuse` (1; 2 verify), `gxrecfuseparts` (7), `gxreclgroup` (1) | 6c0dcbf6 / 41379b73 / 2313fd33, 2026-11-26 | no-ops at gxthread=0 (TESTING.md 218, 243) | with gxthread | **REMOVED** (branch `delr2`): fused state lists, the vertex-description log, list groups |
| `gxphase` (0, Debug), `gxnull` (0, Debug) | - | translator phase timers; record and drop | with gxthread | **REMOVED** (branch `delr2`): `gx_ph_*` hooks (dlcache, draw), `GPH_*` |
| `efbpack` (0 old, 1 packed D24S8, 2 packed D24; default 0) | branch `vrampack`, 2026-11-30 | Azahar: byte-identical EFB and screen shots against 0; console A/B open (`hw_baseline.py --configs D,E1,E2,VT,EV2`) | - | Winner 2 (or 1): make the packed layout plain code: delete `s_efbpack`, the `!s_efbpack` branches in `plat_gpu_init`, the separate `SCRATCH_BYTES` allocation, the `s_efbpack` test in `draw_rect_quad` and `present` (keep the packed side); keep `s_depth24` only if 2 wins (else drop it and the D24 branches in `capture_depth` and stereo.c `read_grid`/`s_depth_tex`); drop `E1`/`E2`/`VT`/`EV2` from hw_baseline.py; also delete `efb608` (below). Winner 0: delete `efb_pack_create`, `EFB_WIN_*`, `s_clip_y0/y1` (back to `REGION_H`), `s_win_m0/rows`, `s_depth24`, `s_scratch_in_screen`, the StereoInit fields `win_m0/win_rows/depth24`, the configs. |
| `vramtable` (default 0), `vramtablect` | branch `vramtable`, 2026-12-01 | Azahar sanity (see its commit); console A/B open (`hw_baseline.py --configs D,E2,vramtable`) | - | Winner 1: the table is plain code: delete `s_vtable`, the `!s_vtable` branches in `plat_gpu_init`, `plat_gpu_tex_create_target`, `vram_largest_kb` (also the `efbpack` switch, see its row: the packed layout is the only one), the `vramtex` non-table arena paths (`vt_make_arenas`, `vt_make_arena_placed`, `s_policy` VRAM tier, `plat_memplace_vram_open`, `plat_place_release/retry`) and `s_table_want` (promotion by bytes sampled becomes the only rule); keep `vramtablect` only if a recipe is worth tuning, else make the default recipe a constant. Winner 0: delete `plat_vtable_*` in memplace.c, `s_vfixed`, `s_vtable`, the stereo `stereo_vram_*` hooks, `ct_table` / `plat_vt_note_target`, `s_table_want`, `vt_score`. |
| `resmode` (replaces `efbnative`; user option "Resolution", the switch is its test alias: 0 GC Native, 1 GC Wide, 2 3DS Native, 3 3DS Wide, 4 Performance: the GC Native picture in a 400x304 EFB, branch `efb400`; default the option, 0) | branch `resmodes`, 2026-12-01 | Azahar (see the branch commit); console GPU ms open (`hw_baseline.py --configs R0,R1,R2,R3`; `console_session/resmodes.json`, not run). GC Native is the picture-identity reference (byte-identical to the base); the other modes are compared by game state (`gwdump`) and GPU ms | KEEP: a user option, exempt from removal (AGENT_RULES "Switch lifecycle") | Nothing to delete after the console run: the switch stays as the tools' pin (`resmode=0`). If a mode is dropped: remove its name from `k_res_names` (options_ttyd.c, gpu.c) and its `PLAT_OPT_RES_*`; dropping both wide modes also removes `gx_wide_update`'s widening, `proj_g/vp_g/wide` stay as plain copies or go with it, `build_sci`'s wide branch, `port3ds/widescreen.h` and its game-side uses (mapdrv, mobjdrv, fadedrv). |
| `efb608` (default 0) | 2026-11-29 (QTM.md "The EFB as 512x608") | Azahar: not byte-identical (13-660 pixels a frame); console A/B was approved | superseded by `efbpack` (same VRAM saved or more, identical picture) | Delete with the `efbpack` decision: `s_efb608`, `s_target_h`/`s_region_h`/`s_efb_xoff` back to constants, `VIEW_V0`, StereoInit `target_h`/`region_h`, the present's `k` scale, manifest item D6. |
| `gxckheld` (0 full chunk copy, 1 head only where not held; default 0) | branch `kslow`, 2026-12-01 | Azahar identity and verify (docs/PORT_3DS_KSLOW.md); console A/B open (step KH: D, K, Kheld) | - | Winner 1: delete `s_ckheld` and the switch read; the held branch becomes the copy path of `plat_gpu_chunk_draw`; keep `CkHdr.lay_n/sc_n`; keep the `gxckheld frame` counters only if Debug-stats want them. Winner 0: delete `s_ckheld`, `s_ckhst`, its log line, `CkHdr.lay_n/sc_n`, the held branch and the scale-row update before `oh_unif_flush`, the `Kheld` config and step KH. |
| `stalltest=F,MS[,g\|d]` (Debug mode, default off; TEMPORARY repro) | branch `hangstall`, 2026-12-01 | Azahar: runs (200/1000/3000 ms render, 1000 ms g, 1000 ms d: game goes on, a 3000 ms stall logs the 2 s wait line and no GPU reset); console repro open (`tools/port3ds/console_session/stall.json`) | - | After the console runs: delete `s_st_*`, `stall_init`, `stall_card_write`, `stall_point` and its two calls (render_record, plat_gpu_frame_end) in plat/gpu.c, and stall.json. No winner: a repro tool, not an A/B. |
| `sincosfast` (0 newlib, 1 port_sincosf; default 0) | branch `sincos`, 2026-11-30 | host accuracy done; Azahar sanity (runs); console A/B PENDING (microbench rows in calib, then hw_baseline) | - | Winner 1: delete the `s_sincosfast` test and the `sinf`/`cosf` branch in `gen_mtx.py` (`port_sincos_sw` calls `port_sincosf` only). Winner 0: delete `port3ds/game/port_sincosf.c`, its header, the calib rows, the gen_mtx substitution. |

R2 gate (Azahar, dev build, base = port3ds eb5f5734): see the commit message of branch `delr2` for the determ results. gxsplit keeps what it used of R2:
the fence points (`gx_split_fence`, GXF_* causes; GXReadDrawSync, GXDrawDone, GXClearBoundingBox/GXReadBoundingBox, GXPeekARGB,
GXInit, memory release, dlcache and nmap frees), `gx_quiesce` (was `gx_rec_quiesce`: gxback's copy registry rule) and the
per-frame fence counters (`gx_frame_fence_add`).

`efbpack`: plat/gpu.c `efb_pack_create`. The EFB target keeps the 512x1024 geometry of 0 (same viewport, scissor, texel
coordinates), but only memory rows 312..935 (viewport rows 88..711: the 608 EFB rows, the black row each side the
bilinear copies read, rounded to tiles) are allocated; the declared rows around them are other VRAM that the GPU
never touches (draws scissored to the rows, the present scissored to the picture, clears clamped, copies, captures and
stereo read the window only). The copy scratch lives in the screen target's memory (cleared again after a strip copy).
2: depth D24 (stencil is never used). VRAM free at boot (Azahar): 1510 KB (0) -> 3678 KB (2), largest block 2112 KB.

The `pace` log line and the HUD's `shown` / `lat` fields (plat/gpu.c, "Frame pacing") are Debug-mode counters, not switches.

`stalltest`: plat/gpu.c, "stalltest". At game frame F one stall of MS ms: the render thread sleeps where gpudump writes
its files (in the present record's frame, before C3D_FrameEnd); `,g` the game thread sleeps at the end of frame F;
`,d` the render thread writes a file with stdio for MS ms or 8 MiB, then deletes it. Once per boot. No `hangfix`
switch was added: the hangstall fixes (sticky `s_done`, GPU reset only in render phase 1, render thread parked after
`gpu_abort`, watchdog held during the gpudump write, the exit hand-back) are plain code.

`ablate=a,b,c`: port3ds/game/ablate.c, default off. Debug-mode ablation (cb:addr, cball, GT slot, GT2 name) for measurement runs; game state changes. A debug tool under the Debug-mode master switch, so no removal is needed (docs/PORT_3DS_60FPS_PATH.md, "LTO ablation bounds").

`plmap` (0, 1, 2; stage 3 of docs/PORT_3DS_PICA_RENDER_DESIGN.md): port3ds/game/gx/gx_plist.c `pl_init`, read at the first nmap part. TEMPORARY, kind A. 1: a display-list map part is one state event with the flag F_PL (the words its setters marked, the item pointer `PlItem`, the batch token and trust generation); the game side applies the item's delta to `gx` without marks (`gx_ret_apply_q`), the words side (`dec_pl` in gx_split.c, `gx_dlcache_pl_w` in gx_dlcache.c) applies the same delta, puts the classes in force, checks the batch's vertex state, opens and closes the batch and makes the after step. 2: as 1, and every part also runs the GX path's state calls on the state before it and compares the two GX states (the `nmap=2` check; the `nmap verify` line); use with `gxchunk=2` for the register-file compare of the chunk. Needs nmap=1, gxsplit and gxchunk; otherwise off (one log line). Lit and TEV-callback parts and the nmap GX fallbacks are not covered (they take the nmap path). Evidence: see docs/PORT_3DS_PICA_RENDER_DESIGN.md "Stage 3 status". Console: tools/port3ds/console_session/plmap.json (SP against SP plmap=1). Verdict: PENDING-CONSOLE. Removal: the winner becomes plain code, the nmap apply/class/mesh steps stay for the parts plmap does not cover.

`mapgpu` (0, 1; `mapgputier` 0 auto / 1 linear / 2 QTM, `mapgpukb` KB per arena half): port3ds/plat/gpu.c `ck_init`, `plat_gpu_chunk_build`, `plat_gpu_chunk_draw`; the QTM reservation is in plat/memplace.c. TEMPORARY, kind A. 1: batch chunks (gxchunk=1, gxone=1, not gxcall) hold their layout block, cull word and scale rows (as gxckheld=1, which it turns on), are built from copies in a map arena (two halves, QTM on the console when it has room, else linear; vertices and absolute u16 indices; one ATTRIBBUFFERS_LOC and ATTRIBBUFFER0_OFFSET for the arena, so a chunk changes only INDEXBUFFER_CONFIG and NUMVERTICES) and merge draws of one chunk with equal layout, scales and contiguous indices into one packet. Log lines `mapgpu frame` / `mapgpu store` / `mapgpu copies` / `mapgpu layout` with gxthreadstats=N. Evidence: docs/PORT_3DS_GPUCOST.md section 9: gor_01 frame words 74 204 -> 56 520, attribute-buffer block 271 -> 70, fixed-attribute sets 541 -> 132; determ gor_01 6 of 6 identical (Azahar); pik_00 B not run. Console: tools/port3ds/console_session/mapgpu.json (M0 against M1, M2, M3). Verdict: PENDING-CONSOLE. Removal: the winner becomes plain code (the gxckheld part of it joins gxckheld's fate); the arena stays only if QTM beats linear.
