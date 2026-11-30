# Path to a locked 60 fps on the New 3DS (2026-11-30)

Analysis and plan. No console was available: the sources are the console logs in `docs/console_pulls/` and
`build/hw-baseline*/` (full logs of the same runs), the code, and Azahar ratios. Every "est." is an estimate with its
basis next to it. 60 fps is a hard release gate; the game frame is one top-screen vblank, 16.72 ms.

## 1. Findings that change the plan

1. **The console frame times in the handoff are not gor_01 or pik_00. They are the boot screens.**
   `hw_baseline.py` counted the windows that end at game frames 781, 841 and 901 because the warp is at about frame
   595 in Azahar. On the console the warp came at frame 770 to 802 (`warp: pik_00 (switch) at game frame 770`, build
   #790; 800 and 802 in the C3 runs of #745). In the D and K runs the counted windows show 30-31 draws per frame
   (`gxdirect frame 840: per frame 31 draws`) and no `warp:` line before frame 901. So "gor_01 17.3 / 9.2 / 5.1",
   "pik_00 17.2 / 9.0 / 3.8" and "K 17.5 / 11.7 / 2.6" all describe the logo and title screens.
   No steady-state console number exists for any map.
2. **"Core 0 busy 9 ms" is about 1.8 ms of work and about 7 ms of waiting for the GPU.** `busy` is the frame time
   minus the retrace wait (`gx_rec.c` `gx_rec_frame`, idle starts at the draw sync after `GXCopyDisp`). It includes
   the time the game thread is blocked in `GXCopyDisp` -> `plat_gpu_frame_end` -> `submit` (`wait_idle`, then
   `gpu_fence_wait`). The C3 run of the same screens shows it split: game thread 1.6 ms, translator 8.2 ms of
   which 7.4 ms inside copydisp.
3. **"The console is 2.4x faster than Azahar" is wrong.** It compared the console's boot screens with Azahar's
   gor_01. Like for like (build #797, defaults, boot screens, the `pace 0:` lines of both logs): the frame ends
   1.77 ms after the vblank on the console (33.44 - 31.67) and 1.39 ms after it in Azahar (33.44 - 32.05). The
   console game thread is about **1.0 to 1.3x slower** than Azahar's time, not faster. Azahar's gor_01 at defaults
   is 32.0 ms of core-0 work, pik_00 about 43 ms (sanity doc): on the console these scenes are probably at 20-30
   fps from the CPU alone (est.; not measured).
4. **The GPU is a real limit, and Azahar shows none of it.** Azahar's GPU wait is 0.02 ms. On the console the render
   thread waits 5.9 ms for the GPU on the boot screens (31 draws), 8.6-9.1 ms in the demo after the title (`dmo_00`), and
   13.8 ms per frame in the demo's 30 fps windows.
5. **The render thread is 3x slower on the console**: 3.4-3.5 ms for the 31-draw boot screen against 1.1-1.2 ms in
   Azahar, and 1.0 ms under K. Most of the difference is citro3d's flush of the whole 32 MB linear heap in every
   `C3D_FrameEnd(0)` (qtmbench: 1.7-2.9 ms per GSP flush of 2 MB or more).
6. **The GPU hang comes 31 to 51 frames after the warp**, not 200-360: warp 770 -> hang at 802 (#790 pik_00 D); warp
   802 -> 853 and warp 800 -> 835 (#745 C3). That is the first second of the new map: first texture uploads, copy
   targets, and the frame where the vertex-shader hysteresis (`gxvshk`, 30 frames) moves every group to streams.

## 2. The frame chain today (defaults: `gxthread=0`, `pacing=0`, `gpufence=1`)

| Step | Thread, core | Code | Waits for |
|---|---|---|---|
| 1 Retrace | vblank thread, core 1, priority 0x20 | `plat/vblank.c` `vblank_thread` -> `game/vi.c` `retrace` -> `OSWakeupThread` | `gspWaitForVBlank` |
| 2 Game logic + GX translation into record N (time C) | game thread, core 0 | `VIWaitForRetrace` returns; GX -> `rec_put` in `plat/gpu.c` | - |
| 3 Hand-over | game thread | `plat_gpu_frame_end` -> `submit(1)`: `wait_idle()`, signal, `s_cur ^= 1`, `gpu_fence_wait(seq N-1)` | (a) the render thread finished record N-1; (b) the **GPU** finished record N-1 |
| 4 Queue wait | render thread, core 2, priority 0x2E | `render_record`: `C3D_FrameBegin(0)` | the GPU finished record N-1 (citro3d has one command buffer) |
| 5 Vblank wait | render thread | `C3D_FrameSync()` (first record of a frame, `pacing=0`) | the next vblank of both screens |
| 6 Replay (time R) | render thread | `render_record` body, `present(s_screen)`, `frame_end()` = `C3D_FrameEnd(0)` | the GSP flush of the whole linear heap |
| 7 GPU (time G) | PICA200 | command list, then the display transfer | - |
| 8 Swap | GSP interrupt | citro3d `onQueueFinish` -> `gfxScreenSwapBuffers` | latched at the next vblank |

Timeline, V = a vblank: record N-1 is replayed from V to V+R, the GPU runs it from V+R to V+R+G. The game thread
makes frame N from V to V+C, then blocks in step 3 until V+R+G. The render thread takes record N at that moment and
waits in step 5 for V+16.72.

**Condition for 60 fps today: C < 16.7 and R + G < 16.7.** R and G are serial and start at a vblank. When R + G
passes the vblank, two things happen at once: the game thread leaves `GXCopyDisp` after the retrace it needed, and
the render thread's `C3D_FrameSync` takes the vblank after that. Every frame then takes two vblanks: 30 fps, with
core 0 idle for most of it. The image reaches the screen two vblanks after the frame started.

Console numbers (build #797, defaults, Debug mode on, no switches; `docs/console_pulls/20261130_exitcrash/latest.log`,
`pace 0:` lines; per frame):

| Scene | GPU wait (step 4) | Vblank wait (step 5) | Hand-over at | R + G | Frame end to screen | Shown per 60 vblanks |
|---|---|---|---|---|---|---|
| Logos, title (31 draws) | 5.9 ms | 7.4 ms | V + 3.4 | 9.3 ms | 31.7 ms | 60, sometimes 59 |
| `dmo_00` demo | 8.6-9.1 | 3.2-3.6 | V + 4.3 | 13.3 | 30.0-30.6 | 57-60 |
| Demo, heavier part | 13.8 | 15.2 (to the second vblank) | V + 4.4 | 18.2 | 62-63 | 30 |

Hand-over = 16.72 - both waits (33.44 in the 30 fps row) = max(C, R). The frame end is 1.8 ms after the vblank on
the title and about 3 ms in the demo, so in all three rows **the CPU needs 2-3 ms and the frame is lost on R + G**.

The baseline windows: "frame 17.3 ms" is 58 frames of 16.72 ms and 2 frames of 33.4 ms; 17.84 is 4 such frames, K's
18.39 is 6. With `gxthreadstats=60 livelog` the boot screens lose 2-6 frames per 60; the plain #797 run loses 0-1.
The cause of these single misses is not known (the margin is 7.4 ms); the logging of the measurement is one
candidate, since the misses grow with it.

## 3. Target: three budgets instead of one chain

| Stage | Budget | Today | Needed |
|---|---|---|---|
| C: core 0, game logic + draw front end | <= 13 ms | boot 1.8, demo 3; maps not measured (Azahar: gor_01 32, pik_00 about 43, battle about 24 under K) | native renderers, less memory traffic, parallel subsystems |
| R: build and submit the PICA list | <= 1 ms, outside the GPU chain | 3.4-4.4 ms, serial with G | frame list written by core 0, two list buffers, one submit |
| G: PICA200 | <= 15 ms, overlaps C of the next frame | 5.9-13.8 ms on light scenes | textures and copy targets in VRAM, fewer pixels |

With R out of the chain and the list double-buffered, the condition becomes **C < 16.7 and G < 16.7**, each with
its own vblank, and the latency stays at two vblanks or less.

## 4. Ranked work items

"Console ms" is the estimated saving per frame on the console. Identity: S = game state identical; P = pixels
identical in Azahar `determ`; N = near-identical.

| # | Item | Console ms (basis) | Risk | Identity | Files | Check without a console | Check with one |
|---|---|---|---|---|---|---|---|
| 0 | True baseline: warp-relative windows (done in this commit), work/wait split, GPU time in the log, PICA cost probe | 0; every other number depends on it | low | S, P (tools and Debug-mode counters) | `tools/port3ds/hw_baseline.py`, `plat/gpu.c`, `game/gx/gx_rec.c`, `plat/gpuprobe_mode.c` | `determ_ab.py` unchanged; the new fields print in an Azahar run | `hw_baseline.py --scenes gor_01,pik_00,battle,aaa_00 --configs D` |
| 1 | GPU hang | gate: no stable run without it | high (cause unknown) | S, P | `plat/gpu.c`, `plat/gpudump.c`, `game/gx/gx_vsh.c`, `tools/port3ds/gpu_cmd_diff.py` | `gpu_cmd_diff.py --draws` on the four dumps; fault injection in Azahar | 5x pik_00 with `gxvshk=120`, `gxvsh=0`; the hang dump with the GX command ring |
| 2 | Frame pipeline: `pacing=1`, then the native frame submit (two list buffers, no citro3d frame) | +3.4-4.4 ms of GPU budget (R leaves the chain; R from the pace lines); an overrun costs one repeated frame, not 30 fps (18.2 ms: 30 -> about 55 fps) | medium-high | S, P | `plat/gpu.c` (`render_record`, `submit`, gxchunk/gxone sections) | `determ_ab.py`, `pace 1:` lines (dropped 0), `gxchunk=2` verify | `hw_baseline.py --configs D,P,K,KP` |
| 3 | GPU-read data out of linear memory: `efbpack`, textures and copy targets in VRAM, fixed budgets | G -2 to -5 ms where textures or copy targets are in linear (qtmbench: 1.6x and 4x; dmo G 9-13.8 ms); C -10 to -25 % while the GPU runs (qtmbench contention 1.3-1.9x) | medium | S, P (`efbpack=2`: stereo depth sampling to check) | `plat/gpu.c`, `plat/vramtex.c`, `plat/memplace.c` | `determ_ab.py`; `vramstats`, `linstat` lines | `hw_baseline.py --configs D,E2,VT,EV2` |
| 4 | `gpuclean=1`: no GSP flush of the linear heap per record | R -2 to -3 ms (boot R 3.5 ms against 1.0 under K; qtmbench 1.7-2.9 ms per flush); the caches are no longer invalidated every frame (C and R gain, not measured) | low-medium (hardware-only behaviour) | S, P | `plat/gpu.c` `frame_end`, `plat_gpu_clean` | `determ_ab.py --b gpuclean=1` (passed in the sanity run) | `hw_baseline.py --configs D,gpuclean,gpustore`; `pmu=60` |
| 5 | Core 0 work: `nmap` (1b, jobs), `nanim`, `nspr`, `gxfifo`, then the remainder on core 2 | gor_01 32 -> 11-15 ms, pik_00 43 -> 13-22 (Azahar est. of PORT_3DS_NATIVE_RENDER.md; console about 1.0-1.3x that). Measured so far: nmap -4.1, nanim -1.0 to -7, gxfifo -1.6 ms (Azahar) | high (large) | S; P for nmap, geometry-equivalent for nanim/nspr | `src/` drivers under `TARGET_PORT`, `game/gx/gx_ret.c`, `gx_nobj*.c` | `nmap=2`/`nanim=2` verify 0, `determ_ab.py`, `gx_perf_ab.py` | `hw_baseline.py` D against the native configs |
| 6 | EFB cost: the picture is rendered at 608x480 and shown at 304x240 (2x2 supersampling) | G -50 to -70 % of the fill part at 304x240 (pixel count / 4); less for 16-bit colour or one halved axis. **Owner decision** (today's rule: keep the GC resolution) | medium | S; N (not "a few pixels": no supersampling) | `plat/gpu.c` (`efb_to_target_rect`, scissor, copies, `present`) | Azahar shots side by side; `determ` game state equal | item 0's probe gives the ms; eye test |
| 7 | Present by display transfer with 2x2 downscale from a 480x800 target (the hardware's own path) | G -0.4 to -0.6 ms (one 96,000-pixel textured quad, 4-6 ns per pixel from qtmbench); frees the 288 KB screen target | medium | S; N (rounding of the average) | `plat/gpu.c` `present`, EFB creation, copy paths | `determ_ab.py` with a pixel tolerance | eye test, `pace` lines |
| 8 | Thread placement: submit thread to core 1 once R < 1 ms; core 2 for jobs only; retrace wake latency | 0.2-0.5 ms and less jitter (est., no measurement) | low | S, P | `plat/gpu.c` (`gpucore`), `plat/vblank.c`, `plat/job.c` | runs only (Azahar has no core model) | `hw_baseline.py --configs D,g1` |
| 9 | Hitch census for "locked": single misses on light scenes, map-entry frames, log and SD work on core 1 | removes the 1-3 repeats per second seen at 13 ms R + G | low | S, P | `game/vi.c` (`bench`), `plat/log.c` | - | `bench=F,T` with Debug mode off: frames against vblanks |

Order of work: 0 and 1 first (0 needs one console session; 1 can start from the dumps). 4 and 3 are console A/B runs
of code that exists. 2 and 5 are the large builds and run in parallel. 6 is an owner decision that item 0's probe
informs.

What is not worth doing: moving the fence wait out of `submit` (after item 2 it no longer passes a vblank), and any
further tuning of `gxthread=2` (to be deleted, R2).

## 5. Steps for the coding agents

Rules for every step: one switch per A/B, recorded in `docs/PORT_3DS_SWITCHES.md`; Azahar proves identity only; the
console decides; the switch is removed after the decision. Counters that run only in Debug mode need no switch.

### Item 0: true baseline

- **0.1 (done here)** `tools/port3ds/hw_baseline.py`: for a scene with `map=`, the counted windows start
  `--after-warp` frames (default 180) after the frame in the `warp:` line; a run with no `warp:` line fails with
  "the scene was never entered". Tested on the saved logs: the old D and K logs now give 0 windows.
- **0.2** `plat/gpu.c` `submit()`: time `wait_idle()` and `gpu_fence_wait()` into two game-thread tick counters.
  Add `submit_idle_us`, `submit_fence_us` and a GPU-time sum (`C3D_GetDrawingTime`, already read into
  `s_stats.gpu_us` in `render_record`) to `PlatGpuStats` in `include/plat/gpu.h`. `game/gx/gx_rec.c`
  `gx_rec_frame()`: append to the END of the `gxthread %d frame` line: ` | work %lu wait render %lu wait gpu %lu
  gpu %lu` (work = busy - both waits; per frame averages). Do not change the fields before it (`gx_perf_ab.py` `LINE`
  must still match). `hw_baseline.py`: parse the four fields, add columns "work ms", "wait ms", "gpu ms".
  Check: `run_azahar.py --frames 841 --switches "map=gor_01 story=30 gxthreadstats=60"` prints them, waits about 0;
  `determ_ab.py --a "" --b ""` against the old build identical.
- **0.3** `plat/gpu.c` `plat_gpu_pace_vblank()`: add `gpu avg %lu us` (the same sum) to the `pace` line; extend `PACE`
  in `hw_baseline.py`.
- **0.4** PICA cost probe, inside the game CIA by switch (`plat/gpuprobe_mode.c`, new cases next to the existing ones;
  the game must not start): time N full-target quads through `C3D_GetDrawingTime` for target size {480x800,
  240x400} x colour {RGBA8, RGB565} x depth {D24S8, D24, D16, none} x mode {flat, textured from VRAM, textured from
  linear, blended, depth test + write}; and 30,000 vertices of zero-area triangles through the game's vertex shader
  (`port3ds/shaders/`) with lighting on and off. Output: ns per pixel and ns per vertex, in the probe file. This
  decides items 3, 6 and 7.
- **0.5** Console session (owner go): `hw_baseline.py --scenes gor_01,pik_00,battle,aaa_00 --configs D` on a build
  with 0.2/0.3, Debug mode on. Then `pmu=60` in gor_01 for cycles and data-cache misses per frame (`plat/pmu.c`).
  Replace the wrong rows in `docs/console_pulls/20261130_baseline/README.md`, the handoff and the `pacing`, `gxchunk`
  and `gxthread` rows of the switch ledger ("Con D core 0 9.2 ms" is a boot-screen number).

### Item 1: GPU hang

Facts: the render thread is in `C3D_FrameBegin` (phase 1), so one entry of citro3d's GX queue never completed. The
dumps hold only the command list; the queue also holds the display transfer, texture copies and fills, and nobody has
looked at those. The hang is 31-51 frames after the warp. Linear memory is nearly full after a warp (Azahar: 310 KiB
free after gor_01 -> pik_00; console crash lines: 6.2 and 8.8 MB free in total, largest block not logged).

- **1.1** `python3 tools/port3ds/gpu_cmd_diff.py --draws <bin>` with the `.mem` files for `hang_f801_r810`,
  `hang_f831_r840`, `hang_f852_r853` (in `build/console_pull/20261130_2258/gpuhang/` of the main checkout; never
  commit them). Report every draw whose index range, buffer end or NaN check fails.
- **1.2** GX command ring: `--wrap` `GX_ProcessCommandList`, `GX_DisplayTransfer`, `GX_TextureCopy` and
  `GX_MemoryFill` (as `gfxScreenSwapBuffers` is wrapped in `plat/gpu.c`; wraps are listed in
  `port3ds/CMakeLists.txt`). Keep the last 32 calls (kind, arguments, tick, record seq) in a static ring.
  `plat/gpudump.c` `plat_gpudump_hang()`: write the ring to the `.txt`, and the GPU busy bits read with
  `GSPGPU_ReadHWRegs` (PSC0/PSC1 control, PPF control, P3D interrupt status, command-buffer size and address;
  offsets from 3dbrew "GPU/External Registers" and "GPU/Internal Registers"). The next hang then names the unit
  that did not finish. Check in Azahar with `gpuhangtest=N`: the dump has the ring.
- **1.3** Hysteresis test (console, 5 runs of pik_00 each): defaults, `gxvshk=120`, `gxvsh=0`. If the hang frame
  moves by 90 with `gxvshk=120` or goes away with `gxvsh=0`, the cause is in the first stream draws. Add
  `"vshk120": "gxvshk=120"` to `CONFIGS` in `hw_baseline.py` and both to the smoke list
  (`tools/port3ds/console_session/smoke.json`).
- **1.4** Allocation failure audit: every caller of `plat_gpu_stream_alloc` (`gx_vsh.c:186`, `:708`, `:842`,
  `gx_dlcache.c:992`), `plat_gpu_tex_create*` and the copy-target path must, on NULL, fall back (CPU path, skip the
  draw) and never record a draw with a stale or NULL address. Debug switch `linfail=N` (fails every Nth linear
  allocation in those functions); Azahar gor_01 and pik_00 with `linfail=7` and `gpudump`: `gpu_cmd_diff.py --draws`
  must report no address outside the record's buffers, and the run must not crash. Coordinate with the `linbudget`
  agent (stream and arena sizes): do not change sizes here.
- **1.5** Pitfall checks as rules in `gpu_cmd_diff.py` and a shader review: attribute stride against
  `ATTRIBBUFFERi_CONFIG2`, every shader output component written exactly once, no two consecutive `MOVA`
  (`port3ds/shaders/gx.v.pica`), no depth-only memory fill (grep `GX_MemoryFill` and `C3D_RenderTargetClear` callers),
  command list size against the 2 MB buffer. Run them on the four dumps.
- **1.6** Free-memory facts at the hang: add the largest free linear block and the VRAM free bytes to the crash
  line (`libs/ctr-devkit/crash/crash.c:407`, the `[CRASH] memory:` line).

### Item 2: frame pipeline

- **2.1** Console A/B of `pacing=1` (built; `P`, `KP` in `hw_baseline.py`) with item 0's columns. Expected: frame end
  to screen falls from 31.7 to about 15 ms on light scenes; where R + G is over 16.7 ms the `pace` line shows
  repeats, not "shown 30". Then remove the switch (winner as plain code, `C3D_FrameSync` call deleted or kept).
- **2.2** Census under K (`gxone=1 gxchunk=1 gximmfl=1`): list every command of a steady frame that still goes
  through citro3d between `C3D_FrameBegin` and `C3D_FrameEnd` (the log's `c3d flushes` count and the `C3D_PATH()`
  sites in `render_record`: clears, copies, CPU-path draws, `present`). Output: a table per scene (gor_01, pik_00,
  battle). No code change.
- **2.3** Explain K's boot-screen result with 0.2's fields (console): busy +2.4 ms with render -2.5 ms. It is either
  a longer GPU time or core-0 work; the fix depends on which.
- **2.4** Switch `gxsubmit=1` (needs K): two frame-list buffers; the present and the clear as fixed PICA blocks
  appended to the list; submit = `GX_ProcessCommandList(list[i], bytes, GX_CMDLIST_FLUSH)` + the display transfer on
  a `gxCmdQueue_s` of the port, the swap in its completion callback (keep the `s_pace_swaps` counter). No
  `C3D_FrameBegin` in a frame that has no citro3d command; a frame that has one (2.2's list) takes the old path.
  The game thread waits only when it would write list[i] while the GPU still runs the frame that used it (fence by
  sequence). `gxsubmit=2`: build both and compare the words with `pica_model` (as `gxchunk=2`).
  Check: `determ_ab.py --a K --b "K gxsubmit=1"` identical; `pace` lines dropped 0; `gxsubmit=2` differ 0.
- **2.5** Per-frame GPU-read memory (immediate vertex ring, index arena) in three generations sized by the
  `linbudget` results, so the fence in 2.4 never waits in the steady state.
- **2.6** After 2.4 wins on the console: delete `render_record`'s citro3d replay for the paths 2.2 shows unused,
  shrink `C3D_Init`'s 2 MB command buffer.

### Item 3: GPU-read data out of linear memory

- **3.1** Console: `hw_baseline.py --scenes gor_01,pik_00,battle,intro --configs D,E1,E2,VT,EV2` plus
  `vramstats=60 texstats=60`: bytes of textures and copy targets in linear and in VRAM per scene, G per config.
  `efbpack=2` also needs a stereo look (D24 depth sampling).
- **3.2** With the winner of 3.1 as default: `plat/vramtex.c` promotes every texture bound in the last 60 frames
  while the tier has room (raise `vramtexrate`; order by bytes sampled per frame = draws x texture size as a
  proxy). Copy targets get VRAM first (a render target in linear is 4x slower): size `vramtexreserve` from 3.1's
  peak.
- **3.3** Fixed VRAM table at boot (owner rule) in `plat/memplace.c`: EFB (packed), scratch, copy targets, stereo,
  textures; logged once. No allocation in VRAM outside the table.
- **3.4** `gpuplace=1` console A/B (index arena and frame list in QTM): `hw_baseline.py --configs D,gpuplace,gpuplacek`.
  Expected gain is on core 0 (no CPU slowdown while the GPU reads), so read 0.2's "work" column.

### Item 4: `gpuclean`

- **4.1** Console: `hw_baseline.py --scenes gor_01,pik_00,battle --configs D,gpustore,gpuclean`; render ms and work ms;
  `CDET(;gpuclean=1)` shots by eye (a missing clean shows as garbage vertices or textures).
- **4.2** On a win: `gpuclean` and `gpustore` become plain code, `plat_gpu_clean` keeps only the store,
  `frame_end()` keeps only the store + `C3D_FrameEnd(GX_CMDLIST_FLUSH)`; ledger updated.

### Item 5: core 0

Follow `docs/PORT_3DS_NATIVE_RENDER.md` (steps 1-5) with these additions:
- **5.1** Finish `nmap1b` (per-part class ids, the `nmap=2` batch-check differ), then `nmapjob`. Gate: `nmap=2` state
  and batch differ 0, `determ_ab.py --a K --b "K nmap=1"` identical, `gx_perf_ab.py` core-0 ms.
- **5.2** After 0.5: set the per-scene core-0 target from the console "work" column, not from Azahar's busy.
- **5.3** `gxown` census fix (branch `nspr`), then rank the remainder (shadows 4.0 ms, npc 8.8 ms in gor_01).
- **5.4** If core 0 stays over 13 ms after 5.1 and `nanim`: the remainder's front end on core 2 (`gxsplit`, option B
  in PORT_3DS_GX_NATIVE.md) and the parallel game subsystems (`PORT_3DS_GAMEPAR.md`).

### Items 6-9

- **6** Do 0.4 first. Then one page for the owner: G per scene at 608x480, at 304x240, at 608x240, and with RGB565,
  with two Azahar shots each. Build nothing before the decision.
- **7** After item 2.4: EFB as a 480-wide target, `GX_DisplayTransfer` with `GX_TRANSFER_SCALE_XY` to the
  framebuffer, EFB copies by `GX_TextureCopy` rows. Switch `presentdt`.
- **8** After item 2.4: `gpucore=1` A/B. Log the retrace wake latency (tick in `vblank_thread` against the tick in
  `VIWaitForRetrace` after `wait_retrace`) in the `pace` line first; move the vblank thread only if it is over 0.2 ms.
- **9** `bench=F,T` runs with Debug mode off in each scene: `frames` against `vblanks` is the miss count. For each
  scene with misses, the slow-frame log names the phase.

## 6. Owner questions

1. Console session for item 0.5 (first real map numbers), with the `pacing`, `gpuclean`, `efbpack` and hang runs of
   items 1.3, 2.1, 3.1 and 4.1 in the same session?
2. Item 6: if the GPU stays over budget after items 2-4, is a lower EFB resolution or 16-bit colour acceptable?
   (Today's rule: keep the GameCube resolution.)

## Census for gxsubmit (item 2.2)

Measured in Azahar (dev build, `tools/port3ds/build.sh --dev --no-cia`), config `gxone=1 gxchunk=1 gximmfl=1` (hw_baseline `I`;
`K` in CONFIGS is `gxone=1 gxchunk=1`, and `gximmfl` only changes the immediate draws inside the list, not the citro3d
commands counted here), `gxthreadstats=60`, mono (3D slider off), one record per frame. Counters are Debug-stats only: the
`s_cen` struct in `port3ds/plat/gpu.c`, printed on the `c3dcensus frame N, per frame:` line next to the `gxdirect frame` line, no switch.
Values are per frame, from the windows after the warp scene has loaded (the windows right after the warp show load work:
gor_01 frame 660 had 13 CPU-path draws, battle frame 720 had 41; later windows are constant). Scene logs: gor_01 and pik_00 ran
to log frame 2580 and 2160, battle to 3060; every steady window was identical except as noted.

### Per scene (steady frame)

| Scene | draws in list (`gxchunk uses`) | C3D_FrameBegin / End | clears | copies (strips, TextureCopy) | CPU-path draws | present | stereo warps | `c3d flushes` | state re-sends (`repath`) |
|---|---|---|---|---|---|---|---|---|---|
| gor_01 | 247 | 1 / 1 | 1 | 0 | 0 | 1 | 0 | 1 | 0 (1 in some windows) |
| pik_00 | 367 | 1 / 1 | 1 | 0 | 0 | 1 | 0 | 1 | 0 |
| battle (gon_02, battle=1, btlauto) | 141 | 1 / 1 | 1 | 0 | 0 (1 in one window) | 1 | 0 | 1 | 0 (1 in one window) |

No scene had a mid-frame drain (`drains 0`), a C3D_FrameSplit from a copy (`splits 0`), or a GX_TextureCopy (`tcopies 0`).
`c3d flushes` is the log's `c3d flushes` = the `CMD_OH_FLUSH` site (flush by site: ohflush 1, capture/ohcap/vshdraw/stmark 0).

### What still goes through citro3d, by site (gpu.c line numbers are of this commit's parent plus the counters)

| Command | Site | Per steady frame | citro3d calls | Fixed PICA block in a native list? |
|---|---|---|---|---|
| Frame open | `render_record` (`C3D_FrameBegin(0)`, `gpu_done_publish`) | 1 | `C3D_FrameBegin` (waits for the queue = the fence), `C3D_FrameSync` only with `pacing=0` | Not a command. Replaced by the sequence fence of 2.4. |
| Frame set-up | `render_record`, after FrameBegin | 1 | `C3D_FrameDrawOn(s_efb)` (framebuffer config: colour/depth address, dimensions, format), `C3D_BindProgram`, `C3D_SetAttrInfo`, `rot_uniforms` (2 `C3D_FVUnifSet`), `BufInfo_Init/Add`, `C3D_SetBufInfo` | Yes. EFB framebuffer block and the shader-program/uniform block are constant per frame: 1 prebuilt block (FB: `GPUREG_FRAMEBUFFER_*`, depth/colour buffer addresses, `GPUREG_VIEWPORT`; program: shader entry + rot uniforms). Vertex buffer base address changes per record (one word block). |
| Clear (`CMD_CLEAR`) | `render_record` `case CMD_CLEAR` -> `draw_rect_quad` (gpu.c 2326) | 1 (the frame's EFB clear) | `C3D_GetTexEnv(0..5)`, `C3D_TexEnvInit/Src/Func`, `C3D_AlphaTest`, `C3D_AlphaBlend`, `C3D_FogGasMode`, `C3D_DepthTest`, `C3D_DepthMap`, `C3D_SetViewport`, `C3D_SetScissor`, `C3D_ImmDrawBegin/SendAttrib x20/ImmDrawEnd`; then `LEAVE_VSH` -> `c3d_flush` (= `C3Di_UpdateContext`), and afterwards `C3D_SetAttrInfo`, `C3D_SetBufInfo` to restore | Yes. State: texenv stage 0 = constant colour replace (colour from the clear word), stages 1..5 off; blend off; alpha test off; depth test always with write mask colour/depth per the clear flags; depth map scale -1, offset 0; viewport = the rect (EFB to target rect); scissor off; fog off; shader vsh-bool off (fixed path); 4 immediate vertices (strip) at depth z. Variable inputs: 1 colour word, 1 depth word, 2 mask bits, rect (4 numbers), 4 vertex positions: a block of about 60 words with 8 patched values. Alternative: GX memory fill (`GX_MemoryFill`) for full-target clears; `AGENT_RULES`/1.5 forbids a depth-only fill, so the quad stays for partial and depth-only clears. |
| Vsh enter / leave | `LEAVE_VSH` (leaves 1/frame), `CMD_OH_FLUSH` | 1 | `C3D_BoolUnifSet(GPU_VERTEX_SHADER, s_uloc_vsh, false/true)`, `C3D_SetAttrInfo`, `C3D_SetBufInfo`, `C3D_CullFace`, `c3d_flush` | Yes: the geometry-shader/vsh-bool word, attribute-buffer config block and cull word are already part of the gximmfl/gxchunk words after the first flush; it is the one `c3d flushes` per frame, caused only by the clear's citro3d state (see above). With the clear as a block the flush disappears. |
| Draws | `CMD_OH_WORDS` (gxchunk lists), `CMD_VSH_DRAW(P)` | 141 to 367 | none in K: words go into the chunk lists (`ck_submit`) | Already native. |
| CPU-path draw (`CMD_DRAW`) | `render_record` `case CMD_DRAW` -> `C3D_DrawArrays` | 0 (steady); 9 to 41 only in the load window after a warp | `apply_state` (TEV, 3 textures, pix), `C3D_DrawArrays` | Not in the steady frame. Load-time only (screens drawn while a map loads); can take the old path. |
| Copy (EFB to texture) | `CMD_COPY` -> `copy_to_texture` (2506) -> `copy_pass`, strip loop | 0 in all three scenes | per strip: `C3D_FrameDrawOn(scratch)`, 6 `C3D_TexEnv*`, `C3D_TexSetFilter`, `C3D_TexBind`, alpha/blend/depth/fog setters, `C3D_SetViewport`, `C3D_SetScissor`, 2 `C3D_FVUnifSet`, `C3D_ImmDraw*` (20 attribs), `C3D_FrameSplit(GX_CMDLIST_FLUSH)`, `GX_TextureCopy`; `mid_frame_drain` (`C3D_FrameEnd` + `C3D_FrameBegin`) when the 32-entry GX queue is near full; efbpack adds `C3D_RenderTargetClear(s_screen)` | Yes in principle, but a copy is a render of the EFB texture into the scratch/target and needs a render-target switch, a draw and a GX transfer between lists, so it splits the list: state = texenv0 texture0 replace, texture 0 = EFB colour (linear filter), blend/depth/alpha off, viewport = vp_w x vp_h (strip), scissor off, rot uniforms identity, 4 vertices with computed u/v, frame buffer = the copy target. Any frame with a copy takes the old path in 2.4. Not exercised here: copies occur in scenes with screen effects (pause, fades, transitions); a census of one such scene is still open. |
| Present | `render_record` end -> `present(s_screen)` (2612) | 1 | `C3D_FrameDrawOn(screen)`, 6 `C3D_TexEnv*`, `C3D_TexSetFilter`, `C3D_TexBind(0, EFB tex)`, `C3D_AlphaTest`, `C3D_AlphaBlend`, `C3D_DepthTest`, `C3D_FogGasMode`, `C3D_SetViewport(0,0,240,400)`, `C3D_SetScissor`, 2 `C3D_FVUnifSet`, `C3D_ImmDraw*` (20 attribs), `rot_uniforms`; then `C3D_FrameEnd` (list flush, display transfer, swap) | Yes. Constant block: screen framebuffer config (address changes with the swap index: patch 1 word per buffer, or prebuild 2 blocks), texenv0 = texture0 replace, EFB texture unit 0 (address, size, format, linear filter), blend/depth/alpha/fog off, viewport 240x400, scissor (efbpack: fixed rect), the 4 quad vertices (constant u/v from REGION/TARGET sizes), shader rot rows. All inputs are constants per run (efbpack/efb608/rotation) apart from the framebuffer address. The display transfer plus swap become a `gxCmdQueue_s` entry (2.4). |
| Frame close | `frame_end` -> `C3D_FrameEnd(0)` | 1 | `C3D_FrameEnd`: `C3Di_FinalizeFrame`-like list end (`GPUCMD_Finalize`), `GX_ProcessCommandList`, display transfer per linked target, `gspPresentBuffer` | Replaced by 2.4's submit. |
| Stereo (3D slider on) | `STEREO_SPLIT`, `stereo_warp(0/1)`, `stereo_snapshot`, second `present`, `CMD_OH_MARK` | 0 here (mono); in stereo 2 warps + 2 presents + the mark flush | `stereo_warp`: render-target switch, shader, imm draw, setters as present; `CMD_OH_MARK`: `oh_apply_unif`, `c3d_flush` | Not measured (Azahar run in mono). Each is a quad of the same kind as present, so the same fixed-block approach applies, but the 2D tail is replayed twice with citro3d state set between: take the old path in 2.4's first version. |

### What this means for 2.4

- A steady mono frame under K has exactly three citro3d-built parts: the frame open/set-up, the clear (one quad, one forced `c3d flushes`), and the present with `C3D_FrameEnd`. There are no CPU-path draws, no copies, no drains and no state re-sends in gor_01, pik_00 and battle.
- All three have fixed state; the clear's 8 variable values can be patched into a prebuilt block. Doing the clear and the present as blocks removes every `C3Di_UpdateContext` from the steady frame (the only flush is the one the clear causes).
- Unmeasured and left on the old path: frames with a copy (the strip path is the expensive one: `FrameSplit` + `TextureCopy` + possible drain), frames with a CPU-path draw (load windows), stereo. A census of a scene with a fade, pause menu or screen effect is needed before 2.6 can delete `copy_to_texture`/`CMD_DRAW` replays.
- Raw lines are in `build/cen-<scene>/game_log.txt` (`c3dcensus frame`).

## Core 0 census after nmap (item 5.3)

Data only; no code change. Azahar, dev build (`tools/port3ds/build.sh --dev --no-cia`, no LTO, build #904 `c3af128b`), mono, 2026-12-01.
Config N = `gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1` (K + nmap + the identity-proven switches: nanim and gxfifo
passed the Azahar sanity run, nspr passed `nspr=2` verify and determ; `gximmfl` is needed by nanim). `gxthread=0`.
Config K+nmap = `gxone=1 gxchunk=1 nmap=1`.

How measured:
- **Clean numbers** (`gx_perf_ab.py`, windows ending in frames 841-961, no census): `frame`, `busy`, `work`, `wait` (render + GPU) and `gpu`, ms per frame.
- **Census** (`gxown=60 gxthreadstats=60`, `gxownmode=1`; `gxownmode=2` in gor_01: 2 windows `ok`, draws equal the reference): per owner the CPU ticks of its
  dispDraw callback (two `plat_ticks` around it; they include the game code the callback runs) and the GX event counts. Reports by
  `gxown_report.py --elf build/3ds/game-dev/ttyd.elf`.
- **The census itself costs time**: the hooks in every setter raise core-0 busy from 33.1 to 45.0 ms in gor_01 (x1.36). The tables give the census ms and
  an estimate of the clean ms (census ms x clean busy / census busy: 0.735, 0.743, 0.751). The scaling is uniform, so it
  over-corrects owners with few setters and under-corrects setter-heavy ones: treat the clean column as +-15 %.
- **No game-side profiler exists** (no `prof`, `pmu` or phase timer on core 0 in the Azahar build; `pmu` is console-only, `gxphase` is translator-only).
  The row "game logic and glue" is core-0 busy minus the sum of the callbacks, so it holds the game's update code, the
  GX calls outside dispDraw callbacks, `GXCopyDisp`/frame set-up and the census's own overhead on them. Game code that runs inside a callback
  (for example `npcDisp`'s pose and animation work) is in that callback's row: the census cannot split a callback into game code and GX.
- Rogueport centre is gor_01, so no extra town was run.

### Clean numbers (ms per frame, Azahar)

| Scene | Config | frame | busy | work | wait render | wait GPU | gpu | batches (lists/frame) |
|---|---|---|---|---|---|---|---|---|
| gor_01 | N | 41.5 | 33.06 | 32.52 | 0.00 | 0.54 | 0.69 | 243 (4,782) |
| gor_01 | K+nmap | 50.4 | 35.80 | 35.26 | 0.00 | 0.54 | 0.87 | 243 (4,782) |
| pik_00 | N | 46.8 | 33.56 | 33.16 | 0.00 | 0.40 | 0.84 | 358 (5,793) |
| pik_00 | K+nmap | 50.2 | 44.04 | 43.44 | 0.00 | 0.59 | 0.90 | 358 (5,793) |
| battle | N | 20.2 | 15.28 | 14.76 | 0.08 | 0.44 | 0.83 | 130 (2,481) |
| battle | K+nmap | 22.7 | 17.14 | 16.46 | 0.08 | 0.60 | 0.85 | 130 (2,481) |

Frame is longer than busy because Azahar's frame limiter holds the frame to a multiple of 16.7 ms when busy is over 16.7. Waits are about 0.5 ms (Azahar has no GPU time),
so on Azahar core-0 busy is work. K+nmap alone is still far above the "K + nmap 19-21 / 28-30 / 16-17" estimates of `PORT_3DS_NATIVE_RENDER.md`
(this is the dev build without LTO, so absolute ms are probably higher than in the release build; not measured here). N (with nanim, nspr, gxfifo) takes -2.7 / -10.5 / -1.9 ms from K+nmap.
One scene run per cell, three windows each; differences under about 1 ms are noise.

### Per scene: owners ranked

Per frame. "ms (census)" is the callback ticks of the census run; "ms (est. clean)" and "% of busy" are against the clean busy of config N. "draws/frame" counts
every GX-level draw (each member of a gxchunk batch counts one), not the 130-358 chunk draws of the batch lines.
Coverage: "built, on" means the renderer already runs in config N, so the ms shown are what is left after it.

#### Rogueport (gor_01, story=30)

Census run: frames 120, frame 50.70 ms, callbacks 35.74 ms; checks ok 2 BAD 0. Windows 781-901. Clean busy (no census) 33.06 ms; census busy 44.98 ms; scale 0.735.

| Rank | Owner | ms (census) | ms (est. clean) | % of busy | events/frame | draws/frame (GX level) | Native renderer that covers it |
|---|---|---|---|---|---|---|---|
| 1 | map | 12.25 | 9.00 | 27.2 % | 4189 | 4738 | nmap (built, on; per frame gor_01 229 parts native, 34 still GX; pik_00 126 native, 8 GX) |
| 2 | characters: npc | 12.16 | 8.94 | 27.0 % | 7503 | 196 | nanim (built, on; takes the vertices, not the material setters); setters: none planned |
| 3 | game logic and glue outside the dispDraw callbacks (busy minus callbacks; no profiler) | 9.25 | 6.80 | 20.6 % | - | - | none planned (game code: item 5.4, gamepar / core 2) |
| 4 | shadows | 5.61 | 4.12 | 12.5 % | 1043 | 233 | order step 4 "shadows"; no renderer built |
| 5 | window | 1.67 | 1.23 | 3.7 % | 945 | 27 | nspr built; joins no sprites here (own matrix/texture each): no gain |
| 6 | characters: mario | 1.48 | 1.09 | 3.3 % | 849 | 19 | nanim (as npc); setters: none planned |
| 7 | characters: mobj | 1.20 | 0.88 | 2.7 % | 832 | 12 | nanim (as npc); setters: none planned |
| 8 | characters: party | 1.15 | 0.85 | 2.6 % | 664 | 15 | nanim (as npc); setters: none planned |
| 9 | icons | 0.14 | 0.10 | 0.3 % | 145 | 5 | nspr (same) |
| 10 | fades/bg/env | 0.06 | 0.04 | 0.1 % | 34 | 1 | none planned (GX fallback, small) |
| 11 | characters: anim (direct) | 0.01 | 0.01 | 0.0 % | 14 | 14 | nanim |

#### Petal Meadows (pik_00, story=30)

Census run: frames 180, frame 50.42 ms, callbacks 32.53 ms; checks ok 0 BAD 0. Windows 781-901. Clean busy (no census) 33.56 ms; census busy 45.15 ms; scale 0.743.

| Rank | Owner | ms (census) | ms (est. clean) | % of busy | events/frame | draws/frame (GX level) | Native renderer that covers it |
|---|---|---|---|---|---|---|---|
| 1 | map | 18.47 | 13.73 | 40.9 % | 6376 | 5793 | nmap (built, on; per frame gor_01 229 parts native, 34 still GX; pik_00 126 native, 8 GX) |
| 2 | game logic and glue outside the dispDraw callbacks (busy minus callbacks; no profiler) | 12.62 | 9.38 | 28.0 % | - | - | none planned (game code: item 5.4, gamepar / core 2) |
| 3 | characters: mobj | 4.11 | 3.05 | 9.1 % | 1872 | 36 | nanim (as npc); setters: none planned |
| 4 | characters: npc | 2.84 | 2.11 | 6.3 % | 1680 | 40 | nanim (built, on; takes the vertices, not the material setters); setters: none planned |
| 5 | shadows | 2.70 | 2.01 | 6.0 % | 624 | 93 | order step 4 "shadows"; no renderer built |
| 6 | window | 1.68 | 1.25 | 3.7 % | 950 | 27 | nspr built; joins no sprites here (own matrix/texture each): no gain |
| 7 | characters: mario | 1.44 | 1.07 | 3.2 % | 849 | 19 | nanim (as npc); setters: none planned |
| 8 | characters: party | 1.14 | 0.85 | 2.5 % | 664 | 15 | nanim (as npc); setters: none planned |
| 9 | icons | 0.07 | 0.05 | 0.2 % | 73 | 3 | nspr (same) |
| 10 | fades/bg/env | 0.07 | 0.05 | 0.2 % | 34 | 1 | none planned (GX fallback, small) |
| 11 | characters: anim (direct) | 0.01 | 0.01 | 0.0 % | 3 | 3 | nanim |

#### Battle (gon_02, battle=1, btlauto=perfect)

Census run: frames 120, frame 34.41 ms, callbacks 9.18 ms; checks ok 0 BAD 0. Windows 901-1021. Clean busy (no census) 15.28 ms; census busy 20.34 ms; scale 0.751.

| Rank | Owner | ms (census) | ms (est. clean) | % of busy | events/frame | draws/frame (GX level) | Native renderer that covers it |
|---|---|---|---|---|---|---|---|
| 1 | game logic and glue outside the dispDraw callbacks (busy minus callbacks; no profiler) | 11.15 | 8.37 | 54.8 % | - | - | none planned (game code: item 5.4, gamepar / core 2) |
| 2 | map | 3.45 | 2.59 | 17.0 % | 900 | 1258 | nmap (built, on; per frame gor_01 229 parts native, 34 still GX; pik_00 126 native, 8 GX) |
| 3 | characters: battle unit | 2.53 | 1.90 | 12.4 % | 1548 | 35 | nanim (as npc); setters: none planned |
| 4 | other | 1.18 | 0.89 | 5.8 % | 252 | 11 | none planned (GX fallback) |
| 5 | window | 0.88 | 0.66 | 4.3 % | 476 | 14 | nspr built; joins no sprites here (own matrix/texture each): no gain |
| 6 | shadows | 0.65 | 0.49 | 3.2 % | 242 | 24 | order step 4 "shadows"; no renderer built |
| 7 | battle UI | 0.47 | 0.35 | 2.3 % | 114 | 2 | order step 4 "battle UI"; none built |
| 8 | fades/bg/env | 0.02 | 0.02 | 0.1 % | 4 | - | none planned (GX fallback, small) |
| 9 | characters: anim (direct) | 0.01 | 0.01 | 0.0 % | - | - | nanim |

### Reading the tables

1. **After nmap, the map is still the largest GX owner in two of three scenes** (gor_01 9.0 ms, pik_00 13.7 ms, battle 2.6 ms clean): 4,700-5,800
   GX-level draws and 4,200-6,400 events per frame remain in `mapDispMapObj` (109 to 297 calls) and `mapDispMapGrp`. nmap makes the part draws native, but
   the map owners still make 3,271 setter calls and 2,807 list calls per frame in pik_00. This is the `nmap1b` item (per-part class ids, clip rows, no content interning, 5.1), not a new renderer.
2. **Characters are the second block, and their cost is the material setters, not the vertices.** gor_01 `npcDisp` is 8.9 ms clean with 7,351 setters
   and 196 draws per frame (37 setters per draw); nanim already removed the fan loops. No native path for the material setters (`mapSetMaterial*`,
   `animSetMaterial_Texture`) is planned; the order only lists trace replay for the fallback (step 5). npc + mobj + mario + party + battle units:
   gor_01 11.8 ms (36 %), pik_00 7.1 ms (21 %), battle 1.9 ms (12 %).
3. **Shadows are third in gor_01 (4.1 ms, 12.5 %) and 2.0 ms in pik_00**: 8 `shadowDisp` calls, 233 list calls and 804 setters per frame, one draw per list.
   They are above the 3 % threshold of the plan and have no renderer; the order names them (step 4).
4. **The remainder outside the callbacks is large and has no owner**: 6.8 ms (21 %) in gor_01, 9.4 ms (28 %) in pik_00, 8.4 ms (55 %) in battle. It is game logic
   (`gamepar` territory, `PORT_3DS_GAMEPAR.md`) plus the GX calls outside callbacks. In battle it is the biggest single row and no GX renderer reduces it. A per-subsystem
   profiler for the update side does not exist; building one (ticks around the game's per-frame subsystem calls, Debug mode only) is the missing measurement for item 5.4.
5. **HUD/window/icons (`statusWinDisp`, 945 events, 27 draws) are 1.2 ms in both field scenes and nspr gives nothing here** (`longest 1`).
   Battle UI plus the act menu are 1.2 ms in the battle.
6. Items not at a native renderer's reach and above 3 % of busy in some scene: shadows (12.5 %, 6.0 %, 3.2 %), window (3.7 %, 3.7 %, 4.3 %), game logic (20 to 55 %).
   Under the plan's threshold (3 % of today's GX time) and left on GX: icons, fades/bg/env, camera, effects (none were on screen in these scenes; `btlauto=perfect` has
   attacks but the act menu is the only "other" owner above 0.1 ms).
7. Against the 13 ms core-0 budget (section 3): config N is at 33.1 / 33.6 / 15.3 ms on Azahar. Removing every GX owner above would still leave the remainder at 6.8 / 9.4 / 8.4 ms,
   so with nmap1b and the setters gone the field scenes land near the budget only if the remainder also drops. Item 5.2 (the console `work` column) sets the real target.

Caveats: dev build, one run per cell, census hooks distort the ranking toward setter-heavy owners, battle is one `btlauto` sequence (the window 901-1021 is mid-fight, not the intro), `marioGetScale` and `partyCountActive` in the raw reports are
the nearest symbol names of the mario and party draw callbacks (addr2line on a function without its own symbol). Raw reports: `build/cen-gor_01`, `build/cen-pik_00`, `build/cen-battle`
(`report.md`, `game_log.txt`); clean runs `build/perf-N-<scene>`, `build/perf-K-<scene>`.


## NPC setter census

Data only; the optimisation is not built. Branch `npcset` (from `port3ds`), dev build (`tools/port3ds/build.sh --dev --no-cia`, no LTO), Azahar, mono, 2026-12-01.
Config N = `gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1`, `gxthread=0 gxown=60 gxthreadstats=60`, scenes `map=gor_01 story=30` and
`map=pik_00 story=30`, frames up to 1021; the tables sum the 4 windows that end at frames 840, 900, 960 and 1020 (240 frames; the scene is steady from frame about 780).
Tool: `tools/port3ds/gxown_setters.py --log build/azahar-<scene>/game_log.txt --elf build/3ds/game-dev/ttyd.elf`. Counter code: `port3ds/game/gx/gx_own.c`
(the gxown census; no new switch; Debug mode only, as `gxown` was before), `gx_dd_probe` in `gx_rec.c`, and the setter macros in `gx_state.c`, which now pass the call's words to the hook.
Determ: base `port3ds` (1895d7ad) and `npcset`, config N, gor_01 shots 780-785: 6 of 6 identical. (The counters run only with `gxown` set.)

### What the counters hold (per owner, all `[GXOWN] det/fn/sig/sigtop/site` lines)

- Per GX function: calls per frame; **redundant** = the call sets the words the dedup table (`gx_dd_probe`, the table `gxstatededup` uses: the words last applied to that piece of
  state, also fed by the setters inside display lists) already holds; "no slot" = the table has no slot for the call (ClearVtxDesc).
- **Gap** ticks per function: `plat_ticks` from the call's hook to the next hook of the same owner. The gap holds the call's own work **and the game code that runs until the next GX call**
  (argument set-up, loops). The hook's own work is not in it. Each gap still holds one `plat_ticks` call of 354 ticks (1.32 us, measured at start-up), which the report takes off ("net gap").
  Net gap is Azahar emulated time with the census's **old setter bodies** (see "Limits").
- Per draw: the setters since the last draw (histogram, mean), and three hashes of that setter sequence: **A** (all words except matrix loads and the projection), **C** (also without colours and without `SetArray` bases: the material alone),
  **B** (every word). Per frame distinct; per 60-frame window distinct; the share of draws whose hash was already seen in the previous frame.
- Per call site (return address of the setter call, 64 busiest per owner and window; the port's inlined frames are walked out with `addr2line -i`): calls, redundant, gap.

### Rogueport (gor_01), owners by setter calls per frame

| Owner (symbol of the callback address) | setters/frame | non-redundant (of the setters that preceded a draw) | draws/frame (GX level) | setters/draw | draws with 0 setters |
|---|---|---|---|---|---|
| npc (`npcDisp`) | 5,607 | 1,343 (26 %) | 157 | 32.9 | 41 |
| map group (`mapDispMapGrp`) | 1,105 | 363 (33 %) | 2,010 | 0.5 | 1,923 |
| status window (`statusWinDisp`) | 691 | 149 (22 %) | 20 | 33.0 | 0 |
| mario (`marioGetScale`: LTO alias of the mario callback) | 630 | 164 (26 %) | 14 | 44.2 | 0 |
| mobj (`mobjDisp`) | 624 | 168 (30 %) | 9 | 62.2 | 0 |
| shadows (`shadowDisp`) | 606 | 239 (61 %) | 176 | 2.2 | 131 |
| party (`partyCountActive`: alias) | 498 | 129 (26 %) | 11 | 44.3 | 0 |

#### Rogueport, npc owner (the 8.9 ms line)

setters/draw histogram (draws/frame): 0: 41, 1-4: 0, 5-9: 0, 10-19: 0, 20-39: 0, 40+: 116; orphan setters (no draw before the callback ended): 445/frame

| GX function | calls/frame | redundant/frame | red % | no slot/frame | net gap ms/frame | net gap us/call | net gap ms/frame of redundant calls (est.) |
|---|---|---|---|---|---|---|---|
| Prim | 116 | 0 | 0% | 0 | 3.189 | 27.46 | 0.000 |
| SetArray | 506 | 232 | 46% | 0 | 0.814 | 1.61 | 0.374 |
| SetCullMode | 126 | 122 | 96% | 0 | 0.380 | 3.00 | 0.366 |
| SetChanCtrl | 253 | 0 | 0% | 0 | 0.260 | 1.03 | 0.000 |
| SetVtxDesc | 506 | 0 | 0% | 0 | 0.233 | 0.46 | 0.000 |
| SetVtxAttrFmt | 506 | 497 | 98% | 0 | 0.231 | 0.46 | 0.227 |
| SetFog | 253 | 253 | 100% | 0 | 0.143 | 0.57 | 0.143 |
| SetTevOrder | 253 | 253 | 100% | 0 | 0.129 | 0.51 | 0.129 |
| LoadTexObj | 126 | 26 | 20% | 0 | 0.128 | 1.01 | 0.026 |
| SetAlphaCompare | 10 | 10 | 100% | 0 | 0.127 | 12.29 | 0.127 |
| LoadTexMtx | 126 | 126 | 100% | 0 | 0.127 | 1.00 | 0.127 |
| SetTevColorOp | 253 | 253 | 100% | 0 | 0.123 | 0.49 | 0.123 |
| SetTevAlphaOp | 253 | 253 | 100% | 0 | 0.118 | 0.47 | 0.118 |
| LoadPosMtx | 126 | 36 | 29% | 0 | 0.117 | 0.93 | 0.033 |
| SetTevColorIn | 253 | 252 | 100% | 0 | 0.117 | 0.46 | 0.117 |
| SetTevAlphaIn | 253 | 252 | 100% | 0 | 0.117 | 0.46 | 0.116 |
| SetTevSwapMode | 253 | 253 | 100% | 0 | 0.108 | 0.43 | 0.108 |
| SetChanAmbColor | 126 | 126 | 100% | 0 | 0.078 | 0.62 | 0.078 |
| SetTexCoordGen2 | 126 | 120 | 95% | 0 | 0.073 | 0.58 | 0.069 |
| SetTevKColor | 126 | 126 | 100% | 0 | 0.071 | 0.56 | 0.071 |
| LoadNrmMtx | 126 | 62 | 49% | 0 | 0.070 | 0.55 | 0.034 |
| SetNumIndStages | 126 | 126 | 100% | 0 | 0.065 | 0.52 | 0.065 |
| SetCurrentMtx | 126 | 126 | 100% | 0 | 0.055 | 0.44 | 0.055 |
| ClearVtxDesc | 126 | 0 | 0% | 126 | 0.053 | 0.42 | 0.000 |
| SetTevKAlphaSel | 126 | 126 | 100% | 0 | 0.051 | 0.41 | 0.051 |
| SetNumChans | 126 | 126 | 100% | 0 | 0.047 | 0.37 | 0.047 |
| SetTevKColorSel | 126 | 126 | 100% | 0 | 0.046 | 0.36 | 0.046 |
| SetNumTexGens | 126 | 126 | 100% | 0 | 0.042 | 0.34 | 0.042 |
| SetNumTevStages | 126 | 126 | 100% | 0 | 0.042 | 0.33 | 0.042 |
| SetZCompLoc | 10 | 10 | 100% | 0 | 0.006 | 0.55 | 0.006 |
| SetBlendMode | 10 | 0 | 0% | 0 | 0.005 | 0.49 | 0.000 |
| SetZMode | 10 | 10 | 100% | 0 | 0.004 | 0.40 | 0.004 |
| all | 5724 | 4160 | 73% | 126 | 7.172 | | 2.748 |

| Signature set | draws/frame | distinct per frame | distinct per window (60 frames) | draws whose signature was in the previous frame |
|---|---|---|---|---|
| A: sequence without matrix words | 116 | 116.2 | 162 | 98% |
| C: also without colours and array bases (the material alone) | 116 | 84.4 | 119 | 71% |
| B: every word | 116 | 76.2 | 4096 | 20% |

Callers of the setters (return addresses logged per call site; the 64 busiest sites of each window are summed, so the shares below are lower bounds):

| Caller function | file | setters/frame | redundant/frame | net gap ms/frame | busiest call lines (line: GX function, calls/frame) |
|---|---|---|---|---|---|
| renderProc | src/driver/animdrv.c | 2404 | 1329 | 2.107 | 6676: SetArray 126, 6675: SetVtxAttrFmt 126, 6674: SetVtxDesc 126, 6671: SetArray 126 |
| mapSetMaterialTev | src/driver/mapdrv.c | 1644 | 1643 | 0.718 | 4386: SetNumIndStages 126, 4385: SetNumTevStages 126, 4384: SetNumTexGens 126, 3984: SetTevSwapMode 126 |
| mapSetMaterialLight | src/driver/mapdrv.c | 632 | 380 | 0.446 | 4809: SetChanCtrl 126, 4808: SetChanCtrl 126, 4802: SetChanAmbColor 126, 4801: SetNumChans 126 |
| GXSetTevOp | port3ds/game/gx/gx_state.c | 506 | 506 | 0.242 | 1575: SetTevAlphaOp 126, 1574: SetTevColorOp 126, 1562: SetTevAlphaIn 126, 1561: SetTevColorIn 126 |
| animSetMaterial_Texture | src/driver/animdrv.c | 380 | 272 | 0.328 | 6082: LoadTexMtx 126, 6081: SetTexCoordGen2 126, 6005: LoadTexObj 126 |
| _animPoseDrawMtx | src/driver/animdrv.c | 41 | 31 | 0.142 | 6960: SetAlphaCompare 10, 6959: SetZCompLoc 10, 6958: SetBlendMode 10, 6957: SetZMode 10 |

### Petal Meadows (pik_00), owners by setter calls per frame

| Owner | setters/frame | non-redundant | draws/frame | setters/draw | draws with 0 setters |
|---|---|---|---|---|---|
| map objects (`mapDispMapObj`) | 2,454 | 346 (23 %) | 4,345 | 0.3 | 4,097 |
| mobj | 1,404 | 347 (26 %) | 27 | 49.5 | 0 |
| npc | 1,230 | 308 (27 %) | 30 | 37.8 | 3 |
| mario | 840 | 219 (26 %) | 19 | 44.2 | 0 |
| status window | 693 | 150 (22 %) | 20 | 33.0 | 0 |
| shadows | 525 | 142 (59 %) | 93 | 2.6 | 69 |
| party | 498 | 134 (27 %) | 11 | 44.3 | 0 |

#### Petal Meadows, npc owner (first 12 functions)

setters/draw histogram (draws/frame): 0: 3, 1-4: 2, 5-9: 0, 10-19: 0, 20-39: 0, 40+: 26; orphan setters (no draw before the callback ended): 97/frame

| GX function | calls/frame | redundant/frame | red % | no slot/frame | net gap ms/frame | net gap us/call | net gap ms/frame of redundant calls (est.) |
|---|---|---|---|---|---|---|---|
| Prim | 30 | 0 | 0% | 0 | 0.773 | 25.77 | 0.000 |
| SetArray | 111 | 51 | 46% | 0 | 0.182 | 1.64 | 0.084 |
| SetCullMode | 28 | 26 | 95% | 0 | 0.083 | 2.98 | 0.079 |
| SetChanCtrl | 56 | 0 | 0% | 0 | 0.056 | 1.02 | 0.000 |
| SetVtxAttrFmt | 111 | 109 | 98% | 0 | 0.051 | 0.46 | 0.050 |
| SetVtxDesc | 111 | 0 | 0% | 0 | 0.051 | 0.46 | 0.000 |
| SetFog | 56 | 56 | 100% | 0 | 0.032 | 0.58 | 0.032 |
| SetTevOrder | 56 | 54 | 97% | 0 | 0.030 | 0.55 | 0.029 |
| LoadTexMtx | 28 | 28 | 100% | 0 | 0.028 | 1.02 | 0.028 |
| SetTevColorOp | 56 | 56 | 100% | 0 | 0.028 | 0.50 | 0.028 |
| LoadTexObj | 28 | 0 | 0% | 0 | 0.027 | 0.99 | 0.000 |
| SetTevColorIn | 56 | 54 | 97% | 0 | 0.027 | 0.49 | 0.027 |
| all | 1260 | 898 | 71% | 28 | 1.653 | | 0.597 |

| Signature set | draws/frame | distinct per frame | distinct per window (60 frames) | draws whose signature was in the previous frame |
|---|---|---|---|---|
| A: sequence without matrix words | 27 | 26.2 | 35 | 96% |
| C: also without colours and array bases (the material alone) | 27 | 26.2 | 35 | 96% |
| B: every word | 27 | 27.0 | 1539 | 27% |

Callers of the setters (return addresses logged per call site; the 64 busiest sites of each window are summed, so the shares below are lower bounds):

| Caller function | file | setters/frame | redundant/frame | net gap ms/frame | busiest call lines (line: GX function, calls/frame) |
|---|---|---|---|---|---|
| renderProc | src/driver/animdrv.c | 527 | 290 | 0.468 | 6676: SetArray 28, 6675: SetVtxAttrFmt 28, 6674: SetVtxDesc 28, 6671: SetArray 28 |
| mapSetMaterialTev | src/driver/mapdrv.c | 361 | 357 | 0.163 | 4386: SetNumIndStages 28, 4385: SetNumTevStages 28, 4384: SetNumTexGens 28, 3984: SetTevSwapMode 28 |
| mapSetMaterialLight | src/driver/mapdrv.c | 139 | 83 | 0.097 | 4809: SetChanCtrl 28, 4808: SetChanCtrl 28, 4802: SetChanAmbColor 28, 4801: SetNumChans 28 |
| GXSetTevOp | port3ds/game/gx/gx_state.c | 111 | 108 | 0.055 | 1575: SetTevAlphaOp 28, 1574: SetTevColorOp 28, 1562: SetTevAlphaIn 28, 1561: SetTevColorIn 28 |
| animSetMaterial_Texture | src/driver/animdrv.c | 83 | 54 | 0.072 | 6082: LoadTexMtx 28, 6081: SetTexCoordGen2 28, 6005: LoadTexObj 28 |
| _animPoseDrawMtx | src/driver/animdrv.c | 9 | 7 | 0.025 | 6960: SetAlphaCompare 2, 6959: SetZCompLoc 2, 6958: SetBlendMode 2, 6957: SetZMode 2 |

#### Petal Meadows, mobj owner (first 8 functions)

setters/draw histogram (draws/frame): 0: 0, 1-4: 0, 5-9: 0, 10-19: 0, 20-39: 3, 40+: 24; orphan setters (no draw before the callback ended): 68/frame

| GX function | calls/frame | redundant/frame | red % | no slot/frame | net gap ms/frame | net gap us/call | net gap ms/frame of redundant calls (est.) |
|---|---|---|---|---|---|---|---|
| SetArray | 122 | 68 | 56% | 0 | 1.868 | 15.38 | 1.038 |
| SetCullMode | 27 | 25 | 92% | 0 | 0.080 | 2.98 | 0.074 |
| SetChanCtrl | 66 | 0 | 0% | 0 | 0.061 | 0.93 | 0.000 |
| SetVtxAttrFmt | 122 | 119 | 98% | 0 | 0.055 | 0.45 | 0.054 |
| SetVtxDesc | 122 | 0 | 0% | 0 | 0.055 | 0.45 | 0.000 |
| LoadPosMtx | 36 | 25 | 69% | 0 | 0.040 | 1.12 | 0.028 |
| SetCurrentMtx | 36 | 36 | 100% | 0 | 0.036 | 1.01 | 0.036 |
| SetFog | 66 | 66 | 100% | 0 | 0.036 | 0.54 | 0.036 |
| all | 1404 | 1035 | 74% | 33 | 2.647 | | 1.629 |

| Signature set | draws/frame | distinct per frame | distinct per window (60 frames) | draws whose signature was in the previous frame |
|---|---|---|---|---|
| A: sequence without matrix words | 27 | 27.0 | 36 | 98% |
| C: also without colours and array bases (the material alone) | 27 | 7.5 | 10 | 27% |
| B: every word | 27 | 27.0 | 449 | 79% |

Callers of the setters (return addresses logged per call site; the 64 busiest sites of each window are summed, so the shares below are lower bounds):

| Caller function | file | setters/frame | redundant/frame | net gap ms/frame | busiest call lines (line: GX function, calls/frame) |
|---|---|---|---|---|---|
| renderProc | src/driver/animdrv.c | 598 | 369 | 2.207 | 6522: SetCurrentMtx 36, 6520: LoadNrmMtx 36, 6518: LoadPosMtx 36, 6671: SetArray 33 |
| mapSetMaterialTev | src/driver/mapdrv.c | 471 | 419 | 0.205 | 4386: SetNumIndStages 33, 4385: SetNumTevStages 33, 4384: SetNumTexGens 33, 3984: SetTevSwapMode 33 |
| mapSetMaterialLight | src/driver/mapdrv.c | 165 | 99 | 0.108 | 4809: SetChanCtrl 33, 4808: SetChanCtrl 33, 4802: SetChanAmbColor 33, 4801: SetNumChans 33 |
| GXSetTevOp | port3ds/game/gx/gx_state.c | 90 | 76 | 0.043 | 1575: SetTevAlphaOp 22, 1574: SetTevColorOp 22, 1562: SetTevAlphaIn 22, 1561: SetTevColorIn 22 |
| animSetMaterial_Texture | src/driver/animdrv.c | 68 | 62 | 0.058 | 6082: LoadTexMtx 22, 6081: SetTexCoordGen2 22, 6005: LoadTexObj 22 |
| _animPoseDrawMtx | src/driver/animdrv.c | 12 | 10 | 0.026 | 6960: SetAlphaCompare 2, 6959: SetZCompLoc 2, 6958: SetBlendMode 2, 6957: SetZMode 2 |

### Comparison of the character owners (net gap = all functions of the owner, census ms per frame)

| Scene / owner | calls | redundant | net gap ms | of that Prim (vertex emission) | A distinct per frame / draws | C (material alone) distinct per frame |
|---|---|---|---|---|---|---|
| gor_01 npc | 5,724 | 4,160 (73 %) | 7.17 | 3.19 | 116.2 / 116 | 84.4 |
| gor_01 mario | 630 | 466 (74 %) | 0.85 | 0 | 14.2 / 14 | 10.5 |
| gor_01 mobj | 624 | 435 (70 %) | 0.71 | 0 | 9.0 / 9 | 5.2 |
| pik_00 npc | 1,260 | 898 (71 %) | 1.65 | 0.77 | 26.2 / 27 | 26.2 |
| pik_00 mobj | 1,404 | 1,035 (74 %) | 2.65 | 0 | 27.0 / 27 | 7.5 |
| pik_00 mario | 840 | 621 (74 %) | 1.13 | 0 | 19.0 / 19 | 14.0 |

### What the 5,607 setter events of the npc owner are (gor_01)

1. **126 draws a frame, about 45 setters each** (5,724 calls with the 116 prims). The same 28 GX functions run for every draw (126 calls each; the TEV functions 253 = 2 stages).
   The sequence of one draw is fixed game code (callers below).
2. **73 % of the calls are redundant** (4,160 of 5,724): they set what the previous draw set. Only these change a lot: `SetArray` (54 % changing: the vertex arrays of each shape), `LoadTexObj` (80 % changing),
   `LoadPosMtx` (71 %), `LoadNrmMtx` (51 %). `SetChanCtrl` and `SetVtxDesc` show 0 % redundant only because the table cannot see them: `SetChanCtrl` is called twice (colour, alpha channel) and the table keeps one slot for
   overlapping channels; `ClearVtxDesc` empties the vertex slots each time, so each `SetVtxDesc` is new to the table. Counted by sequence (mapSetMaterialLight 380 of 632, renderProc 1,329 of 2,404), the redundancy is higher.
3. **Callers** (top 5 by setter count, gor_01 npc; lines are the game's call lines):

| # | Caller function | file:line of its setter calls | setters/frame | redundant | net gap ms |
|---|---|---|---|---|---|
| 1 | `renderProc` | `src/driver/animdrv.c`:6662-6676 (vertex description: `GXClearVtxDesc`, 4 x `GXSetVtxDesc`, `GXSetVtxAttrFmt`, `GXSetArray`; 6671 colour array), 6518-6522 (pos, normal matrix, current matrix) | 2,404 | 1,329 | 2.11 |
| 2 | `mapSetMaterialTev` | `src/driver/mapdrv.c`:3972-4386 (TEV stages: order, in, op, swap, KColor sel, `GXSetNumTexGens`/`NumTevStages`/`NumIndStages` at 4384-4386) | 1,644 | 1,643 | 0.72 |
| 3 | `mapSetMaterialLight` | `src/driver/mapdrv.c`:4801-4809 (`SetNumChans`, `SetChanAmbColor`, 2 x `SetChanCtrl`) | 632 | 380 | 0.45 |
| 4 | `GXSetTevOp` (called from `mapSetMaterialTev`, `src/driver/mapdrv.c`:3718) | `port3ds/game/gx/gx_state.c`:1561-1575 (TEV colour/alpha in and op) | 506 | 506 | 0.24 |
| 5 | `animSetMaterial_Texture` | `src/driver/animdrv.c`:6005 (`LoadTexObj`), 6081 (`SetTexCoordGen2`), 6082 (`LoadTexMtx`) | 380 | 272 | 0.33 |
| | `_animPoseDrawMtx` (6th) | `src/driver/animdrv.c`:6957-6960 (blend, z mode, alpha compare), once per npc pose | 41 | 31 | 0.14 |

   The sum of the six callers is 5,607, the same as the owner's setter count. The same functions are the top callers of mario, mobj and party (animPoseDraw path); map and shadow owners have their own (mapdrv.c:2758-2800 `_mapDispMapObj`, `nmapDrawParts`, `shadowdrv.c`:1369-1450).
4. **Signatures.** In gor_01 npc every draw has its own sequence A (116.2 distinct per frame for 116 draws; the arrays and texture differ per shape), but the same 116 come back: 98 % of the draws had their sequence in
   the previous frame (162 distinct in 60 frames). Without colours and array bases (C) there are 84 distinct materials per frame for 116 draws (71 % seen in the previous frame). B (every word, with matrices) filled the 4,096 table: the matrices change every frame.
   So the setter run of a draw is a function of (shape, material) and not of time: it repeats exactly across frames, which is what a state record needs.
5. **Where the time is** (net gap, census units): of 7.17 ms/frame, Prim (the 116 GXBegin/GXEnd primitives a frame, with the game's vertex writes; the census does not tell whether nanim emits them natively) 3.19, `SetArray` 0.81, `SetCullMode` 0.38, `SetChanCtrl` 0.26, `SetVtxDesc` 0.23, `SetVtxAttrFmt` 0.23, the
   rest (about 22 setters) 0.05 to 0.15 each; **setter calls total about 4.0 ms (0.7 us per call including the game code between them)**. The redundant calls' share of that is 2.75 ms (all functions).
   In mario, mobj and pik_00 `SetArray` has a gap of 7 to 15 us per call (npc gor_01: 1.6): the gap there holds the game's per-shape vertex work between the layout calls and the draw, not GX.

### Limits of these numbers

- The census makes the setters take their old bodies (`GX_REC_FAST_OWN` in the mode word): **in config N, with `gxfifo=1`, the redundant calls take the fast body** (word compares and a return; every hot setter of the tables has a FIFO body in `gx_state.c`, `SetFog` excepted: it keeps its `SAME` compare). So the "redundant" ms above
  are an upper bound of what a GX-layer skip could save, and in N that skip is already done. What stays in N for a redundant call is the game code that makes the call plus the call and the compare.
- Gap holds game code. Skipping a call at the GX layer removes the GX part only; skipping it at the game's call site (or replaying a record) removes the game part too.
- Azahar time, no LTO; the ratio between functions is more reliable than the absolute ms. The earlier census gives 8.94 ms (clean estimate) for this owner; the net gaps here sum to 7.17 ms: take the ms below x1.25 for the clean scale (and +-40 %).
- The 7,503 events of the earlier table are not reproduced: this run counts 5,607 setter calls and 116 prims in the `npcDisp` callback row. (The old row sums events of the callbacks grouped as "npc" by source file; not reconciled.)
- The dedup table sees only calls that go through the setters (list-internal setters are fed too); a list that sets state through another path would make later calls look redundant that are not. In the npc owner there is no such list.
- 4 windows of 60 frames each, one run per scene.

### The two cheapest identity-safe options (not built)

Both keep the GX state byte-identical (verify mode in the style of `nanim=2`: run the game's calls into a scratch state and compare), and both act at the game's call sites in `animdrv.c` and `mapdrv.c`, because GX-layer skipping of identical calls is
already in N (`gxfifo=1`). The ms are the net gaps of the calls removed (census units), and the same x1.25 for the clean scale.

1. **Material memo: skip `mapSetMaterialTev`, `mapSetMaterialLight`, `GXSetTevOp` and `animSetMaterial_Texture` when their inputs equal the last call's and the GX state they write is untouched since.**
   `mapSetMaterialTev` called 126 times a frame with 99.9 % redundant calls; the other three 60 to 100 %. This is the "TEV id memo keyed by `mapSetMaterialTev`'s inputs" of `PORT_3DS_NATIVE_RENDER.md`, taken to the call site: the key is (material pointer, flags, texture id) and the guard is the GX version words
   (`gx.version`, `gx_xf_version`) not changed by a foreign setter between. The four callers carry 0.72 + 0.45 + 0.24 + 0.33 = 1.74 ms of 7.17; 
   texture and `TexMtx` calls of `animSetMaterial_Texture` change per shape (`LoadTexObj` 80 %), so its share is only real when the texture is the same as the previous draw's (26 of 126): take 0.1 of its 0.33 for the sure part: option 1 saves **about 1.5 ms of 7.17 (21 %), about 1.9 ms clean**; mario, mobj and party (14 to 20 draws each) about 0.2 ms each.
2. **Vertex layout record in `renderProc` (animdrv.c:6662-6676): one record per shape in place of `ClearVtxDesc`, 4 x `SetVtxDesc`, 4 x `SetVtxAttrFmt`, 4 x `SetArray` (13 calls per draw, 1,638 a frame).** The sequence repeats exactly every frame (signature A 98 % seen in the previous frame; per shape the bases are fixed), so it can be
   recorded once per shape at `animPoseEntry` (nanim already builds per-shape data) and replayed as one state block, as nmap does for its layout block. Saves `SetArray` 0.81 + `SetVtxDesc` 0.23 + `SetVtxAttrFmt` 0.23 + `ClearVtxDesc` 0.05 = **1.3 ms of 7.17 (18 %)**, about **1.6 ms clean**; in pik_00 mobj (122 `SetArray` calls a frame) `SetArray` alone shows 1.87 ms of its 2.65 ms net gap, but most of that gap is game code at `SetArray` (see 5 above), which the record would skip only if the loop around the call is skipped too.

Not worth it: **batching the matrix loads** (`LoadPosMtx` + `LoadNrmMtx` + `LoadTexMtx` + `SetCurrentMtx` = 0.37 ms for the npc owner, 5 % of its net gap; the matrices change per draw, so nothing is skippable, only the call count). **Skipping redundant setters at the GX layer** is already done in N (above).
Together options 1 and 2 remove about 2.8 ms of the 7.17 (39 %): the npc owner would fall from about 8.9 to about 5.4 ms clean in gor_01. What is left is the vertex emission (Prim 3.2 ms: nanim does not take these 116 prims; their share is the next target) and the matrix loads.

Raw logs: `build/azahar-gor/game_log.txt`, `build/azahar-pik/game_log.txt` (not committed).
