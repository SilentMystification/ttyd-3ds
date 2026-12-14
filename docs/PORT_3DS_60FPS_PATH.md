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

- **1.0 (hangstall, 2026-12-01)** The #964 pik_00 runs with `gpudump=820` that "hung at record 825" were not a GPU
  hang first. r3 and r4: the watchdog report (10 s without a frame) names render phase 7 (the gpudump write before
  C3D_FrameEnd, rec 829 / 825); r4's `gpudump: ... .mem` and `.bin` lines come AFTER the `[CRASH]` lines, and its
  `fence wait for seq 825` only after them. So the dump's card writes took over 10 s on the render thread, the
  watchdog fired, `gpu_abort` unbound the GX queue, and the render thread's later C3D_FrameEnd went past the queue.
  No "waited 2 s" line appeared because `s_done` (RESET_STICKY) was never cleared: `wait_idle` spun and its
  timeout branch never ran. Fixed on branch hangstall (plain code): `s_done` cleared before each wait, GPU reset
  and hang dump only while the render thread waits for the GPU (phase 1), render thread parked after `gpu_abort`,
  watchdog held during the gpudump write. r5 (hang at frame 0 after r4's crash exit, start-up probe answered,
  three resets did not help) is the state a crash exit left behind: every exit now resets a hung GPU and calls
  gfxExit before aptExit. Console repro: `tools/port3ds/console_session/stall.json` (switch `stalltest`).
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

Follow `docs/archive/PORT_3DS_NATIVE_RENDER.md` (steps 1-5) with these additions:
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

## Game logic census (item 5.4)

Data from the new game-time timers (Debug mode only; no switch to remove). Azahar, dev build (`tools/port3ds/build.sh --dev --no-cia`, no LTO), mono, 2026-12-01,
config N = `gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1`, `gxthreadstats=60`. gor_01 and pik_00 are `story=30` (windows ending 841-961), battle is gon_02
`battle=1 btlauto=perfect` (windows ending 961-1021); each cell is the mean of 3 windows of 60 frames, one run per scene.

How it works (`port3ds/game/gametime.c`, marks in `src/mario/mariost.c`):
- `marioStMain` calls each subsystem in a fixed order. After each call one `plat_ticks()` read charges the time since the last mark to that subsystem (34 slots: `seqMain`
  ... `effMain`, the tail with the kiosk check, and `camDraw` = `marioStDisp`). The clock starts at the top of `marioStMain` and of `marioStDisp`. No locks, no allocation.
  Off (Debug mode off, or no `gametime=1`): one load and branch per mark. Since 2026-12-01 the census needs the switch `gametime=1` (with `gxthreadstats=N` for the period); `gxthreadstats` alone no longer starts it.
- The log line is `[GAMETIME] N frames: busy ... marked sum ... other ...` plus `us:` lines (per-frame us per slot) every `gxthreadstats=N` frames. Busy is the frame start
  to the frame hooks minus the pause time: the same quantity as `gxthread ... busy` (33.2 ms against 33.2 ms in gor_01). "Other" = busy - sum of the slots = the time in `main.c`
  between the calls (`DEMOBeforeRender`, `DEMODoneRender`), the frame hooks and `VIWaitForRetrace`'s own work.
- Second level (`GT2`): ticks around callees. `camDraw`: `camLetterBox`, `dispSort`, `dispDraw` (all cameras), `sysDummyDraw`, `portAnimPreEnd`, `dispReInit`.
  `marioMain`: `partyMain`, `marioMove`, `marioChkGnd`, `marioChkGnd2`, `marioChkOverhead`, `marioChkToge`, `marioPreDisp`, `marioBalloonMain`, `marioBottomless`,
  `marioForceMoveMain`, `marioMotion`, `marioUseParty`, `marioCamMain`, `marioMainEnd`. `evtmgrCmd` (a tick pair per script command) only with the extra
  switch `gametime2=1`, because it adds a tick pair per command.
- No game state is read or written. determ: `determ_ab.py` gor_01, same build with and without `gxthreadstats=60 gametime2=1`, frames 780-785: 6 of 6 shots identical.
  The GameCube matching build (`ninja`, G8ME01) stays 30 files OK (checked after the first set of marks; the second set added only `GT2`, which is a bare call there).

### Result

"Game logic" below = busy - `camDraw` = everything `marioStMain` does, plus "other". `camDraw` is the draw (the callbacks of the earlier census, their GX calls, `dispSort`).

| Scene | busy ms | camDraw (draw) ms | % busy | game logic (`marioStMain` + other) ms | % busy | of which other ms |
|---|---|---|---|---|---|---|
| gor_01 | 33.29 | 26.98 | 81.0 % | 6.31 | 19.0 % | 0.90 |
| pik_00 | 33.79 | 25.67 | 76.0 % | 8.12 | 24.0 % | 0.72 |
| battle | 14.74 | 12.90 | 87.5 % | 1.84 | 12.5 % | 0.84 |

Game-logic subsystems (ms per frame on Azahar, % of busy). Every subsystem not listed is under 0.1 ms in all three scenes (seq, card, bg, shadow, anim, window, hit, fade,
img, light, offscreen, item, case, icon, ext, win, statusWin, env, countDown, nameEnt, winMgr, eff, tail, pre), except where shown.

| Subsystem (call) | gor_01 ms | % | pik_00 ms | % | battle ms | % |
|---|---|---|---|---|---|---|
| `marioMain` (+ `partyMain`, `marioCamMain`) | 2.65 | 7.9 % | 4.45 | 13.2 % | 0.00 | 0.0 % |
| `mapDisp` (the game's, not the GX map draw) | 1.03 | 3.1 % | 1.75 | 5.2 % | 0.16 | 1.1 % |
| `evtmgrMain` (event scripts) | 0.43 | 1.3 % | 0.64 | 1.9 % | 0.03 | 0.2 % |
| `battleMain` | 0.01 | 0.0 % | 0.00 | 0.0 % | 0.39 | 2.7 % |
| `psndMain` (sound driver) | 0.22 | 0.7 % | 0.02 | 0.1 % | 0.28 | 1.9 % |
| `mobjMain` | 0.27 | 0.8 % | 0.28 | 0.8 % | 0.00 | 0.0 % |
| `mapMain` | 0.27 | 0.8 % | 0.00 | 0.0 % | 0.00 | 0.0 % |
| `npcMain` | 0.26 | 0.8 % | 0.05 | 0.2 % | 0.00 | 0.0 % |
| `camMain` | 0.10 | 0.3 % | 0.08 | 0.2 % | 0.04 | 0.3 % |
| other (main loop, hooks) | 0.90 | 2.7 % | 0.72 | 2.1 % | 0.84 | 5.7 % |

Top 5 inside the top subsystems (second-level timers; Azahar ms per frame, % of busy):

| Scene | Subsystem | Function | ms | % of busy | Calls/frame |
|---|---|---|---|---|---|
| gor_01 | `marioMain` 2.65 | `partyMain` | 1.11 | 3.3 % | 1 |
| gor_01 | | `marioMove` | 0.93 | 2.8 % | 1 |
| gor_01 | | `marioChkGnd` | 0.37 | 1.1 % | 1 |
| gor_01 | | `marioChkOverhead` | 0.15 | 0.5 % | 1 |
| gor_01 | | `marioPreDisp` | 0.04 | 0.1 % | 1 |
| pik_00 | `marioMain` 4.45 | `partyMain` | 1.88 | 5.6 % | 1 |
| pik_00 | | `marioMove` | 1.84 | 5.4 % | 1 |
| pik_00 | | `marioChkGnd` | 0.46 | 1.4 % | 1 |
| pik_00 | | `marioChkOverhead` | 0.20 | 0.6 % | 1 |
| pik_00 | | `marioPreDisp` | 0.04 | 0.1 % | 1 |
| pik_00 | `evtmgrMain` 0.64 | `evtmgrCmd` (all script commands; run with `gametime2=1`) | 0.62 | 1.8 % | 47 |
| battle | `battleMain` 0.39, `psndMain` 0.28 | not split (no callee timers placed) | - | - | - |

Not split: `mapDisp` (1.0 / 1.8 ms; its phases are the `mapdispjob` / `mapmtxjob` work of `PORT_3DS_GAMEPAR.md`), `battleMain`, `psndMain`, `npcMain`, `mobjMain`. The sum of the
`marioMain` callees (2.6 and 4.4 ms) is the whole `marioMain` row, so nothing in it is outside these callees. `partyMain` runs the partner's update.

### What this changes

1. **The "game logic and glue" row of the item 5.3 census was too large, and most of it is not game logic.** Measured directly, the game logic is 6.3 / 8.1 / 1.8 ms
   (19 / 24 / 12.5 % of busy), where the census estimated 6.8 / 9.4 / 8.4 ms (21 / 28 / 55 %). gor_01 and pik_00 agree within the census's +-15 %. Battle does not: about 6 ms of the
   8.4 ms (`camDraw` 12.9 ms clean against 6.9 ms of callbacks) sit in `camDraw` outside the callback tick pairs. Probably `dispDraw`'s own GX state setters per entry, inflated by the census's setter hooks (not measured). In the battle scene
   `dispDraw` takes 12.3 ms of 14.7 ms. A split of `dispDraw` into callbacks and the setters between them is still open (the ticks of the item 5.3 census give the callbacks only).
2. **`marioMain` is the biggest game-logic subsystem** in the field: 2.65 ms in gor_01, 4.45 ms in pik_00 (7.9 / 13.2 %), and `partyMain` + `marioMove` are 77 % / 84 % of it. `mapDisp` is second (1.0 / 1.8 ms),
   `evtmgrMain` third (0.4 / 0.6 ms; in pik_00 nearly all of it is the 47 script commands per frame).
3. **Battle game logic is small** (1.8 ms, 12.5 %): `battleMain` 0.39, `psndMain` 0.28, "other" 0.84 (the main loop's own work and the frame hooks; the same 0.7 to 0.9 ms in all three scenes). The 15.3 ms
   battle busy is the draw, 87 %.
4. For item 5.4 the targets by size are: `marioMain` (`partyMain`, `marioMove`), `mapDisp`, the draw's non-callback part, `evtmgrCmd`. Together `marioMain` + `mapDisp` + `evtmgrMain` are 4.1 ms (12 %) in gor_01 and
   6.8 ms (20 %) in pik_00.

Caveats: Azahar dev build without LTO, one run per scene, 3 windows; each mark costs one `plat_ticks()` call (about 35 per frame; the cost is inside the slot it ends, not measured separately). The second-level `GT2` timers add
about 20 tick pairs per frame; `gametime2=1` adds one per script command (47 per frame in pik_00). Raw: `build/azahar-gt-gor`, `-pik`, `-bat` (`game_log.txt`, `[GAMETIME]` lines).

## Map cost under nmap

Question: with config N the census charges the map owner 9.0 ms (gor_01) and 13.7 ms (pik_00). Where do those ms go? Data only; no optimisation.

**Timers** (kept, Debug mode only, no switch): `port3ds/include/port3ds/mapcost.h`, `port3ds/game/gx/gx_mapcost.c`. Lap timing inside the map draw
callbacks (`mapDispMapObj`, `mapDispMapGrp` and their `_off` variants): each `mc_lap(bucket)` charges the time since the previous lap to a bucket, so the buckets
partition the callback time exactly. Laps are in `_mapDispMapObj` and `nmapDrawParts` (`src/driver/mapdrv.c`), in `gx_dlcache_run_lists`/`bat_open`/`bat_close` and in
`gx_draw_batch_begin` (only while a native mesh is drawn). They are on only when Debug mode is on and the switch `mapcost=1` is set (the lines still print every `gxthreadstats=N` frames); the `mapcost` lines appear next to the `nmap N frames` line.
`mapDisp` (queue + cull pass, outside the callbacks) has one timer pair. Setters and list calls per bucket come from the `gxown` hooks, so they need `gxown=N`
as well; GX-level draws come from `gx_draws_total()` at each lap.
Each lap costs about 369 ticks (1.4 us) in Azahar (one `svcGetSystemTick`); the log calibrates this at start-up (2000 empty laps) and prints "raw" and "net" (raw minus laps x that cost).
Use **net**. A bucket with net under 0.1 us per lap is below the timer's resolution.

**Method.** Azahar, dev build (no LTO), mono, 2026-12-01, `map=<scene> story=30`, config N, `gxthreadstats=60`, last 60-frame window (frames 901-961; windows were constant).
Two runs per scene: timers alone (ms, laps, draws) and with `gxown=60` (setters, list calls: the ms of that run are inflated by the census hooks and are not used).
Raw logs: `build/mc-gor_01-T`, `build/mc-pik_00-T` (timers), `build/mc-gor_01-S`, `build/mc-pik_00-S` (with `gxown`).
All ms are Azahar ms (emulated ticks), per frame. The sum of the net buckets (9.8 / 14.5 ms) agrees with the census estimate of the clean owner cost (9.0 / 13.7 ms) to 9 %.

### Counts per frame

| | gor_01 | pik_00 |
|---|---|---|
| draw callbacks (`mapDispMapObj`/`Grp` calls) | 131 | 297 |
| objects drawn (`_mapDispMapObj` runs) | 240 | 297 |
| objects culled/skipped in the callbacks | 0 (culling is in `mapDisp`) | 0 |
| `mapDisp`: objects walked / dispEntry calls (walked minus queued = hidden, in a group or culled) | 1,122 / 131 | 1,303 / 297 |
| `mapDisp` time (not in the owner's 9.0 / 13.7 ms) | 1.03 ms | 1.75 ms |
| parts drawn native (`nmap N frames: native`) | 229 | 313 |
| parts drawn by the GX path | 16 (all `format`: map file below 1.02, immediate GXBegin vertices, or a mesh without packed lists) | 45 (23 `dyn`, 22 `format`) |
| objects with no nmap record (the old loops draw them) | 22 (`kind`; 0.003 ms) | 0 |
| matrix loads (pos + nrm) | 262 | 341 |
| GX setter calls from the map callbacks (`gxown` run) | 2,135 | 3,270 |
| GX list calls (`GXCallDisplayList`) by the GX path | 1,705 | 2,804 |
| GX-level draws, all | 4,713 | 5,792 |
| ... of them the native parts (`gx_draw_batch_end` in `mesh:` rows) | 3,107 | 2,978 |
| ... of them the GX-path parts (display-list and lit fallback, the rest closes in the next native part's `classes` lap) | 1,606 | 2,814 |

### Where the time goes (net ms per frame, group sums)

| Group | gor_01 ms | % | pik_00 ms | % | items | us per item |
|---|---|---|---|---|---|---|
| native mesh path (`gx_ret_draw_mesh`: batch open, `ensure_state`, route, chunk draw, close) | 5.05 | 52 % | 6.90 | 48 % | 229 / 313 native parts | 22.0 / 22.0 |
| native part prelude and epilogue (ctx, texmtx + last-stage blend, apply deltas, classes, after) | 2.06 | 21 % | 2.82 | 19 % | 229 / 313 native parts | 9.0 / 9.0 |
| GX fallback parts | 1.90 | 19 % | 4.09 | 28 % | 16 / 45 GX parts | 118 / 91 |
| per object (matrices, cull/fog, group blend/z setters, nmap lookup, glue, tail) | 0.78 | 8 % | 0.71 | 5 % | 240 / 297 objects | 3.2 / 2.4 |
| **map callbacks, sum** | **9.79** | | **14.53** | | | |

### gor_01 (Rogueport), per bucket

| Bucket | net ms | laps/frame | us per lap | setters | list calls | draws |
|---|---|---|---|---|---|---|
| glue (callback entry, between objects) | 0.019 | 240 | 0.08 | - | - | - |
| group blend/z setters | 0.180 | 240 | 0.75 | 545 | 0 | 0 |
| matrices (concat + loads) | 0.290 | 240 | 1.21 | 502 | 0 | 0 |
| cull get/set + fog | 0.110 | 240 | 0.46 | 289 | 0 | 0 |
| nmap lookup | 0.097 | 240 | 0.40 | 0 | 0 | 0 |
| part: texmtx + last-stage blend | 0.202 | 245 | 0.82 | 466 | 0 | 0 |
| native: `gx_ret_ctx` | 0.440 | 229 | 1.92 | 0 | 0 | 0 |
| native: apply deltas | 0.704 | 229 | 3.07 | 0 | 0 | 0 |
| native: classes | 0.678 | 229 | 2.96 | 0 | 0 | 1,103 (batches of GX parts closed here) |
| native: mesh (rest in `gx_ret_draw_mesh`) | 0.102 | 229 | 0.44 | 0 | 25 | 11 |
| native: ctx_after + count | 0.038 | 229 | 0.16 | 0 | 0 | 0 |
| mesh: preamble + list check + previous close | 0.253 | 224 | 1.13 | 0 | 0 | 0 |
| mesh: `bat_open` checks | 0.367 | 224 | 1.64 | 0 | 0 | 0 |
| mesh: `gx_draw_batch_begin` / `ensure_state` | 1.458 | 224 | 6.50 | 0 | 0 | 0 |
| mesh: `gx_draw_batch_begin` / `vsh_state` | 0.057 | 224 | 0.25 | 0 | 0 | 0 |
| mesh: `gx_draw_batch_begin` / `gx_vsh_batch_route` | 0.810 | 224 | 3.62 | 0 | 0 | 0 |
| mesh: `gx_draw_batch_begin` / rest (light + const rows) | 0.492 | 224 | 2.20 | 0 | 0 | 0 |
| mesh: close up to and with the chunk draw | 1.417 | 226 | 6.27 | 0 | 0 | 0 |
| mesh: `gx_draw_batch_end` | 0.044 | 226 | 0.19 | 0 | 0 | 3,107 |
| mesh: close rest + return | 0.047 | 224 | 0.21 | 0 | 0 | 0 |
| GX fallback: display-list part (16 parts) | 1.895 | 16 | 118.5 | 202 | 1,680 | 492 |
| object without nmap record | 0.003 | 22 | 0.13 | 0 | 0 | 0 |
| tail (depth bias, tev reset) | 0.079 | 240 | 0.32 | 131 | 0 | 0 |
| **sum** | **9.79** | | | 2,135 | 1,705 | 4,713 |

### pik_00 (Petal Meadows), per bucket

| Bucket | net ms | laps/frame | us per lap | setters | list calls | draws |
|---|---|---|---|---|---|---|
| glue | 0.012 | 297 | 0.04 | - | - | - |
| group blend/z setters | 0.025 | 297 | 0.08 | 0 | 0 | 0 |
| matrices (concat + loads) | 0.379 | 297 | 1.27 | 638 | 0 | 0 |
| cull get/set + fog | 0.133 | 297 | 0.44 | 334 | 0 | 0 |
| nmap lookup | 0.115 | 297 | 0.38 | 0 | 0 | 0 |
| part: texmtx + last-stage blend | 0.275 | 358 | 0.76 | 631 | 0 | 0 |
| native: `gx_ret_ctx` | 0.445 | 336 | 1.32 | 0 | 0 | 0 |
| lit: `mapSetLight` + key (4 parts) | 0.016 | 4 | 4.06 | 0 | 0 | 0 |
| native: apply deltas | 0.957 | 313 | 3.05 | 0 | 0 | 0 |
| native: classes | 1.083 | 313 | 3.45 | 0 | 0 | 1,631 (batches of GX parts closed here) |
| native: mesh (rest in `gx_ret_draw_mesh`) | 0.062 | 313 | 0.20 | 0 | 1 | 0 |
| native: ctx_after + count | 0.048 | 313 | 0.15 | 0 | 0 | 0 |
| mesh: preamble + list check + previous close | 0.289 | 312 | 0.92 | 0 | 0 | 0 |
| mesh: `bat_open` checks | 0.508 | 312 | 1.62 | 0 | 0 | 0 |
| mesh: `gx_draw_batch_begin` / `ensure_state` | 2.014 | 312 | 6.44 | 0 | 0 | 0 |
| mesh: `gx_draw_batch_begin` / `vsh_state` | 0.077 | 312 | 0.24 | 0 | 0 | 0 |
| mesh: `gx_draw_batch_begin` / `gx_vsh_batch_route` | 1.169 | 312 | 3.74 | 0 | 0 | 0 |
| mesh: `gx_draw_batch_begin` / rest | 0.633 | 312 | 2.02 | 0 | 0 | 0 |
| mesh: close up to and with the chunk draw | 2.017 | 312 | 6.44 | 0 | 0 | 0 |
| mesh: `gx_draw_batch_end` | 0.060 | 312 | 0.19 | 0 | 0 | 2,978 |
| mesh: close rest + return | 0.067 | 312 | 0.21 | 0 | 0 | 0 |
| GX fallback: display-list part (5 parts) | 0.446 | 5 | 89.3 | 59 | 346 | 75 |
| GX fallback: lit part (40 parts: 23 `dyn` + the lit `format` ones) | 3.648 | 40 | 91.2 | 1,368 | 2,458 | 1,108 |
| tail (depth bias, tev reset) | 0.045 | 297 | 0.15 | 240 | 0 | 0 |
| **sum** | **14.53** | | | 3,270 | 2,804 | 5,792 |

### What the data says

1. **Native parts cost about 31 us each, in two blocks.** The mesh path is 22 us per part (about 1.6 us per list member in gor_01: 3,107 members in 229 parts, 13.6 per part). Its big pieces are `ensure_state`
   at 6.5 us, the chunk draw at 6.3 us (`plat_gpu_chunk_draw`; includes the cull and the copy of the chunk's words), `gx_vsh_batch_route` at 3.6 us, the light and const rows at 2.1 us and the batch checks at 1.6 us per part.
   The prelude and epilogue take 9 us per part: apply deltas 3.0, classes 3.0 to 3.4, ctx 1.3 to 1.9, texmtx + last-stage blend 0.8.
   The GX setters left in the native path are the per-object ones and the texmtx/blend pair (gor_01: 466 + 502 + 545 + 289 + 131 per frame); the native parts' own cost is bookkeeping in the gx_ret and batch code, not GX calls.
2. **The GX-path parts are 19 % (gor_01) and 28 % (pik_00) of the owner for 7 % and 13 % of the parts**: 90 to 120 us each, 4 to 5 times a native part. In pik_00 they own 1,368 of the 3,270 setters
   and 2,458 of 2,804 list calls. The 40 lit GX parts in pik_00 cost 3.65 ms (23 of them `dyn`: retrace-driven colour, the queen scroll, shadow and highlight flags, `mapdrv.c` `NM_DYN_FLAGS`; 17 `format`);
   the 5 display-list GX parts are `format` too.
3. **Per object work is small** (0.78 / 0.71 ms): matrices 1.2 to 1.3 us (concat + 1 to 2 loads), cull/fog 0.45 us, group blend/z setters 0.75 us in gor_01 (0.08 in pik_00: fewer group members). The old loop is not a factor
   (22 objects, 0.003 ms). `mapDisp` (culling and queueing, 1.0 / 1.7 ms) is outside the owner's number and is in the "game logic and glue" row of the census.
4. **Timer limits.** One lap = 1.4 us of timer bias, removed by calibration, so rows under 0.5 us per lap are +-0.2 us. GX-level draws are attributed when a batch closes: the GX-path parts' batches close at the
   next GX call, which is often the next native part's `gx_ret_apply`/`classes`; the 1,103 / 1,631 draws in the `classes` row belong to GX-path parts (the owner total, 4,713 / 5,792, equals the census's 4,738 / 5,793 less 25 / 1 outside the callbacks).
   The `gxown` run's ms are 24 % higher (hook cost); only its setter and list-call counts are used.

### What "GX-level draws" counts (the 4,738 / 5,793)

It counts draws of the GX layer, **native parts included**, and it counts list members, not PICA draws.
- `gx_own.c` `flush()` (port3ds/game/gx/gx_own.c:142-147) takes the difference of `gx_draws_total()` (`gx_internal.h:489`, `gx_stat_draws_done + gx_stat_draws`) at every hook and charges it to the running owner.
- A native part reaches `gx_ret_draw_mesh` (`mapdrv.c:2647`) -> `gx_dlcache_run_lists` (`gx_dlcache.c:1794`), which opens the part's batch, sets `s_act_pos = n` (n = number of packed lists of the mesh)
  and closes it at once; the close calls `gx_draw_batch_end(s_act_group, p, ...)` (`gx_dlcache.c:1416`) with p = n, and that does `gx_stat_draws += n` (`gx_draw.c:3414`). The PICA draws of the batch go out as one
  gxchunk (`plat_gpu_chunk_draw`), so one native part adds n (here 13.6 on average) to the count while it costs one chunk draw.
- The GX fallback adds one per draw it makes (`gx_stat_draws++` at the shader and immediate draw sites of `gx_draw.c`) and, for a batch closed there, n per batch the same way.
- So in gor_01: 3,107 of the 4,713 are native parts (66 %, 229 parts), 1,606 (34 %) are the 16 GX-path parts (100 draws per part; `format` parts). In pik_00: 2,978 (51 %, 313 native parts)
  and 2,814 (49 %, 45 GX parts, 62 per part). The draw count therefore overstates the remaining GX work for gor_01 and is a fair measure only for the GX-path parts.

Determinism: `determ_ab.py` gor_01, base (`port3ds` head) against this branch with `gxthreadstats=60` (timers on), config N, shots 780-783: 4 of 4 identical.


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

## npcmemo (branch `npcmemo`, 2026-12-01)

Switch `npcmemo=1` (`=2` verify), default 0; code `port3ds/game/gx/gx_memo.c`, API `port3ds/include/port3ds/gxmemo.h`, call sites in `mapdrv.c` and `animdrv.c` (all under `TARGET_PORT`). A skip needs an equal key and the GX state words the earlier call wrote (compared byte by byte, not a version) still in place, and no recording on.
Memoized: `mapSetMaterialTev` (with the `GXSetTevOp` inside it) for flags without the shadow/projection/highlight/charge-shine/callback bits and draw modes other than 8 and 9 with a texture; `mapSetMaterialLight` when no paper/craft/no-amb flag is set and no character light is hit (key: flags, character ambient colour); `animSetMaterial_Texture` for 1-2 textures (key: every descriptor and animation word it reads). Never memoized: the matrix, retrace and scroll branches of the TEV function, and every lit `mapSetMaterialLight` (it reads light objects, camera and position). Vertex layout in `renderProc`: not a skip (the arrays change per shape) but one direct write of the end state in place of the 13 calls; vertex versions are bumped once and only on a change.
Azahar, dev build, config N: verify (`npcmemo=2`) gor_01, pik_00, battle: 0 differ. Unchanged share of calls (gor_01): tev 92 %, chan 94 %, tex 23 %.

## Mario and partner hot spots

Question: `marioMain` is 2.65 ms (gor_01) and 4.45 ms (pik_00) in the census of item 5.4; `partyMain` and `marioMove` are 77 to 84 % of it. Where inside them is the time, and which collision work repeats?

**Method.** Azahar, dev build (`tools/port3ds/build.sh --dev --no-cia`, no LTO), mono, 2026-12-01, config N = `gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1`, `gxthreadstats=60`, `story=30`, one run per scene, game frames 1-1090.
Mario walks: `padscript=wait*790,cr*50,cl*50,cr*50,cl*50,cr*50,cl*50,cr*50,cl*50` (the circle pad pushed right and left, 50 frames each, from frame 790); the partner follows. Table values are the mean of the 4 windows ending at frames 901 to 1081.
"Standing" uses the 2 windows ending at 721 and 781 (no input; Mario and partner stand).

Debug-only timers (switch `gametime=1`, plus `gxthreadstats=N`; nothing runs with Debug mode off):
- `GT2_SCOPE(id)` (`port3ds/include/port3ds/gamepar.h`): one line at the top of a function; a cleanup attribute charges the time at every return. Third-level slots in `src/mario/mario.c` (`marioMoveMain`, `marioMove_screenPos`), `src/mario/mario_hit.c` (`marioCheckWall`, `searchFrontWall`, `marioChkWallAround`, `dou10_yoko_yari`, `marioSearchFrontWall_staying`, `marioSearchUnder`, `marioSearchGround`, `marioChkFrontStep`) and `src/party.c` (`driveParty`; the partner's `marioUsePartyMain`, move function and `partyPreDisp` through `GT2`).
  Times are inclusive: slots nest (`marioChkWallAround` runs inside `marioCheckWall` and, for the partner, inside the partner's move function).
- `hitCheckVecFilter` (`src/driver/hitdrv.c`, TARGET_PORT only; the game's body is renamed `hitCheckVecFilter_body` and a wrapper times it): per call the ticks, the active-list entries visited, the entries that pass the filter callback, the entries inside the bounding sphere, their triangles, and the triangles that reach the ray test (back-face culled ones excluded).
  Each call is charged to the innermost slot running, to the outermost `GT2` slot and to the caller (its return address, resolved with the ELF symbols). A hash of the query (position, direction, distance, filter) counts "same query earlier this frame" (dupF) and "same query in the previous frame" (dupP). `hitCheckSphereFilter` and `hitCheckVecHitObjXZ` are counted too: **Mario and the partner never call them** (0 in all windows).
- The timers cost ticks: about 60 hit calls and 12 scopes a frame, 2 `plat_ticks` each. The totals here (gor_01 3.49 ms, pik_00 4.52 ms) are above the census (2.65, 4.45): the timers, Mario walking and other Azahar runs on the host. Use the ratios; take absolute ms as +-25 %.
- No partner functions carry scopes. A scope in `party_hit.c` / `party_move.c` changed the stack and made the partner crash (see "Found on the way"); the partner is split by the caller address of each ray instead.
- determ: `determ_ab.py`, base (`port3ds`) against this branch, gor_01, config N: frames 780-785 6 of 6 identical; with `gxthreadstats=60` and the walking padscript, frames 900-905 6 of 6 identical. GameCube build (`configure.py --version G8ME01`, `ninja`): 100 %.

### gor_01 (Mario walking; per frame, Azahar)

| Function | ms | calls/f | us/call | rays/f | entries walked/f | sphere-pass entries/f | triangles in range / tested per f |
|---|---|---|---|---|---|---|---|
| `marioMain` (all) | 3.49 | 1 | | | | | |
| `partyMain` | 1.54 | 1 | 1544 | 26.6 | 3615 | 142 | 1062 / 333 |
| - move function (`driveParty`) | 1.46 | 1 | 1460 | 15.9 | 2164 | 88 | 700 / 312 |
| - `marioChkWallAround` (Mario 16 rays + partner about 10.7 rays, 2 calls) | 1.39 | 2 | 697 | 26.7 | 3626 | 135 | 932 / 64 |
| `marioMove` | 1.06 | 1 | 1061 | 20.0 | 2720 | 102 | 709 / 52 |
| - `marioCheckWall` | 1.05 | 1 | 1047 | 20.0 | 2720 | 102 | 709 / 52 |
| - `searchFrontWall` (xz rays) | 0.21 | 1 | 206 | 4.0 | 544 | 20 | 140 / 9 |
| `marioChkGnd` | 0.49 | 1 | 488 | 7.0 down | 952 | 58 | 674 / 314 |
| - `marioSearchGround` (5 down rays) | 0.31 | 1 | 310 | 5.0 | 680 | 25 | 170 / 150 |
| - `marioSearchUnder` (1 down ray) | 0.11 | 1 | 106 | 1.0 | 136 | 28 | 469 / 134 |
| - `marioChkFrontStep` (1 down ray) | 0.06 | 1 | 64 | 1.0 | 136 | 5 | 35 / 30 |
| `marioChkOverhead` (5 up rays, `marioSearchHead`) | 0.23 | 1 | 227 | 5.0 up | 680 | 30 | 235 / 13 |
| `marioPreDisp` | 0.12 | 1 | 119 | 0 | | | |
| `marioMotion`, `marioBalloonMain`, `marioMainEnd`, rest | < 0.02 each | | | | | | |
| Not in `marioMain`: `shadowDisp` (in `dispDraw`) | 0.54 | 7.6 rays | 70 per ray | 7.6 down | 1035 | 86 | 974 / 344 |

Ray cost: 1.25 ms (partyMain) + 0.91 (marioMove) + 0.42 (marioChkGnd) + 0.19 (marioChkOverhead) = **2.8 ms of the 3.49 ms (80 %) is `hitCheckVecFilter`**, 59 rays a frame, 45 us a ray on average. Most of it is the walk of the active list: **136 entries a ray, 5 pass the sphere, 35 triangles in range, 2.4 reach the ray test** (xz rays).
A fit over the slots (0.3 us an entry, 0.5 us a triangle tested, 0.05 us a triangle in range) gives 2.4 ms for the entry walk and 0.4 ms for the triangle tests in `marioMain`.

Standing: `marioMove` 1.24 ms (`marioSearchFrontWall_staying` 1.22 ms, 32 xz rays through `marioChkWallAround`), `partyMain` 1.50, `marioChkGnd` 0.47, `marioMain` 3.52. **dupPrev is 86 to 100 % in every slot**: the rays of a still frame equal the rays of the frame before.
Walking: dupPrev is 0 % for Mario (his position moves) and 40 % for the partner (it waits part of the time).

### pik_00 (Mario walking; per frame, Azahar)

| Function | ms | calls/f | us/call | rays/f | entries walked/f | sphere-pass entries/f | triangles in range / tested per f |
|---|---|---|---|---|---|---|---|
| `marioMain` (all) | 4.52 | 1 | | | | | |
| `partyMain` | 2.00 | 1 | 1998 | 26.8 | 1529 | 286 | 8011 / 2338 |
| - move function (`driveParty`) | 1.92 | 1 | 1924 | 15.9 | 906 | 175 | 5028 / 1454 |
| - `marioChkWallAround` (2 calls) | 2.09 | 2 | 1046 | 26.9 | 1535 | 267 | 7250 / 2162 |
| `marioMove` | 1.57 | 1 | 1571 | 20.0 | 1140 | 196 | 5329 / 1591 |
| - `marioCheckWall` | 1.56 | 1 | 1557 | 20.0 | 1140 | 196 | 5329 / 1591 |
| - `searchFrontWall` | 0.30 | 1 | 298 | 4.0 | 228 | 38 | 1061 / 312 |
| `marioChkGnd` | 0.53 | 1 | 533 | 7.0 down | 399 | 80 | 2225 / 897 |
| - `marioSearchGround` | 0.34 | 1 | 336 | 5.0 | 285 | 47 | 1298 / 562 |
| - `marioSearchUnder` (2 calls) | 0.22 | 2 | 109 | 2.0 | 114 | 46 | 1244 / 414 |
| - `marioChkFrontStep` | 0.08 | 1 | 78 | 1.0 | 57 | 10 | 304 / 126 |
| `marioChkOverhead` | 0.24 | 1 | 244 | 5.0 up | 285 | 60 | 1846 / 202 |
| `marioPreDisp` | 0.12 | 1 | 121 | 0 | | | |
| Not in `marioMain`: `shadowDisp` | 0.56 | 8.0 rays | 70 per ray | 8.0 down | 454 | 76 | 2205 / 809 |

Ray cost: 1.70 + 1.41 + 0.46 + 0.21 + 0.10 = **3.9 ms of 4.52 ms (86 %) is `hitCheckVecFilter`**, 60 rays a frame, 66 us a ray. Here the list is short (57 entries a ray) and the triangles are many: **270 in range, 80 reach the ray test**. By the same fit the ray time of `marioMain` is: entry walk 1.0 ms, triangle tests 2.6 ms, in-range loop 0.4 ms.
Standing: `marioMain` 5.10 ms, `marioMove` 2.08 (`marioSearchFrontWall_staying` 2.06 ms), `partyMain` 2.13; dupPrev 100 % in all slots.

### What the numbers say

- Both scenes: **the cost of Mario and the partner is the collision ray, not the game logic around it** (80 to 86 %). The rays a frame come from the code and are fixed: Mario walking 20 xz (16 in `marioChkWallAround`, 4 in `searchFrontWall`) + 7 down + 5 up; standing 32 + 8 xz + 7 down + 5 up. The partner adds 26 to 27 (11 to 16 of them in its move function: `partyChkWall`, `partyChkGnd` and the motions).
- gor_01 is bound by the active-list walk (136 entries a ray; 5 pass the sphere test; the filter callback `chkfilterVec` runs on each of the 136 before the sphere test, and `PSVECDistance` does a square root per entry). pik_00 is bound by triangles (80 a ray reach the exact test).
- `hitCheckSphereFilter` and `hitCheckVecHitObjXZ` are not used by Mario or the partner. Name lookups (`hitNameToPtr`) are not in these slots.
- Not asked, found on the way: `shadowDisp` casts 7.6 to 8 down rays a frame inside `dispDraw`: 0.54 to 0.56 ms, 70 us a ray (the same primitive; dupPrev 79 to 100 %).

### The two best identity-safe options (not built)

Both keep the ray result byte-identical: the same arithmetic on the same triangles, the same entry order (the first closest hit wins a tie), the same filter calls with the same result. Verify mode in the style of `nanim=2`: run the new and the old path on each ray and compare the `HitCheckQuery` and the returned entry.

1. **Cheap reject first in the entry walk (a spatial pre-filter for `hitCheckVecFilter`).** Today each active entry gets the filter callback, then `PSVECDistance(endPos, centerWorld)` (a square root on the VFP) against `reach + radius`. Do the cheap test first: a squared-distance compare with a small safety margin (reject only when clearly out of reach; entries inside the margin go on to the old exact test), then the callback (the callbacks are pure: no state is written; `chkfilterVec` does 3 `strcmp` on map-object entries).
   A per-batch candidate list is the same idea at a larger scale: `marioChkWallAround`, `marioSearchGround` and `marioSearchHead` fire 16 or 5 rays from one spot, so one pass of the active list per batch (a sphere around the batch, in list order) leaves about 5 to 10 candidates for the rays of that batch.
   Estimated saving, from the fit above (0.3 us an entry; about 90 % of the entry walk removed): **gor_01 about 2.1 ms of 3.49 (60 %), pik_00 about 0.9 ms of 4.52 (20 %)**, in the units of this run; for census units take x0.76 (gor_01) and x1.0 (pik_00). No new memory for the pre-filter; the candidate list is a stack array.
2. **Triangle bounding-box reject before the exact test (`tempfunc`, `checkTriVec_xz`, `tempfunc3`).** In pik_00 80 triangles of 270 in range reach the ray test and 1 or 2 are the answer. Keep a small axis-aligned box per `HitVector` (computed where `hitCalcVtxPosition` fills the triangle, once per matrix change) and skip the exact test when the ray segment (position, direction x distance, grown by a margin of 0.01) cannot touch the box. A "maybe" still goes to the old test, so the result is identical.
   Estimated saving: 80 to 90 % fewer exact tests; **pik_00 about 2.2 ms of 4.52 (49 %), gor_01 about 0.3 ms of 3.49 (9 %)**. Memory: 24 bytes a triangle (min and max as f32; check the total triangle count of the loaded maps first, `HitVector` is 0x54 bytes). The two options together: pik_00 about 3.0 ms, gor_01 about 2.4 ms (option 2 works on the triangles that option 1 leaves).
- Not in the top 2 (conditional): **a frame-to-frame ray cache** keyed on the exact query and a "collision world unchanged" counter (`hitMain`, `hitObjFlag*`, `hitObjAttr*`, entry add and delete). dupPrev is 86 to 100 % while Mario and the partner stand and 0 to 40 % while they walk. It would remove nearly all of the 2.8 ms (gor_01) / 3.9 ms (pik_00) at idle, and about 0.5 ms while walking (the partner). Idle frames are not the frames that miss 60 fps, so it does not help the worst case.
- Float math in the hot loops (owner rule): `tempfunc*` and `checkTriVec_xz` use single-precision VFP; the divide `-dotProduct / denom` runs twice for each accepted triangle and the sphere test does a square root per entry. `marioSearchGround` and `marioChkWallAround` call `sin` and `cos` (double) once per call, not per ray. None of that is hot (under 0.05 ms).

### Found on the way (bug; fixed in the port on branch `hitfast`, see KNOWN_GAME_BUGS.md)

`partyChkGnd` (`src/party/party_hit.c`) reads `a` (the step-up height) after `partyChkFrontStep(party, 11.0f, &a, &b, &c)` even when that call finds no ground in front and does not write `a`. The test `a - party->position.y >= 5.0f` then reads a stack leftover. In the port the leftover depends on the stack depth of earlier calls: a one-line scope timer in the partner's collision functions changed it, the partner started a step-up motion (`partyChgMot(party, 6)`), and `party_move_mode_walk` then read a wild `hitobjStandOn` (Azahar "unmapped Read32" in `party_move_mode_walk`, then the emulator exited with status 132). With the base build the leftover is harmless. On hardware this could be a data abort. Not changed here (the GC build must keep its code); in the port an initialised `a` (a value below `position.y`) would remove the dependence.
This also means: debug timers in the partner's code can change game state. The `hitCheckVecFilter` wrapper and the Mario scopes did not (determ identical, above).

Raw logs: `build/azahar-mp-gor/game_log.txt`, `build/azahar-mp-pik/game_log.txt` (not committed).

## hitfast (branch `hitfast`, 2026-12-01)

Switch `hitfast=1` (`=2` verify), default 0; code in `src/driver/hitdrv.c` and `include/driver/hitdrv.h`, all under `TARGET_PORT`.
- Entry walk: before the filter callback and the square root, `d2 > (reach + radius)^2 * 1.001` skips the entry (only for `reach + radius >= 0`). All callbacks are pure (`chkfilter*`, `chkFilterAttr*`, `_filter`: attribute reads, `strcmp`, `mobjHitObjPtrToPtr`), so the skipped call has no effect.
- Triangles: one `HitBox` a triangle (centre, half extent grown by 0.05, normal quantised to 1/127; 32 B; `memalign(32)`; NULL = no box). Down and up rays: XZ box test, and a height test for triangles with `|ny| >= 0.1`. Horizontal rays: a height test for such floor-like triangles, then the segment-box test. Other rays: the segment-box test (separating axes). A reject needs the ray at least about 0.03 off the triangle plane (integer guard on the quantised normal); the rest goes to the exact test.
  Memory: 32 B a triangle (the map heap is untouched). Unlimited rays (`targetDistance < 0`) get the entry skip and the down/up XZ test only.
- Not rigorous in one case: a triangle whose three vertices are collinear to within float noise accepts points on its line; a ray within 1e-3 of such a line is not covered. `hitfast=2` finds no such case in the scenes below.
- Azahar, dev build, config N, walking padscript, `gxthreadstats=60`, ray census (`mario+party` = `top:` slots without `dispDraw`, mean of 2 to 3 windows ending 901-1021): gor_01 49.9 / 49.2 / 50.2 to 29.7 / 28.7 / 29.7 us a ray (3.0 to 1.8 ms a frame), pik_00 69.4 / 63.9 to 61.2 / 56.5 us a ray (4.1 / 3.8 to 3.7 / 3.4 ms). Triangles run through the exact test fall by 87 % (pik_00 `marioMove` 1486 to 186 a frame) but Azahar does not model the cache: the per-triangle box test costs about as much as the exact test's first exit, so pik_00 gains little here. The box is 32 B against 84 B for a triangle; the console decides.
- Verify `hitfast=2`: gor_01 and pik_00 (walking, 1100 frames), battle gon_02 (1000 frames): differ 0. determ (frames 900-905, walking): `hitfast=1` against off 6 of 6 identical in gor_01 and pik_00; this branch (off) against `port3ds` 6 of 6 identical in gor_01.
- LTO build, `gx_perf_ab.py --repeat 2` (windows ending 722-841, mostly standing): gor_01 busy 46.9 to 45.7 ms, pik_00 52.3 to 52.4 ms.
- GameCube build: 100 %.

## LTO ablation bounds (branch `ablate`, 2026-12-01, clean)

Question: true upper bounds, in the LTO build, of what each draw owner and the game logic cost core 0. Data only.

**Build and method.** Azahar, LTO build (`tools/port3ds/build.sh --no-cia`, build 940 `27035641` = `ablate` merged with `port3ds`, measurement switches split), Debug mode on, mono, fast boot, `gxthread=0`.
Config N = `gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1` plus `gxthreadstats=60` only (no `mapcost`, `gametime`, `c3dcensus`, `fogcount`, `gxown`). `gx_perf_ab.py --repeat 2` (minimum kept), `--from 841 --to 960` (windows ending 842-961), core-0 `busy`, ms per frame.
Delta = busy(N) - busy(N + ablation) = upper bound of what the block costs (it includes whatever the skipped block makes the rest of the frame do or not do). Ablation names and callback addresses as in the section below; addresses of this build: mapDispMapGrp 195864, mapDispMapObj 1957cc, npcDisp 1b6308, shadowDisp 1a0384.
Baseline busy N: gor_01 32.4, pik_00 32.2, battle 13.2 ms (build #904 census: 33.1 / 33.6 / 15.3). The 46.2 / 51.0 / 21.4 of the first run were the cost of the Debug timers, not of the merges (see the contaminated section).
Game state: callback ablations change the picture only (batch counts stay 243 / 358 / 130 except `map`); logic ablations change game state. In battle `npc` and `battle` crash and `evtmgr` is not a valid bound (see below); not run.

| Block | gor_01 busy B | delta | pik_00 busy B | delta | battle busy B | delta | census est. gor_01 |
|---|---|---|---|---|---|---|---|
| baseline N | 32.4 | - | 32.2 | - | 13.2 | - | - |
| all draw callbacks (`cball`) | 6.4 | 26.0 | 8.1 | 24.1 | 2.2 | 11.0 | 26.3 |
| map (`mapDispMapObj` + `mapDispMapGrp`) | 23.0 | 9.4 | 18.2 | 14.0 | 8.1 | 5.1 | 9.00 |
| npc (`npcDisp`) | 24.3 | 8.1 | 30.4 | 1.8 | 13.2 | 0.0 | 8.94 |
| shadows (`shadowDisp`) | 28.1 | 4.3 | 30.3 | 1.9 | 12.2 | 1.0 | 4.12 |
| logic: `partyMain` + `marioMove` | 29.5 | 2.9 | 28.4 | 3.8 | - | - | in "game logic" |
| logic: `npcMain` (slot `npc`) | 21.0 | 11.4 | 29.5 | 2.7 | - | - | - |

Reading: the census estimates (item 5.3) hold within 0.5 ms for map, npc and shadows in gor_01, and the callbacks sum to the `cball` bound. The map bound in pik_00 (14.0) is the largest single owner there. In battle the map callbacks cost 5.1 of 13.2 ms. Logic blocks are 2.9 to 3.8 ms for party + Mario move; `npcMain` is 11.4 ms in gor_01 (the NPC pose and animation work run by the logic slot, partly cache warm-up for `npcDisp`).

**Contaminated first measurement** (kept for the record, replaced by the table above). The first run (build 921 `36e2f4a6`) used `gxthreadstats=60`, which at that time also switched on the `mapcost` lap timers, the `gametime` marks, `GT2` scopes and ray census, the fog counter and the `c3dcensus` line. Baseline busy was 46.2 / 51.0 / 21.4 ms (gor_01 / pik_00 / battle), map delta 23.5 ms (census 9.0), npc 8.2, shadows 4.4, `cball` 39.9, `partyMain`+`marioMove` 2.5, `npcMain` 11.2. All map numbers and all busy values from about build #904 on that carry the timers. The sections below are that run, unchanged.

## LTO ablation bounds, first (contaminated) run and the ablate switch (branch `ablate`, 2026-12-01)

Question: true upper bounds, in the LTO build, of what each draw owner and the game logic cost core 0. Data only; no optimisation.

**Build and method.** Azahar, LTO build (`tools/port3ds/build.sh --no-cia`, build 921 `36e2f4a6`, `ttyd.3dsx`), Debug mode on (the build is not `TTYD_RETAIL`), mono, fast boot, `gxthread=0`.
Config N = `gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1`; no `gxown`, no census hook is on in any timed run. `gx_perf_ab.py --repeat 2` (minimum kept), windows ending in frames 842-961, core-0 `busy`, ms per frame.
Delta = busy(N) - busy(N + ablation) = upper bound of what the block costs (it also includes everything the skipped block makes the rest of the frame do or not do).

**The old `gxownskip` could not be used.** It needs `gxown=N`, which turns on the census hooks in every setter (busy 143.9 ms in gor_01 with it, against 46.2 clean), so an ablation through it measures the census, not the build. New Debug-mode switch instead (`port3ds/game/ablate.c`, `port3ds/include/port3ds/gamepar.h`):
`ablate=a,b,c` (comma list, no spaces). Names: `cball` (every dispDraw callback; the per-entry GX state set-up stays), `cb:<hex>` (one dispDraw callback by ELF address; the census `[GXOWN]` rows give the addresses of a build), a `marioStMain` slot name of `gametime.c` (`npc`, `mario`, `battle`, `anim`, `evtmgr`, ...), a second-level name (`partyMain`, `marioMove`, `dispDraw`, ...). Off (and always in Debug mode off): one load and branch per site. It is a measurement tool under the Debug-mode master switch, so the switch lifecycle exception for debug tools applies (`docs/PORT_3DS_SWITCHES.md`).
Callback addresses of this build: npcDisp 1b6778, mapDispMapGrp 1939a4, mapDispMapObj 19390c, shadowDisp 19e4c4, statusWinDisp 362750, marioDisp 2ba844, mobjDisp 1bb2ac, party 346f84, iconDisp 189018, bgDisp 1765b8, envDisp 1d4cf0, envDisp2 1d6ffc, imgCapture 1c21a0; battle: btlUnitPartsDisp 1127e8, battle UI 131df8 14e404 14ef48 14ed18 154580 157ae8, stage and other 13d934 13dac8 137a3c 137e84.

**Game state.** Skipping a draw callback changes the picture only, but not strictly "only the picture": the skipped callback does not run its own game-side work (for example `npcDisp`'s pose and animation evaluation, `animprejob` state), so draw-side caches stay cold; the batch counts in the runs below stay equal to the baseline (243 / 358 / 130 batches) for every callback ablation except `map`. Skipping a logic block (`ablate=<slot>`) changes game state by definition. `evtmgr` (and anything built on it) is not a valid bound: with it skipped the scenes re-queue scripts and busy doubles (88.8 / 82.6 ms; batches 584 / 574); discarded. In battle `battle` and `npc` crash the game (unmapped reads, 1,020 and 744 fault lines): no number.

**Baseline is far above the doc's number.** Busy of config N on this HEAD: gor_01 46.2, pik_00 51.0, battle 21.4 ms, against 33.1 / 33.6 / 15.3 ms in "Core 0 census after nmap" (build #904). The dev build (`--dev`, no LTO) on this HEAD gives gor_01 48.8 ms, so LTO saves only 5 % here and the gap to #904 is not LTO. Cause not investigated; the merges since #904 are `vstride`, `vramtable`, `gametime`, `mapcost`, `npcset`, `npcmemo` (the first two change the draw path; both default off or an identity change, but this is where to look). The "map" row below is where most of the excess sits.

### gor_01 (story=30), busy N = 46.2 ms

| Owner / block | busy A | busy B | delta ms (upper bound) | census est. clean (item 5.3) |
|---|---|---|---|---|
| all draw callbacks (`cball`) | 46.2 | 6.3 | 39.9 | callbacks 26.3 (sum of the rows) |
| `dispDraw` entirely (callbacks + per-entry set-up) | 46.2 | 5.9 | 40.3 | - |
| map (`mapDispMapObj`, `mapDispMapGrp`) | 46.2 | 22.7 | 23.5 | 9.00 |
| npc (`npcDisp`) | 46.2 | 38.0 | 8.2 | 8.94 |
| shadows | 46.2 | 41.8 | 4.4 | 4.12 |
| window (`statusWinDisp`) | 46.2 | 45.2 | 1.0 | 1.23 |
| mario | 46.2 | 45.4 | 0.8 | 1.09 |
| mobj | 46.2 | 45.4 | 0.8 | 0.88 |
| party | 46.2 | 45.5 | 0.7 | 0.85 |
| icons | 46.2 | 46.0 | 0.2 | 0.10 |
| fades/bg/env | 46.2 | 46.1 | 0.1 | 0.04 |
| logic: `partyMain` + `marioMove` | 46.2 | 43.7 | 2.5 | in "game logic" |
| logic: `marioMain` slot (includes the two above) | 46.2 | 41.9 | 4.3 | - |
| logic: `npcMain` | 46.2 | 35.0 | 11.2 | - |
| logic: `mobjMain` | 46.2 | 45.0 | 1.2 | - |
| logic: `animMain` | 46.2 | 46.3 | -0.1 | - |
| everything left with all draw callbacks off (logic + glue + per-frame set-up) | - | 6.3 | - | game logic census 6.3, census "glue" 6.8 |

Owner deltas sum to 39.7 ms against 39.9 for `cball`: the owners are additive and there is no hidden shared cost between them.

### pik_00 (story=30), busy N = 51.0 ms

| Owner / block | busy A | busy B | delta ms (upper bound) | census est. clean |
|---|---|---|---|---|
| all draw callbacks (`cball`) | 51.0 | 7.7 | 43.3 | - |
| `dispDraw` entirely | 51.0 | 7.2 | 43.8 | - |
| map | 51.0 | 17.7 | 33.3 | 13.73 |
| npc | 51.0 | 49.0 | 2.0 | 2.11 |
| shadows | 51.0 | 49.1 | 1.9 | 2.01 |
| window | 51.0 | 49.8 | 1.2 | 1.25 |
| mario | 51.0 | 49.9 | 1.1 | 1.07 |
| mobj | 51.0 | 48.0 | 3.0 | 3.05 |
| party | 51.0 | 50.1 | 0.9 | 0.85 |
| icons | 51.0 | 50.8 | 0.2 | 0.05 |
| fades/bg/env | 51.0 | 50.9 | 0.1 | 0.05 |
| logic: `partyMain` + `marioMove` | 51.0 | 47.5 | 3.5 | - |
| logic: `marioMain` slot | 51.0 | 46.0 | 5.0 | - |
| logic: `npcMain` | 51.0 | 48.3 | 2.7 | - |
| logic: `mobjMain` | 51.0 | 47.4 | 3.6 | - |
| logic: `animMain` | 51.0 | 51.0 | 0.0 | - |
| left with all draw callbacks off | - | 7.7 | - | game logic census 8.1, census "glue" 9.4 |

Owner deltas sum to 43.7 ms against 43.3 for `cball`.

### Battle (gon_02, battle=1, btlauto=perfect), busy N = 21.4 ms

| Owner / block | busy A | busy B | delta ms (upper bound) | census est. clean |
|---|---|---|---|---|
| all draw callbacks (`cball`) | 21.4 | 2.4 | 19.0 | callbacks 6.9 (sum of the rows) |
| `dispDraw` entirely | 21.4 | 2.3 | 19.1 | - |
| map | 21.4 | 8.2 | 13.2 | 2.59 |
| battle units (`btlUnitPartsDisp`) | 21.4 | 18.0 | 3.4 | 1.90 |
| window | 21.4 | 20.3 | 1.1 | 0.66 |
| shadows | 21.4 | 20.6 | 0.8 | 0.49 |
| battle UI (6 callbacks) | 21.4 | 20.5 | 0.9 | 0.35 |
| stage and other (4 callbacks) | 21.4 | 21.4 | 0.0 | 0.89 |
| fades/bg/env | 21.4 | 21.4 | 0.0 | 0.02 |
| logic: `partyMain` + `marioMove`, `marioMain` slot | 21.4 | 21.5 | -0.1 | - |
| logic: `battleMain`, `npcMain` | crash | crash | no number | - |
| left with all draw callbacks off | - | 2.4 | - | game logic census 1.8, census "glue" 8.4 |

Owner deltas sum to 19.4 ms against 19.0 for `cball`. The battle window is frames 842-961 (the census used 901-1021; fight state differs a little).

### Reading

1. **The census estimate holds for every owner except the map**: npc, shadows, window, mario, mobj, party, icons agree within about 1 ms (and within 15 % where the owner is above 1 ms) in gor_01 and pik_00. Battle owners are 1.2-1.8x the estimate (units 3.4 against 1.9, UI 0.9 against 0.35); the stage rows are 0.
2. **The map costs 23.5 / 33.3 / 13.2 ms (gor_01 / pik_00 / battle), 2.6 / 2.4 / 5.1 times the census estimate.** This is the large result: it is 51 / 65 / 62 % of busy on this HEAD. It matches the excess of the baseline over build #904 (13 / 17 / 6 ms), so either the map path regressed since #904 or the census under-counted it; the next step is to run the `mapcost` timers on this HEAD, and to build #904 against HEAD with the same harness.
3. **Draw is 86 / 85 / 89 % of busy (39.9 / 43.3 / 19.0 ms of 46.2 / 51.0 / 21.4); what remains with every callback off is 6.3 / 7.7 / 2.4 ms**: that is the upper bound of game logic plus glue (per-frame set-up, `dispSort`, per-entry blend set-up, frame end), 14 / 15 / 11 % of busy. It agrees with the game logic census (6.3 / 8.1 / 1.8). The census "glue and logic" rows (6.8 / 9.4 / 8.4) were too large in battle, as item 5.4 found.
4. **Logic blocks are small except `npcMain` in gor_01 (11.2 ms; 2.7 in pik_00)**. In gor_01 that is more than all of the "remainder" above, so skipping `npcMain` also removes work the draw callbacks do (npcs that are not updated stop animating, so `npcDisp` is cheaper); read it as a bound on npc update plus its draw side effects, not as logic alone. `partyMain` + `marioMove` are 2.5 / 3.5 ms. `mobjMain` 1.2 / 3.6. `animMain` 0.
5. **Not measured**: effects (none on screen in these scenes), fades and window transitions, stereo; `cb:` rows of single owners inside a callback (for example the share of `mapSetMaterial*` inside `npcDisp`). One scene run per cell with two runs; the two runs of one cell differed by less than 0.2 ms where both were visible (gor_01 baseline 46.3 and 46.2). Raw lines: `build/azahar-ab-a/game_log.txt` of each run (overwritten); the numbers are copied above.


## Measurement switches split from gxthreadstats (2026-12-01)

The expensive Debug timers added since build #904 were all keyed on `gxthreadstats=N`, so every perf number taken with it carried their cost
(about 1.4 us per `mapcost` lap, tick pairs in marioStMain/mario/party/hitdrv, ray census). Each now has its own switch, default off, independent of
`gxthreadstats`: `mapcost=1`, `gametime=1` (`gametime2=1` stays), `c3dcensus=1` (the log line; the counters are plain increments on the render
thread), `fogcount=1`. `gxthreadstats=N` alone keeps only the cheap per-frame lines. A perf A/B uses `gxthreadstats=60` only; a census run adds the
switch it reads. Numbers in the sections above that were taken with `gxthreadstats` and a timer line carry the timer cost; the sections that give
busy/frame since the merges of `gametime` and `mapcost` are contaminated (see "LTO ablation bounds").

Clean busy of config N after the split (build 940 `27035641`, LTO, `gxthreadstats=60` only, `--repeat 2`): gor_01 32.4, pik_00 32.2, battle 13.2 ms; no bisect was needed, the cost was the timers.

## Azahar LTO, best config (clean, 2026-12-01)

Question: busy, work, wait gpu, gpu and frame of the switch configs, in the clean LTO build, on four scenes. Azahar is a ratio only; the console decides.

**Build and method.** Branch `bestcfg` (`port3ds` merged, `62d0b972`), LTO build 942 (`tools/port3ds/build.sh --no-cia`), Debug mode on, mono, `gxthreadstats=60` only (no timer switches), `gxthread=0`. Driver: `build/bestcfg/sweep.py` (not committed), 2 runs per cell, run with the lowest busy kept, windows ending 842-961 (frames 841-960). Scenes: `gor_01`, `pik_00` (story=30, standing), `battle` (`gon_02 battle=1 btlauto=perfect`), `walk` (`gor_01`, padscript `wait*790` then `cr*50,cl*50` four times, so Mario walks in the window).
N = `gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1`; K = `gxone=1 gxchunk=1`; B = N + `nmapfast=1 npcmemo=1 hitfast=1 gxsubmit=1`. All ms per frame (core-0 busy, work, wait for GPU, GPU, whole frame period).

### gor_01

| Config | busy | work | wait gpu | gpu | frame |
|---|---|---|---|---|---|
| D | 35.1 | 34.5 | 0.5 | 0.5 | 49.9 |
| K | 39.2 | 38.7 | 0.5 | 0.8 | 50.2 |
| N | 32.3 | 31.9 | 0.5 | 0.9 | 35.1 |
| N+nmapfast | 31.2 | 30.7 | 0.5 | 0.8 | 33.7 |
| N+hitfast | 31.3 | 30.8 | 0.6 | 0.8 | 33.9 |
| N+npcmemo | 32.6 | 32.0 | 0.6 | 0.9 | 37.3 |
| N+gxsubmit | 32.8 | 32.0 | 0.8 | 0.8 | 41.9 |
| B | 30.5 | 29.7 | 0.8 | 0.8 | 34.3 |
| B+gpuclean | 30.4 | 29.8 | 0.6 | 0.8 | 33.9 |
| B+pacing | 30.5 | 29.7 | 0.9 | 0.8 | 33.6 |
| B+vramtable | 30.6 | 29.8 | 0.8 | 0.8 | 34.1 |

### pik_00

| Config | busy | work | wait gpu | gpu | frame |
|---|---|---|---|---|---|
| D | 42.7 | 42.2 | 0.6 | 0.6 | 50.2 |
| K | 47.0 | 46.4 | 0.6 | 0.8 | 50.2 |
| N | 32.3 | 31.7 | 0.6 | 0.9 | 35.0 |
| N+nmapfast | 31.0 | 30.5 | 0.5 | 0.9 | 33.4 |
| N+hitfast | 32.3 | 31.7 | 0.5 | 0.8 | 34.8 |
| N+npcmemo | 32.4 | 31.8 | 0.6 | 0.9 | 34.4 |
| N+gxsubmit | 32.5 | 31.6 | 0.8 | 0.8 | 36.0 |
| B | 31.4 | 30.6 | 0.8 | 0.8 | 34.3 |
| B+gpuclean | 31.1 | 30.6 | 0.5 | 0.8 | 33.4 |
| B+pacing | 31.3 | 30.5 | 0.8 | 0.8 | 33.6 |
| B+vramtable | 31.3 | 30.5 | 0.8 | 0.8 | 33.6 |

### battle (gon_02)

| Config | busy | work | wait gpu | gpu | frame |
|---|---|---|---|---|---|
| D | 15.2 | 14.7 | 0.5 | 0.6 | 21.6 |
| K | 17.6 | 17.1 | 0.5 | 0.9 | 27.5 |
| N | 13.2 | 12.7 | 0.5 | 0.8 | 17.3 |
| N+nmapfast | 12.7 | 12.1 | 0.6 | 0.8 | 17.4 |
| N+hitfast | 13.1 | 12.7 | 0.4 | 0.7 | 17.3 |
| N+npcmemo | 13.2 | 12.8 | 0.4 | 0.8 | 17.4 |
| N+gxsubmit | 13.4 | 12.7 | 0.8 | 0.7 | 17.6 |
| B | 13.0 | 12.2 | 0.8 | 0.7 | 17.3 |
| B+gpuclean | 12.8 | 12.1 | 0.6 | 0.7 | 17.4 |
| B+pacing | 13.0 | 12.3 | 0.7 | 0.8 | 17.3 |
| B+vramtable | 13.0 | 12.2 | 0.7 | 0.8 | 17.3 |

### walking gor_01

| Config | busy | work | wait gpu | gpu | frame |
|---|---|---|---|---|---|
| D | 39.5 | 38.9 | 0.6 | 0.7 | 50.2 |
| K | 43.7 | 43.1 | 0.5 | 1.0 | 52.8 |
| N | 34.5 | 33.9 | 0.5 | 0.9 | 46.2 |
| N+nmapfast | 33.3 | 32.7 | 0.6 | 1.0 | 40.4 |
| N+hitfast | 33.5 | 32.9 | 0.5 | 0.9 | 41.4 |
| N+npcmemo | 34.6 | 34.1 | 0.5 | 0.9 | 46.6 |
| N+gxsubmit | 34.7 | 33.9 | 0.8 | 0.8 | 47.9 |
| B | 32.6 | 31.8 | 0.8 | 0.8 | 39.0 |
| B+gpuclean | 32.4 | 31.8 | 0.6 | 0.8 | 38.4 |
| B+pacing | 32.6 | 31.9 | 0.7 | 0.9 | 38.3 |
| B+vramtable | 32.6 | 31.8 | 0.7 | 0.9 | 38.7 |

### Reading

Noise is about 0.3 ms busy. The `frame` column is the Azahar frame period (capped near 50 ms in the unlimited scenes); it is noisy and does not decide anything.
- K to N (the rest of the N set): 6.9 (gor_01), 14.7 (pik_00), 4.4 (battle), 9.2 (walk) ms busy, the large step; K alone is slower than D. D to N is 2.8 (gor_01), 10.4 (pik_00), 2.0 (battle), 5.0 (walk) ms.
- `nmapfast`: gain beyond noise everywhere: gor_01 -1.1, pik_00 -1.3, battle -0.5, walk -1.2 ms.
- `hitfast`: gor_01 -1.0 and walk -1.0 ms (the active-list walk scenes); pik_00 0.0 and battle -0.1 (Azahar does not model the box cost; the console decides).
- `npcmemo`: no gain on its own (+0.3, +0.1, 0.0, +0.1); it works only in B, where it is hidden in the noise.
- `gxsubmit`: no busy gain (+0.5, +0.2, +0.2, +0.2); wait gpu rises 0.2 to 0.3 ms. No gain in Azahar.
- B against N: gor_01 -1.8, pik_00 -0.9, battle -0.2, walk -1.9 ms. The sum of single gains (nmapfast + hitfast) is about the gain of B, so `npcmemo` and `gxsubmit` add nothing measurable.
- `gpuclean`, `pacing`, `vramtable` on B: all within 0.3 ms of B on busy (battle `gpuclean` -0.2, pik_00 `gpuclean` -0.3); no gain. Their effect is on GPU/pacing paths that Azahar does not model.
- Core-0 busy of B: 30.5 / 31.4 / 13.0 / 32.6 ms (gor_01 / pik_00 / battle / walk). Core 0 is still far from 16.7 ms in the map scenes; this table does not change the ranking of the remaining work in the sections above.

### Checks

- determ_ab (build 942, shots 780-785): D against B and N against B, gor_01 and pik_00: 6 of 6 identical in all four runs (D against B shown with 36k and 22k colours, not blank shots).
- GameCube build (`configure.py --version G8ME01`, `ninja`): 100 %.

## nmap coverage (branch `nmapcov`, 2026-12-01)

Question: can the `format` and `dyn` parts (GX path under nmap) go native? Azahar, config N = `gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1`.

**Upper bound (LTO, `ablate=nmapgx`, `gx_perf_ab --repeat 2`, `gxthreadstats=60` only, window 121-241 after the warp, core-0 busy).** gor_01 32.6 -> 30.8 ms (1.8 ms); pik_00 33.1 -> 29.0 ms (4.1 ms). Both are above 0.5 ms. `ablate=nmapfmt` / `nmapdyn` / `nmapgx` skip the `format` / `dyn` fallback parts (Debug mode, measurement only; picture changes).

**What `format` is.** Not a vertex format. `nmapBakeMesh` refused a mesh with more than 64 packed display lists (stack arrays; the part stayed on the GX path). Measured: gor_01 24 objects (65-242 lists), pik_00 35 objects (65-298 lists); all are ver1.02 display-list parts. The pre-1.02 immediate-vertex case (map file below 1.02) occurs in neither scene. gxbatch takes up to 1024 members, so `nmapcov=1` raises the limit to 1024 (arrays from the arena).

**Result of `nmapcov=1`.** `nmap=2` verify (480 frames): gor_01 state checks 14700 differ 0, class checks differ 0; pik_00 19134 / differ 0, class differ 0. Batch checks show differ 2 (gor_01) and 36 (pik_00); the same count without `nmapcov` is 3 to 17 in gor_01 (a cache re-form, not a state difference; it was there before). determ N vs N+nmapcov=1 (dev build, shots 185-190): gor_01 6/6, pik_00 6/6 identical. LTO busy (N vs N+nmapcov=1): gor_01 32.5 -> 31.2 ms (-1.3), pik_00 33.2 -> 33.0 ms (-0.2; the `dyn` parts are the larger share there). GameCube build 100 %.

**What `dyn` is in pik_00 (branch `nmapdyn`, 2026-12-02; the text above this line in the old version was wrong).** The 23 parts are the train's groups `pika_*`. `pik_00`'s script (`hom_10_evt_resha_sub`) installs `resha_tev` (`envAddTev(7)`) and, per group, sets `MAPOBJ_TEV_CALLBACK(1)` and clears `MAPOBJ_FLAG_DISPLAY_LIST`. nmap built the parts on the first draw, while the objects still had display lists (`p->reason` NONE, `lit` 0); the script cleared the flag later. The GX fallback uses the object's flags of that frame (not a display list: `mapSetMaterial` with the callback), native used the stale display-list state (no callback stage), hence the missing shine. `nmap=2` could not see it: its GX reference also used `p->lit`. Log line from the dev build: `flags 11000002 dl_now 0 lit 0 reason 0` for every part. What the callback reads per frame: `envAddTev` type 7 loads texture matrix 3 from `view * object matrix` (`camGetCurPtr()->view`, `info->mtx`; coordinates from the normal, `GX_TG_NRM`); the texture (`env.tpl` 5), stages and generator are constant. (`retraceCount` is read by types 1 and 2 only.)

**Result of `nmapcov=2`.** Switch value 2 of `nmapcov` (default 0): (1) an object whose flags `DISPLAY_LIST` or `TEV_CALLBACK` changed after its build is built again (`NmObj.sig`, at most 3 times); (2) a non-display-list object whose only per-frame flag is a TEV callback gets lit parts baked with the callback (`mapSetMaterialTev` records the callback's inputs in `nmCbCap`), and each frame `nmapReplayCallback` calls the callback again after the baked material state, so its texture matrices are current. Everything else about the callback is constant. **Upper bound** (LTO, `ablate=nmapdyn`, `--repeat 2`, window 121-241): pik_00 busy 33.0 -> 31.7 ms (1.3 ms; the mesh draw stays, so the real gain is smaller). **Measured** (LTO, N vs N+nmapcov=2, `--repeat 2`): pik_00 33.1 -> 31.1 ms (-2.0, of which about 0.2 is `nmapcov=1`'s long meshes), gor_01 32.8 -> 31.7 (-1.1, long meshes). Counters (nmap=1): pik_00 `dyn` 1380 -> 0 and `format` 1320 -> 0 per 60 frames, all native. **Gates** (dev build, Azahar): `nmap=2 nmapcov=2` state checks differ 0 and class checks differ 0 in pik_00 (43048 per window) and gor_01 (30960); determ N vs N+nmapcov=2: pik_00 6/6 (shots 185-190) and 4/4 (400-550), gor_01 6/6; B+`gxsplit=1` vs +`nmapcov=2` pik_00 6/6. GameCube build `30 files OK`. The switch is temporary (`docs/PORT_3DS_SWITCHES.md`). Open: the rebuild rule also changes other objects whose display-list flag a script clears after the build (the airport panels under `evt_ride_airport`, flush); under `nmapcov=2` they follow the flags of the frame instead of the stale state.

## Core 0 census, SP + texture fixes (2026-12-02)

Branch `c0census` from `port3ds` 497f3a44. Data only; no code change. Question: what does core 0 spend in SP (gor_01), how much of it is
GX-level emulation (events into the `gxsplit` ring), how much is native (`nmap`, `nanim`, `nspr`) and how much is game logic, and what is the
PICA-shaped fix of each large item.

### How it was measured, and what the numbers mean

- Azahar, dev build (`tools/port3ds/build.sh --dev`, no LTO, build #1085), mono, direct boot `map=gor_01 story=30 seed=1`, windows of 60 frames
  ending 181-301 (steady from 181; the warp is at game frame 57). Three runs, one per config, one scene.
  - SP+tex = `gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1 nmapfast=1 npcmemo=1 hitfast=1 gxsubmit=1 gxsplit=1 tex16=1 vramtable=1`.
  - Run 1: SP+tex `gametime=1 gxthreadstats=60` (subsystem timers and per-callback timers). Log `build/c0-sp1/game_log.txt`.
  - Run 2: SP+tex `gxown=60 gxownmode=1 gxthreadstats=60` (GX event counts per owner). Log `build/c0-sp2/`.
  - Run 3: D+tex (`tex16=1 vramtable=1`, no native path, no `gxsplit`) `gametime=1`. Log `build/c0-d1/`.
- `gametime=1` costs about 1.6 ms (SP: busy 28.8 ms with the timers, 27.2 ms in the `gxthread` line of the same run). The tables below use the timer values
  (they add up to the timed busy). `gametime2` was not run.
- **The `gxown` census is not usable for ms under `gxsplit`**: it raised core-0 busy from 27.2 to 68.6 ms (x2.5) and put the map at 25 ms. Use
  it only for event counts. The counts are API-level events (one per GX setter, list call or primitive of the game), not ring events. The ring
  carried 1,727 events and 453 KB per frame in the same scene (746 state events, 197 immediate, the rest call events) after `gxfifo` folded the
  setters.
- `tools/port3ds/gxown_report.py` has no execute bit in this tree: run it with `python3`. `[GAMETIME] cb` lines hold `cam<<24 | mode<<28 | address`; a small script resolved them with addr2line
  (`marioGetScale` is `marioDisp`, `partyCountActive` is `partyDisp`: nearest symbols of the draw callbacks).
- **Azahar against console.** Console 2026-12-02 gor_01, `vsync=0`: D core 0 44-45 ms, SP core 0 33.5 ms. Azahar dev build here: D 40.7 ms, SP 27.2 ms.
  So the console is x1.10 (D) and x1.23 (SP) of this Azahar dev build; against the Azahar LTO build (SP gor_01 busy 20.3-23.3 in the CORESPLIT
  results) the console is x1.5. Rule used below: console ms = dev-Azahar ms x 1.2 for SP items (x1.1 for D items); LTO-Azahar ms = dev ms / 1.26 (the callback sum 20.6 ms here against
  16.3 ms in S7). SP is above the D ratio because the ring writes and the core-2 hand-off cost more on hardware than Azahar models; this is a
  guess from two numbers, not a measurement per item. GPU time is not in this section: the console GPU (26 ms D, about 38 ms SP after the texture
  fixes) is above 33 ms and sets the frame rate until it falls, whatever core 0 does.

### Core 0 per frame, gor_01 (Azahar dev, ms)

| Part | D+tex | SP+tex | Notes |
|---|---|---|---|
| busy (with the timers) | 40.70 | 28.82 | `gxthread` line, clean: D 40.76, SP 27.23 |
| game logic (marked subsystems outside `camDraw`) | 6.6 | 5.4 | `marioMain` 3.68 / 2.37, `mapDisp` 1.09 / 1.05, `evtmgr` 0.47 / 0.43, `npc` 0.45 / 0.36, `mobj` 0.27, `map` 0.27, `psnd` 0.15 / 0.10, `hit` 0.06, `cam` 0.10 / 0.09, the rest under 0.05 each |
| main.c between the calls ("other") | 0.85 | 1.71 | SP: the frame-end `GXDrawDone` fence waits 1.64 ms for the gxback thread (`fences per frame: drawdone 1.00 1642`) |
| `camDraw` (all drawing) | 33.2 | 21.7 | `dispDraw` 32.6 / 21.3 (13 callback entries), `dispSort` 0.19, `sysDummyDraw` 0.1 |
| of which draw callbacks (sum of the per-callback timers) | 31.2 | 20.6 | the rest of `dispDraw` is per-entry blend set-up: 0.7 ms in SP |

Native path against GX-level path inside the 28.8 ms of SP (estimated split, see the notes in the tables below): game logic 5.4 ms (19 %), frame-end
fence and glue 1.7 ms (6 %), native draws about 4.1 ms (14 %: `nmap` about 3.4, `nanim` about 0.7, `nspr` under 0.1), GX-level draw (the game's
setters, matrices, list calls and fan loops, through `gxfifo` into the ring) about 17.6 ms (61 %). "GX-level" here includes the game's own per-draw
material and matrix code that runs before each GX call: the CORESPLIT S12 timers put that at about 45 us per paper-pose draw, more than the
setters themselves.

### Callbacks by owner (per frame; ms are Azahar dev, SP and D; counts from the `gxown` run, SP)

| Owner (callback) | SP ms | D ms | Path in SP | API events/frame (SP) | Notes |
|---|---|---|---|---|---|
| shadows (`shadowDisp`, cam 4 mode 9, plus cam 2 mode 5) | 6.60 | 4.42 | GX-level; no native path; list calls copy vertex arrays into the ring | 753 (614 setters, 139 list calls) | 8 shadows, 3 passes each; 162 vertex events and 437 KB of the 453 KB ring per frame before `gxmacro` (S11) |
| characters: npc (`npcDisp`, 13 calls) | 5.75 | 8.67 | `nanim` takes 46 draws (vertices only); 181 paper-pose draws go through GX fan loops; all material and matrix setters GX-level | 927 (841 setters, 86 primitives) | `npcmemo` skips 195 of 212 TEV, 199 of 212 channel setups per frame |
| map (`mapDispMapGrp` 22 calls 3.24, `mapDispMapObj` 87 calls 2.08 + 17 calls 0.30 + 5 calls 0.09) | 5.71 | 12.77 | `nmap` native 229 parts per frame; GX fallback 38 parts (`format` 16, `kind` 22) | 3,544 (2,084 setters, 1,459 list calls) | the 1,459 list calls are the 16 `format` parts (65-242 lists each); `nmapcov` is not in SP. Native/GX split of the 5.71 ms: estimated about 3.4 native (14.8 us a part), about 2.3 GX fallback (the `ablate=nmapgx` bound, 1.8 ms LTO x1.26) |
| characters: mario + party (`marioDisp` 0.72, `partyDisp` 0.54) | 1.26 | 2.61 | GX-level (`nanim` for non-paper shapes) | 191 | |
| characters: mobj (`mobjDisp`, two cameras) | 0.59 | 1.24 | GX-level | 277 | |
| window and HUD (`statusWinDisp`) | 0.52 | 1.00 | GX-level; `nspr` joins nothing (`longest 1`, 14 sprites in 14 draws) | 843 (24 primitives) | |
| icons (`iconDisp`) | 0.07 | 0.08 | GX-level | 91 | |
| everything else (bg, fades, env, capture) | 0.1 | 0.1 | GX-level | about 60 | |
| `dispDraw` per-entry blend set-up and `sysDummyDraw` (not in a callback) | 0.7 + 0.1 | - | GX-level | 1,304 setters | the "dispdrv" row of the census |

### Ranked top 10, core 0, SP+tex, gor_01 (Azahar dev ms; console about x1.2)

| # | Item | ms | % of 28.8 | Path | Share that is GX-level events |
|---|---|---|---|---|---|
| 1 | Shadows (`shadowDisp`) | 6.60 | 22.9 | GX fallback | 100 % (3 passes x 10 setters x 8 shadows, list calls with vertex copies into the ring); costs 2.2 ms MORE than D (4.42) because the ring copies the shadow vertex arrays |
| 2 | NPC and paper poses (`npcDisp`) | 5.75 | 20.0 | `nanim` 46 draws + GX fan loops 181 draws + GX material and matrix blocks | about 88 %; native about 0.7 ms (S12: nanim checks and conversion 1.0 of 11.9 inflated ms) |
| 3 | Map (`mapDispMapGrp`, `mapDispMapObj`) | 5.71 | 19.8 | `nmap` native 229 parts + GX 38 parts | about 40 % (2.3 ms) GX; 60 % (3.4 ms) native |
| 4 | Mario and partner logic (`marioMain`: `partyMain` 1.0, `marioMove` 0.79, `marioChkGnd` 0.32, `marioChkOverhead` 0.16, `hitCheckVecFilter` rays) | 2.37 | 8.2 | game logic (the `hitfast` rays already in) | 0 % |
| 5 | Frame end: main.c "other" (`GXDrawDone` fence 1.64 ms waiting for core 2) | 1.71 | 5.9 | fence on the GX words side | 100 % (it is the lag of the gxback thread, core 2 busy 22.3 ms) |
| 6 | Mario and partner draw (`marioDisp`, `partyDisp`) | 1.26 | 4.4 | GX-level + `nanim` | about 90 % |
| 7 | `mapDisp` (the game's, builds the draw entries) | 1.05 | 3.6 | game logic | 0 % |
| 8 | `dispDraw` per-entry blend set-up, `dispSort`, `sysDummyDraw` | 0.98 | 3.4 | GX-level setters (1,304 per frame) + sort | about 70 % |
| 9 | `mobjDisp` | 0.59 | 2.0 | GX-level | 100 % |
| 10 | `statusWinDisp` + `iconDisp` | 0.59 | 2.0 | GX-level (`nspr` no gain) | 100 % |
| - | next: `evtmgr` 0.43, `npc` logic 0.36, `mobj` logic 0.27, `map` logic 0.27 | | | game logic | |

Sums: items 1, 2, 6, 8, 9, 10 and the GX part of 3 are the GX-level emulation: about 17.6 ms (61 %). Game logic: items 4 and 7 plus the small
subsystems: 5.4 ms (19 %). Native draw: 4.1 ms (14 %). Item 5 is a core-2 effect on core 0.

### What the D to SP change did (the same timers)

Map 12.77 -> 5.71 (`nmap`), npc 8.67 -> 5.75 (`nanim`, `npcmemo`), `marioMain` 3.68 -> 2.37 (`hitfast`), mario + party draw 2.61 -> 1.26, mobj 1.24 -> 0.59, window 1.00 -> 0.52,
but **shadows 4.42 -> 6.60** (worse; the SP ring copies the vertex arrays of the shadow list calls) and the frame-end wait 0.85 -> 1.71 (core 2 is nearly
the critical path: gxback busy 22.3 ms against core 0 busy 27.2 ms). So the first SP cut that has a real size is the one that is already built and not in the SP string.

### PICA-shaped fix for each of the top five

| # | Fix | Est. ms saved (dev Azahar; console x1.2) | In `PORT_3DS_NATIVE_RENDER.md`? Status |
|---|---|---|---|
| 1 | **Shadows as prebuilt lists plus per-shadow rows.** Each of the 7 shadow shapes is baked once as three PICA command lists (the volume passes and their fixed state). Per shadow the game writes the matrix, two colours and a call. Interim form at the GX layer is `gxmacro=1` (built, S11): one call event per shadow, gxback replays the recorded draws. The native form drops the ring and replays the PICA lists at the driver (`cylinderShadowDraw`). | `gxmacro=1`: core 0 -5.0 ms (LTO, gor_01, S11; dev about -6.3), core 2 -2.1 ms; so 6.6 -> about 1 ms. Console about -6 ms if the ratio holds. | Step 4 "shadows" in the order, "no renderer built". `gxmacro` is the GX-layer stand-in (CORESPLIT S11), TEMPORARY, Azahar only, console pending. Native form not started. |
| 2 | **Paper and NPC poses: a material class per shape draw, and paper through `nanim`.** Key the whole material block (light set, texture frame, TEV, fog) per (pose, shape draw) and keep the PICA state block and the uniform rows; per frame only the matrix rows (view x model, one rows write) and the vertex gather. Give `nanim` the 173 paper shape draws per frame (fallback `paper`) with a static index list and a dynamic gather. Skin work stays on CPU once per pose (no weighted skinning in TTYD: `animPoseMain` output is read as is). | S12: the material block is 5.7 of 11.9 inflated ms, the matrix block 2.1, the fan loops 0.4; the one-event matrix block gave 0 (S12). Memos for light, texture key and TEV are about 1 ms each: 2.5-3 ms of 5.75 (console about -3.3). | `nanim` (step 3) built and on; the material block stays GX ("boundary lower than the table above"; "TEV memo: not built"); paper is a listed fallback; "setters: none planned". Memos are named in S12 as the only cuts left. **Not planned**: paper through `nanim`, the per-draw material class. |
| 3 | **Map: finish `nmap`, then replay prebuilt per-object lists.** (a) `nmapcov=2` removes the 38 GX fallback parts (the 16 `format` parts hold the 1,459 list calls; the `dyn` parts are pik_00's). (b) Stage 1b: per-part class ids handed to the back end without interning, clip rows without the uniform-block path, build at load, so a native part costs a key check, the clip rows and one chunk call (target about 6 us a part against 14.8 now). | (a) -1.3 ms LTO gor_01 (nmapcov section, older base), dev about -1.6 to -2.3 (bound `nmapgx` 1.8 LTO). (b) 229 parts x about 8 us = about -1.8. Together 3-4 ms of 5.7 (console about -4). S9 bound for prebuilt words: core 2 -1.6 to -2.6 ms, core 0 not the target. | `nmap` stages 1, 2 built and on. `nmapcov=1/2` built (switch, default 0, not in the SP string, console not run). Stage 1b "Not done from the plan (next)". S9 and S10 (prebuilt words, class-keyed skip) judged not safe to build. |
| 4 | **Mario and partner rays: a world-version counter and a frame-to-frame ray cache; then `partyMain` on another core.** Game logic, not a render item. | S7 estimate: about 1.0-1.5 ms of 2.37 (standing still it is more; walking less). Console about -1.5. | Not in the render plan. `PORT_3DS_GAMEPAR.md` (core 1/2 parallelism) and `hitfast` (built, in SP) cover the collision part; the ray cache needs a collision-world version that does not exist (S7). |
| 5 | **Shorten the core-2 tail so the frame-end fence is not waited on.** The fence is core 0 waiting for gxback. Every cut on core 2 (`gxmacro` -2.1, prebuilt words S9 -1.6 to -2.6 decode ms) shortens it; core 0 recovers up to 1.6 ms of the 1.7. | up to -1.2 (after item 1, core 2 busy 22.3 -> about 20; the fence is then close to 0). Console about -1.4. | CORESPLIT S9/S11. Not in `PORT_3DS_NATIVE_RENDER.md`. |

If items 1-5 land: SP 28.8 -> about 16 (dev Azahar), console about 19 ms. That is near 60 fps on core 0 only if the console's x1.2 holds; with the console GPU at
about 38 ms the frame rate is 30 fps at best, and the GPU is the blocker until it is below 33 ms (then 30 fps) and below 16.7 ms (then 60 fps).

### Limits

One run per config, one scene, dev build without LTO (LTO changes the shares: S7 shadow 2.2 ms, map 5.5, npc 5.2 ms), timers cost 1.6 ms, Azahar is not
the console. The native/GX split of the map (3.4/2.3) and of `npcDisp` (0.7/5.0) is derived from the ablation bounds and the S12 timers, not from a
per-draw timer. `gxmacro` and `nmapcov=2` were not run here (three-run limit; their numbers are from S11 and the nmapcov section, LTO). The `gxown`
event counts are API-level and do not equal ring events.

### Ranked work list (from this census)

1. `gxmacro=1`: add to the SP string for the console (built; about -6 ms core 0 on the console if S11 holds; then native shadow lists).
2. `nmapcov=2`: add to the SP string (built; 38 GX parts -> native; about -2 ms), then nmap stage 1b (class ids, clip rows at bake: about -2 ms).
3. NPC and paper poses: material class per shape draw and paper through `nanim` (new; about -3 ms).
4. After 1-3: re-measure the frame-end fence (core 2 tail); expect about -1.2 ms for free.
5. Mario and partner rays: world-version counter and ray cache (about -1.5 ms; game logic).
6. Under 1 ms each, later: mario/party/mobj draws (1.85 ms together) share the material-class cache of item 2; `dispDraw` per-entry blend state as prebuilt blocks (0.7 ms); `mapDisp` list build (1.05 ms, `mapdispjob` measures 0 on Azahar).

## Ablation check of the census (2026-12-02)

Branch `c0ablate`. Question: the census ranked shadows first (6.6 ms); the earlier dev ablation of `shvol` showed only 1.9 ms. Which numbers hold?

**Method.** Azahar, LTO build (`tools/port3ds/build.sh`, CIA, `--build build/3ds/game/ttyd.cia`), Debug mode, no timers (`gxthreadstats=60` only, the `gx_perf_ab.py` rule), direct boot `map=gor_01 story=30`.
Config = SP string `gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1 nmapfast=1 npcmemo=1 hitfast=1 gxsubmit=1 gxsplit=1` + `tex16=1 vramtable=1 seed=1`. One run per row, four 60-frame windows ending 121-301 frames after the warp,
averaged by the tool (not a median; the window values were not kept). Core-0 `busy`, ms per frame. Delta = busy(A) - busy(A + ablation), an upper bound.
New Debug-only keys (`port3ds/game/ablate.c`): `ablate=cb_shadow|cb_npc|cb_map|cb_mario|cb_party|cb_mobj|cb_win|cb_icon` leave the named dispDraw callback out by name (the same as `cb:<hex>`, but the key is stable across builds).
Existing keys used: `nmapgx` (map parts that fall back to GX are not drawn), `cball`, `eff`, `dispSort`. Only drawing is removed; game state advances as before except for the work inside the skipped callback (for example the NPC pose and animation evaluation that `npcDisp` runs).

| Item | Census ms (dev, SP) | Ablation busy | Delta ms (LTO, upper bound) | Ratio to census |
|---|---|---|---|---|
| A (no ablation) | 27.2 (clean) | 27.0 | - | - |
| shadows (`cb_shadow`, all of `shadowDisp`) | 6.60 | 17.8 | 9.2 | 1.4 |
| NPC (`cb_npc`, all of `npcDisp`) | 5.75 | 14.8 | 12.2 | 2.1 |
| map GX-fallback parts (`nmapgx`; 16 `format` parts + 22 `dyn` parts) | about 2.3 | 18.8 | 8.2 | 3.6 |
| 2D UI + mobj (`cb_win`, `cb_icon`, `cb_mobj`) | 0.52 + 0.07 + 0.59 = 1.18 | 22.2 | 4.8 | 4.1 |
| mapDisp all, Mario and party draw, effects, sort and blend set-up | 5.71 / 1.26 / - / 0.98 | not run (5-run budget) | - | - |

Other numbers of the run: frame 34.9 ms and core-2 decode (`dec`) 22.7 ms in A; with shadows out `dec` 15.8, NPC out 12.8, `nmapgx` out 17.3, UI + mobj out 19.7. Lists per frame fall 4,781 to 3,117 with `nmapgx` (the 1,664 list calls of the `format` parts).

**Reading.**
1. The deltas are NOT additive: 9.2 + 12.2 + 8.2 + 4.8 = 34.4 ms is more than the whole busy of 27.0 ms (game logic alone is about 5 ms). Every delta contains the same shared cost.
2. The dev census undercounts every item (ratio 1.4 to 4.1), and the old dev `shvol` ablation (1.9 ms) undercounts shadows, because it removed only the volume passes in a build where busy was 21.7 ms. What differs from the census:
   - Timers measure the time inside the callback on core 0. Under `gxsplit` core 0 also pays outside the callback: the writes of its events into the ring (`gxfifo` folding, 453 KB per frame in this scene), and waits for room in the ring (`full` waits, counted in `busy`; they are not the `wait` sleeps).
     Core 2 decodes 22.7 ms per frame in A, so the ring runs near full. Whatever the ablation removes from the ring also removes ring waits on core 0, in the callback and after it. This is the main reason for deltas above the census. It fits all four rows, but no `full` count was kept to prove it.
   - The ablation also removes part of the frame-end fence wait (`GXDrawDone`, 1.64 ms in the census "other" row): with less core-2 work the gxback thread finishes sooner.
   - The census numbers carry timer overhead (`gametime=1` adds about 1.6 ms) and divide `dispDraw` by callbacks; the per-entry blend set-up of a removed callback is not removed here (only the callback is skipped), so the delta does not include it.
   - Dev against LTO: the earlier dev ablation (A 21.7 ms of `camDraw`) and this LTO run (A 27.0 busy) are different builds and different load.
   - NPC: the delta includes `npcDisp`'s own pose and animation work, which the skipped callback no longer runs (cache warm-up for later frames shifts).
3. Core 0 is not a CPU-bound list of independent items: it is coupled to core 2 through the ring. The right measure of an item is therefore "ring bytes and events it puts into the ring" as much as "ms in the callback". Shadows write 437 of the 453 KB per frame before `gxmacro`, so 9.2 ms is plausible for them as a ring cost.

**Corrected ranked list (upper bounds, core 0 busy, SP gor_01, Azahar LTO, ms).**

| # | Item | Delta | Note |
|---|---|---|---|
| 1 | NPC drawing (`npcDisp`) | 12.2 | census 5.75; largest; includes pose work and 927 GX events per frame |
| 2 | Shadows (`shadowDisp`) | 9.2 | census 6.60; vertex arrays into the ring; `gxmacro` (S11) is the right fix |
| 3 | Map GX-fallback parts (`format` and `dyn`) | 8.2 | census 2.3; 1,664 list calls per frame; `nmapcov=2` (item 3 of the plan) is the right fix |
| 4 | 2D UI + mobj (`statusWinDisp`, `iconDisp`, `mobjDisp`) | 4.8 | census 1.18; `statusWinDisp` has 843 setter events per frame |
| 5 | Mario and party logic | about 2.4 | census only (dev ablation 2.9, 2.5 earlier); not re-measured |

Not measured (budget): mapDisp all (`cb_map`; the native `nmap` share is about 3.4 ms by the census), Mario and party draw (`cb_mario`, `cb_party`), effects (`eff`), sort (`dispSort`). Use the console configs below for the real numbers.

**Console.** `tools/port3ds/console_session/next_after_1202.json`, step `ABL` (11 configs, SP + tex16 + vramtable + `vsync=0`, gor_01, 2 windows each, about 17 min): `ABL0` (none), `ABLsh` (`cb_shadow`), `ABLnpc`, `ABLmapfb` (`nmapgx`), `ABLmap` (`cb_map`), `ABLmp` (`cb_mario,cb_party`), `ABLmobj`, `ABLui` (`cb_win,cb_icon`), `ABLeff` (`eff`), `ABLsort` (`dispSort`), `ABLall` (`cball`).
Decide the next feature only from the console deltas, and read them with the ring in mind: each delta is core-0 busy including ring waits.

## Ring by reference (2026-12-02)

Branch `ringref`. Switch `gxsplitref=1` (default 0; with `gxsplit=1`). Question: the ring carried 437 of 453 KB per frame as vertex arrays copied by value; can the arrays go by reference?

**Where the bytes come from** (`gxsplitstat=1`, SP + tex16 + vramtable, gor_01, Azahar LTO; new census lines `gxsplitstat verts caller ... list ...`): the vertex events are four display lists of the shadow volumes (`cylinder_dl_*`, 54 calls per frame each, 92 to 173 KB per frame per list, one `shadowDisp` call site). These lists are not in the display-list cache (they hold port opcodes or raw primitives, `nocache` 187 per frame), so every call decoded the primitives into `GxVertex` again (the lists index the game's static cylinder arrays) and the ring got a copy of each decoded array. Cache hits already go by reference (`w_hit`); they were not the source.

**What goes by reference.** A "vertex memo" in `gx_pipe.c` (`vmemo_draw`, `vmemo_raw`): the decoded `GxVertex` array of a list primitive, up to 1024 vertices, is kept in game-side heap memory (256 slots, 1.5 MB budget) and the ring event (`EV_VERTS` with flag `VREF_FLAG`) carries its pointer. A display-list cache entry's own full-record vertices replayed on the game side (`replay`) go the same way. Nothing else changes: spans of indexed immediate draws, skinned NPC vertices and every other per-frame scratch array are still copied. Core 0 also stops decoding the primitive on a hit.

**Safety, per source.**
- The kept array belongs to us, not to the game. It is written once, when it is made, and never after. The game's list bytes and arrays are never read by core 2.
- Validity on core 0, at each use: the primitive's place in the list, the vertex description, the vertex-format table entry, the current matrix indices (state words, with the `gx_vtx_version` shortcut the display-list cache uses), the array base and stride of each indexed attribute, a hash of the list bytes the decode consumed, and a hash of the array elements the vertices read (span from the lowest to the highest index read, up to 4 arrays, stride up to 32 bytes). Any difference decodes again and replaces the entry. Same inputs give the same vertices.
- Lifetime against core 2: replacing or freeing an entry calls `gx_split_fence(GXF_RELEASE)` first, so every event that points at the old array is decoded before it is freed (the display-list cache's `free_blob` does the same for its entries). The ring holds one frame, so a pointer never outlives the entry that is replaced.
- Not used while a GX macro is recorded (`gxmacro`: a template holds copies, not pointers) and not for a compact (`dlcblob`) entry (its vertices are in a scratch buffer).
- Debug `gxsplitref=2`: the event also carries a hash of the kept array that gxback compares when it reads it, and each hit is decoded again and compared field by field with the kept array. Mismatches show in the `gxsplit ref per frame` line (expected 0).

**Counters.** `gxthread   split` line, appended at the end: `fullus` (us per frame the game thread waited for ring room, spin and sleep) and `refkb` (KB per frame not copied). New line `gxsplit ref per frame: ring-full waits N (us), vertex events by reference N (KB not copied, mode), check mismatches`. (The tail of the long `gxsplit S6` line is cut by the log line limit, so the new fields are on their own line.) `tools/port3ds/gx_perf_ab.py` prints them as `ringKB full fullms refKB`.

**Numbers (Azahar LTO, gor_01, SP + tex16 + vramtable + seed=1).**

| Run | core 0 busy ms | core 2 dec ms | ring KB per frame | vertex events (KB) | ring-full waits |
|---|---|---|---|---|---|
| A (`gxsplitref` off) | 25.5 | 22.5 | 618 | 162-171 (437-462) | 0 |
| `gxsplitref=2` + `gxsplitstat=1` (Debug check mode) | 36.0 (hashing and decode checks) | 28.5 | 187 | 109 (4); 265-276 KB not copied | 0 |

The ring-full wait count is 0 per frame in A as well (the 512 KB ring did not fill in the measured windows; Azahar is not the console, so the earlier reading that core 0 waits for ring room is not confirmed here: the counter and the wait time are now in the log for the console run). The ring traffic falls from 618 to 187 KB per frame (shadow volumes 437 KB to 4 KB). The clean `gxsplitref=1` timing and the pixel identity run (`determ_ab.py`, gor_01, 6 shots) were NOT made: the Azahar run budget was used up (see the report). Console: step SPX, config `SPTQR` (`SPTQ` + `gxsplitref=1`) next to `SPTQ`.

### Ring by reference: clean A/B (2026-12-02, planner run)

Azahar LTO build 9c573671, gor_01, SP + `tex16=1 vramtable=1 seed=1`, windows ending 121..241 frames after the warp (`gx_perf_ab.py`):

| cfg | busy (core 0) | dec (core 2) | ring KB/frame | by reference KB |
|---|---|---|---|---|
| A | 25.1 | 22.0 | 539 | 0 |
| B `gxsplitref=1` | 20.5 | 20.1 | 187 | 182 |

Core 0 -4.6 ms (-18 %), core 2 -1.9 ms. `determ_ab.py` gor_01 shots 185-190: 6 of 6 identical. Console A/B: config `SPTQR` in `tools/port3ds/console_session/next_after_1202.json`.

## Paper poses native (2026-12-02)

Branch `npaper`. The `nobj paperwhy` line (appended to the `nobj` stats) counts `NOBJ_F_PAPER` by failing test. Azahar LTO, gor_01, SP + tex16 + vramtable + gxsplitref + seed=1:

| | paper fallbacks / frame | native draws / frame | busy (core 0) | dec (core 2) | ring KB |
|---|---|---|---|---|---|
| A (SP) | 158-173, all `pera` only (type 0, overlay 0, data 0) | 46 | 20.2 | 19.5 | 187 |
| B (`npaper=1`) | 0 | 219 | 20.0 | 17.7 | 186 |

`npaper=1` lets PERA poses draw natively: the flag only turns the modeling matrix, so the existing nanim draw is correct as it is. `determ_ab.py` gor_01 shots 185-190: 6 of 6 identical. `nanim=2` verify was not run (run budget of 5: census 1, determ 2, perf 2). Result: core 0 -0.2 ms (within noise), core 2 -1.8 ms, fence wait -1.0 ms. So the earlier guess was right that the NPC cost on core 0 is the game's per-draw code (setters, state diff, pose evaluation), not the fan loops; the native route removes the immediate events but not that code. The ring KB did not move (mesh tuples replace the immediate slots). Next: `npcref=1` (commit 6fd6fe89) on top, now that paper draws reach nanim, and a cut of the per-draw setter work. Console: `SPTQRP`.

## NPC core-0 split (2026-12-02)

Branch `npcsplit`. Question: with `npaper=1` the NPC draws are native, yet `cb_npc` still bounds the NPC cost. Which stage holds it?

**Stages per NPC per frame** (`npcDisp`, `src/driver/npcdrv.c`; one callback per render mode, mode 0 does the setup):
1. Visibility: done before the callback (npcMain/dispEntry registers only visible NPCs). Not in the callback.
2. `mtx_setup`: model matrix (billboard angle, scale, rotation, translation; 2 `angleABf`, up to 3 `MTXRotRad`). Runs in every mode.
3. Dim colour and `npcLuigiPoseFlip` (cheap, mode 0).
4. `animPoseMain`: pose evaluation. Done in the draw callback (mode 0), not in the update. Only drawing reads its output arrays (NPC game state does not), so it is movable; `animprejob=1` (docs/archive/PORT_3DS_GAMEPAR.md, step 6) already runs it on worker 0 for a key hit.
5. `animPoseDrawMtx` -> `dispProc` -> per shape draw `renderProc`: node matrix push, matrix block (view concat, inverse-transpose, two GXLoad), material block (light, texture, blend and fog, TEV setters), vertex layout, then nanim (native) or the fan loops.

**New Debug-only ablation keys** (`port3ds/game/ablate.c`; they act only inside `npcDisp`; game state is unchanged): `npc_pose` (no `animPoseMain`), `npc_mtx` (no `mtx_setup`, last matrix reused), `npc_rmtx` (renderProc matrix block, `pc_mtx` bit), `npc_mat` (material block, `pc_mat`), `npc_nat` (vertex emission, `pc_nat`), `npc_disp` (the whole `dispProc` walk; stages 2 to 4 still run).

**Measured** (Azahar LTO, gor_01, SP + tex16 + vramtable + gxsplitref + npaper + seed=1, windows 121..241, one run each; 5 runs in total):

| Config | core 0 busy ms | delta | core 2 dec ms | ring KB |
|---|---|---|---|---|
| A | 20.0 | - | 17.6 | 186 |
| `cb_npc` (whole callback) | 14.8 | -5.2 | 12.9 | 118 |
| `npc_disp` (setup and pose kept, draw walk out) | 15.3 | -4.7 | 13.1 | 118 |
| `npc_mat` (material block out) | 17.7 | -2.3 | 15.8 | 181 |
| `npc_pose` | 19.9 | -0.1 | 17.5 | 186 |

(`npc_mtx`, `npc_rmtx`, `npc_nat` were built but not run: the run budget was 5. They are in the console step ABL.)

**Split of the 5.2 ms.** Pose evaluation 0.1; matrix setup, dim colour, callback entry about 0.5 (`cb_npc` minus `npc_disp`); the draw walk 4.7, of which the material setters 2.3. The remaining 2.4 ms of the walk are the node push, matrix block, layout and nanim checks (earlier `posecnt` figures: matrix block 1.7 to 4.7 bound, node push about 1). The earlier 12 ms bound was mostly ring cost (ring 186 to 118 KB; core 2 dec -4.7); since `gxsplitref` and `npaper` the NPC bound on core 0 is 5.2 ms. Pose evaluation is not the problem, so a pose job (`animprejob`) can win at most 0.1 ms here.

**Fix.** Largest stage = the material block, 2.3 ms for about 173 paper draws (13 us per draw). Most NPCs share few materials and the same lights, so: memoise the whole material state per (material id, pose flags, light key, texture-animation key) and apply it as one pre-built GX event (a "material delta") only when the key changes from the last draw; this is the S12 note "light for paper lights, texture key" at about 1 ms each, now with a measured 2.3 ms target. Estimated gain 1.5 to 2 ms of core 0 (stays on core 0: the setters are GX state calls, not parallel work). Second: compute the node and view matrices of all NPCs once per frame on a worker (job, identical results; the matrix block bound is about 1.7 ms on core 0, realistic gain about 1 ms). The pose job gives nothing. Decide the matrix job only after the console `ABLnrmtx` and `ABLnmtx` numbers. No existing plan in GAMEPAR covers the material memo.

**Console.** Step ABL in `tools/port3ds/console_session/next_after_1202.json`: configs `ABLn0` (SP with gxsplitref and npaper), `ABLncb`, `ABLnpose`, `ABLnmtx`, `ABLnrmtx`, `ABLnmat`, `ABLnnat`, `ABLndisp` (SP + vsync=0 + the key). `session.py plan` accepts the manifest.

## Core 2 abort with ablate=cb_shadow (2026-12-03)

**Dump.** `crash_dump_00000025.dmp` (build 1106): ARM11 core 2, prefetch abort, `pc=08000000`, `lr=0`, `cpsr=60000193`,
fault status "Translation - Section", `far=0a133cc0`. The dump has no stack and no ELF of build 1106 was kept, so no
symbol lookup was possible.

**Reading.** `cpsr` mode `0x13` is SVC: the abort is in kernel mode, not in game code. A jump from the game (a wrong
function pointer in `gxback`, the render thread or a job worker) would show user mode (`0x10`) and run our crash handler,
which writes `crash.txt`. It did not run. `sp=ff57bf48`, `r2=fffe30c8` and `r8=ffff9000` are kernel addresses. So the
kernel itself branched to an unmapped address, and no thread of ours was on the CPU at that moment. The only thing in our
control that can damage kernel memory without a user-mode fault is a wrong address given to the GPU or DMA engine (a
memory fill, texture copy, display transfer or command list). The kernel then sees a broken object or vtable and the
core stops, with no log from us. This is a hypothesis; it was not proven.

**Why cb_shadow could reach it.** `shadowDisp` also begins and ends the projected and depth shadow textures (offscreen
render, copy to texture). With it left out, a copy or render target that other code expects is never made. The code reading
that result still runs. This path was not followed to a certain cause. The stream side was read (event kinds, `EV_CALL`
function pointers); no path was found that makes a function pointer null or `0x08000000` there, and Azahar runs the same
config without a fault.

**Guards added (always on).**
- `plat/gpudump.c`: the four GX wraps (`GX_ProcessCommandList`, `GX_DisplayTransfer`, `GX_TextureCopy`, `GX_MemoryFill`)
  check every address with `osConvertVirtToPhys`. A call with an address that is not linear or VRAM memory is dropped.
  It is written at once, with the ring of the last 32 GX calls, to `gxfault.txt` (fsync) and to the log (first 8).
- `game/gx/gx_split.c`: an `EV_CALL` event whose function is outside `0x00100000..0x08000000` ends in `plat_fatal`
  with the ring position and frame number (crash.txt), not in a jump.

**Next console run.** If the console stops again and `gxfault.txt` exists after a restart, the bad call is in it. If there
is no `gxfault.txt` and no crash.txt, the cause is not a bad GX address; then run `ablate=cb_shadow` with `gpudump` and
`gpudrawskip` to find which draw or copy of the frame leaves the kernel state wrong, and keep the Luma dump with its ELF
(`build/elfs/`).

## Console ablations (2026-12-03, build #1106, before stage 1)

gor_01, `vsync=0`, base = SP + `tex16=1 vramtable=1` (core 0 work 33.3 ms, GPU 38.1 ms, 23.5 fps). Values: core 0 work / GPU
(ms) with the item removed. Not additive (core 0 waits for core 2 at the frame-end fence).

| ablate | core 0 | GPU | fps |
|---|---|---|---|
| none (ABL0) | 33.3 | 38.1 | 23.5 |
| cb_map (all map drawing) | 16.7 | 14.4 | 45.3 |
| nmapgx (map GX-fallback parts) | 24.2 | 32.0 | 28.4 |
| cb_npc | 12.4 | 31.5 | 29.1 |
| cb_mario,cb_party | 22.5 | 32.2 | 28.2 |
| cb_win,cb_icon (2D UI) | 23.2 | 33.4 | 27.2 |
| dispSort | 23.6 | 32.5 | 28.0 |
| cb_mobj | 32.6 | 38.0 | 23.6 |
| eff | 33.4 | 38.1 | 23.4 |
| cb_shadow | console crash (kernel abort on core 2, see "Core 2 abort") | | |
| cball | no start | | |

NPC split, base SP + `tex16 vramtable gxsplitref npaper` (core 0 23.6, GPU 35.1, 26.1 fps):

| ablate | core 0 | GPU |
|---|---|---|
| cb_npc | 12.2 | 31.3 |
| npc_disp | 13.8 | 31.6 |
| npc_mat | 19.6 | 34.5 |
| npc_nat | 20.4 | 31.9 |
| npc_mtx | 23.0 | 36.7 |
| npc_pose | 22.9 | 35.1 |
| npc_rmtx | 15.4 | 41.3 (GPU rises: the skip breaks state) |

Reading: the map is the largest item on the GPU (-23.7 ms of 38.1; D's whole GPU frame is 23.2 ms), so the SP-vs-D GPU
gap is probably in the native map path. NPC drawing is ~11 ms of core 0 on hardware (Azahar said 5.2): material setters
4.0, native draw 3.2.

## Stage 1 and stage 2 on the console (2026-12-03, build #1123 e3bb94e6)

gor_01, `vsync=0`, no other switches unless named. GPU = busy time from the `gxthread gpu idle per frame` line.

| Config | fps | core 0 work | GPU busy | GPU idle before run (record late) |
|---|---|---|---|---|
| default (SP + stage 1 winners) | 26.0 | 21.1 | 35.1-35.3 | 2.9 ms (0.02) |
| `resmode=4` (400x304) | 27.9 | 22.3 | 32.8 | 3.2 ms (0.01) |
| `gxonelist=1` | 26.6 | 23.9 | 33.9 | 3.0 ms |
| `gxonelist=2` | 25.3 | 17.5 | 34.1 | 5.0 ms (0.3) |
| `gxonelist=1 gxckheld=1 gxstereo=1` | 27.1 | 23.0 | 33.3 | 3.1 ms |
| `gxpath=d` | 23.3 | 42.1 | 22.7 | 0 |

- The SP GPU is not starved: it is busy 35 ms. The starvation hypothesis of the design is false.
- The 400x304 EFB saves only 2.3 ms GPU: fill is not the main cost on SP.
- gpuprof (with its own overhead): SP 736 draws / 56 K vertices plus two draw-less chunks per frame at 5.3-6.0 ms;
  D 512 draws / 61 K vertices. Branch `spgpu` investigates the draw-less chunks and the extra draws.

## spgpu, plmap, mapgpu on the console (2026-12-03, builds #1131 and #1134)

gor_01 unless named, `vsync=0`. fps / core 0 work / GPU busy (ms).

| Config | fps | core 0 | GPU |
|---|---|---|---|
| SP default | 25.9-26.0 | 20.8 | 35.1-35.5 |
| `spgpu=1` (clears as memory fills: 300/300) | 26.1 | 20.0 | 34.9 |
| `spgpu=1 gxonelist=1` | 26.9 | 22.3 | 33.7 |
| `plmap=1` | 26.2 | 19.9 | 34.8 |
| `plmap=1`, pik_00 (default 26.0 / 25.1 / 34.8) | 26.0 | 24.2 | 34.4 |
| `mapgpu=1` (arena in QTM) | 25.9 | 20.5 | 35.1 |
| `mapgpu=1 gxonelist=1` | 26.8 | 23.8 | 33.8 |
| `mapgpu=1 mapgputier=1` (arena linear) | 26.2 | 20.9 | 34.8 |
| `mapgpu=1`, pik_00 (default 26.0 / 25.0 / 35.0) | 26.1 | 25.3 | 34.0 |

Reading: command words (-24 %), attribute-block writes (-75 %), clears, and QTM vs linear placement of the map arena move the
SP GPU time by under 1 ms. `gxonelist=1` gives a steady -1.3 ms. The SP-vs-D gap (35 vs 22.7 ms) is in the per-draw or
per-vertex GPU work; branch `spvsd` compares the per-draw state.

## spvsd on the console: SP passes 30 fps (2026-12-03, build #1138)

Cause of the SP-vs-D GPU gap (branch `spvsd`, docs/archive/PORT_3DS_GPUCOST.md section 11): the VRAM/QTM texture tier ranks
textures by `C3D_TexBind`; the SP path writes texture blocks as register words and never called it, so on SP the tier
promoted almost nothing and most textures stayed in FCRAM. `spvsd=1` counts the SP texture blocks as binds.

gor_01, `vsync=0`:

| Config | fps | core 0 work | GPU busy | tier at frame 120 |
|---|---|---|---|---|
| SP default | 26.0 | 21.2 | 35.0 | VRAM 136 KB, QTM 0 |
| SP `spvsd=1` | 33.0 | 22.1 | 26.7 | VRAM 1407 KB (full), QTM 36 KB |
| SP `spvsd=1 gxonelist=1` | 32.4 | 23.4 | 25.4 | as above |
| SP `spvsd=1 gxonelist=1 resmode=4` | 33.6 | 22.7 | 22.5 | VRAM 1444 of 2240 KB |
| D (`gxpath=d`) | 23.1 | 42.6 | 23.0 | VRAM 1138 KB, QTM 224 KB |
| D `spvsd=2` (no promotion) | 22.7 | 43.5 | 27.6 | none |

Now core 2 limits: frame 29.8 ms, core 2 (gxsplit decode) busy 24.8 ms, core 0 work 22.7 ms + 4.7 ms waiting, GPU waits
3.8 ms for the record. Next: branch `core2cut` (spvsd plain code; stage 3 part 2, prebuilt blocks + `pl_emit`).

## Core 2 decode cut (2026-12-03)

Branch `core2cut`. Part A: `spvsd` is plain code (the SP texture blocks count as binds for the VRAM/QTM tier; the switch and `spvsd=2` are deleted;
`console_session/spvsd.json` removed). Azahar gor_01, shots 185 to 190: SP (`plmap=1`) and D (`gxpath=d`), both `seed=1`: 6 of 6 identical.

Part B: stage 3 part 2 (`pl_emit`) was measured and not built. Azahar, gor_01, `plmap=1 gxbprof=60`, net us per frame, total 17.9 ms
(the console is about 1.4 times this: 24.8 ms `gxthread split` busy):

| Stage | us / calls | Stage | us / calls |
|---|---|---|---|
| emit (non-chunk draw packets, class blocks, rows) | 3329 / 722 | conv (immediate and nanim vertices) | 1023 / 249 |
| idle (decode loop) | 1657 | ncls + nctx + nafter (map item classes) | 1089 / 245 |
| chunk (prebuilt chunk draw, 42.4 K words) | 1316 / 241 | route | 1097 / 730 |
| rows (uniform rows) | 1718 / 472 | state (EV_STATE decode) | 1230 / 954 |
| vsh (uniform block rebuild) | 1525 / 536 | fn1 (nobj native draw) | 651 / 204 |
| ens (state build, dirty) | 1462 / 259 | disp (frame end: submit, frame begin) | 1034 / 1 |

By owner (estimate from calls): 245 map parts about 4.7 to 5 ms; the other 480 draws about 7.5 ms (emit, ens, conv, nobj, rest of vsh and rows);
frame end 1.0 ms; idle 1.7 ms. Nothing in the map-part chain is above 1.7 ms, and each stage is already keyed by ids. The warm-skip bound is 1.9 ms
(CORESPLIT S9). The game waits at `GXDrawDone` for core 2, so each ms of core 2 work is a ms of frame time until the 4.7 ms wait is gone.
The ordered next cuts: `gxcall` after the console probe, class records for non-map draws (stage 4), stage 9. Manifest: `console_session/core2cut.json`
(SP, `plmap=1`, `plmap=1 gxonelist=1 resmode=4`; `plmap=1` has not run on the console yet).

## plmap on the console (2026-12-03, build #1143, spvsd now plain code)

`vsync=0`. fps / core 0 work / GPU busy / core 2 (`gxthread split` busy), ms.

| Scene | Config | fps | core 0 | GPU | core 2 |
|---|---|---|---|---|---|
| gor_01 | default | 32.7 | 22.1 | 27.2 | 26.0 |
| gor_01 | `plmap=1` | 33.1 | 20.6 | 27.0 | 25.6 |
| gor_01 | `plmap=1 gxonelist=1 resmode=4` | 34.3 | 23.0 | 22.7 | 24.0 |
| pik_00 | default | 29.2 | 27.0 | 29.6 | 25.5 |
| pik_00 | `plmap=1` | 29.6 | 25.6 | 29.2 | 26.0 |
| pik_00 | `plmap=1 gxonelist=1 resmode=4` | 29.0 | 26.0 | 25.9 | 26.6 |

`plmap=1` moves core 2 by under 0.5 ms (as the Azahar profile predicted). Core 2 (24-27 ms) limits both scenes. The
`gpuprobe probe=cmdlist,thru` run crashed at its first case (CPU write to read-only VRAM; no free QTM in probe mode);
branch `probefix`.

## Core 2 non-map cut (2026-12-03)

Branch `c2nonmap`. Switch `c2cut` (default 0; 1 = all bits; bit 1 rows, bit 2 conv, bit 16 verify). Manifest `console_session/c2nonmap.json`
(`""`, `c2cut=1`, `c2cut=1 gxonelist=1 resmode=4`; gor_01 and pik_00, vsync=0, 2 windows; not run on the console).

Measured first. `gxbprof=60` now also sums the stage time by owner (the state events before a draw count to that draw) and lists the immediate
draws by caller. Azahar, gor_01, SP default (`plmap` off), `seed=1`, window ending 541, net us per frame:

| Owner | us | events | Main stages (us) |
|---|---|---|---|
| nanim (nobj native draw) | 5638 | 204 | emit 2124, ens 989, conv 957, fn1 (decode self) 701, route 369, vsh 265, state 221 |
| macro (gxmacro shadows) | 2368 | 17 | rows 739, emit 563, fn6 (replay self) 424, vsh 245, route 186, ens 151 |
| imm (nspr and others) | 1429 | 45 | emit 592, ens 299, imm 173, route 122, vsh 106, conv 75 |
| call (map parts, batches, lists) | 5880 | 521 | chunk 1325, rows 997, vsh 929, ncls 646, route 444, nctx 410 |
| disp (frame end) | 1034 | 1 | |
| idle | 4204 | | not an owner |

The non-map owners are 9.4 ms of the 16.3 ms of decode. The biggest part is the emit of the nanim draws (10 us a draw: the uniform block, then the
packet). Each of them sent the whole block (`plat_gpu_vsh_const`: a 112-word finite scan, a 140-word copy, every row compared), while a map part
sends only the parts the ids name (`nmapfast`).

`c2cut=1` changes: (1) rows: immediate, nanim and list draws send the block by its changed parts (`vsh_const_out`, the code of `gx_draw_batch_begin`);
`plat_gpu_vsh_const` returns on an equal id before the scan. (2) conv: a nanim mesh whose plan has index steps only is converted from its u16 tuples
(`gx_imm_convert_plan16`); the widen pass and the 4-byte slot array are gone. The words written to the frame list do not change.

Result (same build, `gxbprof=60`, net us a frame): total 20557 -> 19509 (-1.05 ms, 5 %); nanim 5638 -> 4991, macro 2368 -> 1870, imm 1429 -> 1313.
nanim after: ibeg (`plat_gpu_imm_begin`) 706, iend (`plat_gpu_imm_end`) 669, ens 992, conv 917, fn1 601, route 368. The rest of the non-map time is
the state build (`ens` 1.4 ms in all), the packet (`iend`) and the vertex gather (`conv`); the next cut is class records for those draws (stage 4).
Identity: see the table below.

Gates (Azahar, 5 runs in all, `seed=1`):

| Check | Result |
|---|---|
| `determ_ab` gor_01, A `seed=1`, B `c2cut=1 seed=1` | 6 of 6 identical |
| `determ_ab` battle (gon_02), B `c2cut=17` then `c2cut=19` (verify, rows then rows + conv) | 6 of 6 identical both; verify: 10937 u16 conversions compared, 0 differ; no `nmapfast verify` line (delta rows equal whole-block rows) |
| `gxthreadstats` dec / busy A against B | not measured plain: the budget of 6 runs went to identity. In the profiled pair the raw busy is higher in B (42.9 against 41.6 ms) because B has 3 more stage charges a draw; the net sum, which takes the charge off, is 19.5 against 20.6 ms. Run `gx_perf_ab.py --a "" --b "c2cut=1"` for the plain pair, and the console manifest decides. |

The `gxbprof` owner lines are new: `gxbprof frame N owner NAME: us, events: stages above 20 us`, and `gxbprof imm caller PTR` lines (resolve the pointer with
`tools/port3ds/elfsyms.py`). `determ_ab.py --only a|b` runs one side against the shots kept in `build/determ-ab`.

## Console state after the gpuprobe runs (2026-12-03)

The two `gpuprobe probe=cmdlist` runs (cmd_1203, cmd2_1203) left the GPU dead ("gfx restart failed"). After them every
game start (builds #1147 5a49ef02 and 6bc689a9) stops at game frame 5: "gxsplit: the decode thread is stuck at 10650
(waiting for 10654, written 10654)", gpu "rec 5 busy 1 done 3" — the GPU does not finish work. A restart of the app does
not reset the GPU; the console needs a power cycle. The c2nonmap console A/B (c2n_1203) is therefore invalid and must run
again. Probe runs with cases that can hang the GPU must be the LAST step of a console session.

## Core 2 split (2026-12-03)

Branch `c2split`. Question: can the 24-27 ms of the decode thread (gxback, core 2) be split over a second core? Manifest
`console_session/c2split.json` (`""`, `gpucore=1`, `c2par=1`, `c2par=1 gpucore=1`; gor_01 and pik_00, vsync=0, 2 windows; not run on the console).

### Thread and core inventory (SP default, New 3DS)

| Thread | Core | Prio | Source | Busy per frame (console, gor_01 `c2_1203`) |
|---|---|---|---|---|
| game | 0 | default | `os_thread.c` | work 22.1-22.9 ms, then 2.8-5.0 ms in the `GXDrawDone` fence |
| gxback (decode, `gxsplit=1`) | 2 | 0x2F | `gx_split.c` `gx_split_ring_init` | 25.0-26.0 ms (wake to sleep; includes the time the render thread preempts it) |
| render / GPU submit | 2 (`gpucore`, N3DS default 2, old 3DS 1) | 0x2E (above gxback) | `plat/gpu.c` `plat_gpu_init` | 3.7-6.8 ms in the frame line, of which 3.2-4.5 ms wait in `C3D_FrameBegin` (asleep); CPU about 0.5-2.3 ms, plus 0.46-0.68 ms of heap flush |
| jobs worker 0 | 2 | 0x30 (below gxback) | `plat/job.c`, log "jobs: worker 0 on core 2" | runs when gxback sleeps |
| vblank | 1 | 0x20 | `plat/vblank.c` | short |
| audio (MusyX mix) | 1 | `THREAD_PRIO` | `plat/audio.c` | Azahar sampling 24 % of a core (MULTICORE.md) |
| disc I/O | 1 | 0x2C | `plat/disc.c` | waits |
| sd worker, log writer | 1 | 0x3E, 0x3F | `plat/sdio.c`, `plat/log.c` | short; Debug only for the log |
| jobs worker 1 | 1 | `jobw1=1` only | `plat/job.c` | off |

Core 3: no thread. `plat/thread.h` documents cores 0, 1, 2; `probe/source/main.c` `probe_cores` tests 0 to 2 only; Star3D's notes say its core 3 thread
falls back to core 2 and nothing shows it ran. Core 3 is not tested on hardware here and is not used. `c2parcore=3` would test it: a refusal turns `c2par` off with a log line.

Core 1: `APT_SetAppCpuTimeLimit(80)` at boot (`plat/boot.c` `cpu_limit_set`, switch `cpulimit`, default 80, capped by the process maximum); the console log
shows "cpu limit: core 1 set 80% result 00000000, now 80%". So core 1 gives the app at most 80 % of its time, shared with the system's services, and a thread on it
can be late. It is restored for HOME and suspend (`boot.c` apt hook). Owner decision 2026-12-03: a console test of work on core 1 is approved.
Earlier note (SWITCHES, `gpucore`): the Azahar `gpucore=1` numbers are suspect (GSP completions go to core 0), so the console decides.

### What was built

`gpucore=1` already existed (`plat/gpu.c`: the render thread's core). It moves the render thread's CPU time (about 0.5-2.3 ms a frame plus the heap flush) off core 2,
where it runs above gxback (0x2E against 0x2F) and preempts it, so gxback's "busy" includes it. Only the console can show the effect (Azahar completes GSP work on core 0).

**Second decode thread (option b): not built.** Splitting the ring at a draw boundary needs the words side to run twice at once. It cannot, today, with the same words:
the words side writes one record (`s_rec[s_cur]`, `plat/gpu.c`) through one state-delta baseline (`s_last_state`), one vertex arena per record, one immediate stream chunk
(`gx_vsh_imm_dst`, `s_imm_cur`), the uniform-block caches (`s_last_vconst`, `s_vsh_const_id`), the class and batch tables (ids interned in program order), the texture and
TEV memos, `gx_split_w` and the dlcache. Those are about 10 files of globals. A second thread would need its own copy of all of them and a record of its own, and the second
record starts with a whole state (`submit` clears `s_last_state`), so its words differ from the single-thread words by that state block: not identical. A record boundary at a
copy event (offscreen pass) exists already, but the frame has only a few and they are not near the middle. Judged not safe to build as a switch.

**Option c, `c2par=1` (built): the nanim vertex conversion on a worker.** `gx_draw_indexed_fl` converts a baked mesh's u16 tuples (`gx_imm_convert_plan16`, the c2cut conv
code; `c2par` implies it). That is a pure function of the plan steps, the array bases and the tuples, and it writes into a stream chunk nobody reads before the record goes to
the GPU. With `c2par` the decode thread binds the plan, copies the steps into a job (`GxConvJob`, about 350 bytes) and goes on; a worker on `c2parcore` (default 1, priority
0x2D) writes the bytes with the same function (`gx_conv16_job_run`). The rules (`game/gx/gx_c2par.c` header): the destination is taken in program order; the ring read index the
game sees is held at the oldest unfinished job's event, because the tuples and the array copies are in the ring (`gx_split_rd_changed`, `gx_c2par_floor`); a barrier
(`plat_gpu_set_stream_barrier`, new, game-agnostic) runs before a record is handed over and before a full dirty list is flushed, so no cache line of a chunk is written after
its flush; a full queue, a plan with more than 12 steps and meshes under `c2parmin` vertices (default 4) convert inline. Switches: `c2par` (1, or 2 verify), `c2parcore`,
`c2parprio`, `c2parmin`, `c2parspin`. The `split frame` line gets `c2jobs c2bad c2chk c2busy c2wait c2full c2small`.

**Identity.** `c2par=2` (Debug mode) converts every job inline into a scratch buffer as well, and the worker compares the two byte for byte (`c2bad`). The words of the
frame list do not change by construction: the worker writes vertex bytes only, the draw words are made by the decode thread as before.

### Azahar numbers (LTO, seed=1, `gx_perf_ab.py`, 6 runs in all)

| Run | frame | core 0 busy | dec (core 2) | notes |
|---|---|---|---|---|
| gor_01 A (SP) | 33.3 | 17.3 | 17.5 | |
| gor_01 `c2par=1`, first build (24 vertices and up) | 33.3 | 17.2 | 17.7 | 5 jobs, 194 meshes inline (most meshes are small) |
| gor_01 `c2par=1` (4 vertices and up) | 33.4 | 17.4 | 17.7 | 219 jobs a frame, worker busy 1.1 ms, barrier wait 0.02 ms |

So in Azahar the cut on gxback is zero: the hand-off (bind, copy of the steps, atomics, the held ring) costs about what the conversion (1.0 ms) saves. The worker does
move 1.1 ms a frame to core 1. Azahar has no core timing, so this is the lower bound; the console runs `c2par=1` against the default to see whether the same holds there.

Gates: `determ_ab` gor_01 shots 185 to 190, A `seed=1`, B `seed=1 c2par=2`: 6 of 6 identical. Battle (gon_02, `btlauto=perfect`) `c2par=2` run: 17380 conversions
compared, no `c2par verify` line (0 differ), no crash. A pixel A/B for battle was not made (budget of 6 runs: perf 3, determ 2, battle verify 1).

### Verdict and next step

A second thread on the words side is the only thing that can take 8 or more ms off core 2, and it is a rework of the record and the caches, not a switch: each of the
globals above becomes per-thread, the second record starts with a whole state, and the split point must come from the game side (a state event with the whole state, which
`s_full` already makes). Next steps in order: (1) the console `c2split` run: `gpucore=1` decides how much of core 2's busy time was the render thread's; `c2par=1` decides
whether core 1 is usable for latency-bound jobs under the 80 % limit; (2) if `gpucore=1` frees 1-2 ms and the 4.7 ms fence wait shrinks with it, make it the default; (3) the
two-record design (a separate document, not a switch) only if (1) shows core 1 can carry a thread that the frame waits for.

## Console session 2026-12-03 (evening, builds #1166-#1184)

| Run | Result |
|---|---|
| `flicker.json` (gor_01, pik_00; default, `gxsplitref=2`, `gxpath=d`, `gxflushrender=0`, `gpuclean=1`) | All flicker detectors 0 (stream/ring reuse, index range, commit coverage, dropped draws, GX faults). `gpuclean=1` gor_01 did not boot. Flicker cause still open. |
| `vtdyn.json` | `vramtabledyn=1`: gor_01 GPU 26.3 -> 22.6 ms, 32.2 -> 34.3 fps; pik_00 GPU 29.4 -> 23.6 ms, 28.5 -> 29.9 fps; textures bound from FCRAM 1438/1418 -> 0 KB per frame. Winner: plain code. |
| `stage0.json` P1/P2 | ns per vertex: unlit 169, lit 304, vshslim 1 unit 78, no unit 49, lit slim 212 / 174; vertex buffer linear 78 = VRAM 78; index reuse x3 26 (post-transform cache exists). |
| `stage0.json` P3/P4 | QTM vertex buffer and the 17-instruction shader HUNG the GPU; the GPU stayed dead (cmdprobe2 afterwards: control draw HANG). Power cycle needed. |
| `stage0.json` V1 | SP gor_01 `gpuprof=32`: default GPU 28.5 ms, `vshslim=1` 33.3 ms (loses 4.8 ms although the shader is 2.2x cheaper per vertex). |
| `calibpmu` | Dependent-load latency: L1 4 cycles, L2 27 (256 K - 1 M), FCRAM 168 (16 M). Sequential read 2.9 / 5.6 / 7.3 cycles per word. |
| `c2prof.json` | ARM11 counters work via svcControlPerformanceCounter. Per-stage event values implausible (pmu.c rotation while gxbprof2 runs); fix pending. |
| `cmdprobe2.json` | Not valid: GPU already dead. `gxcall` still undecided. |

Core 2 (decode) is the frame limit: about 25 ms per frame in gor_01 while the GPU is 22.6 ms with all textures in VRAM/QTM.

## Console 2026-12-03 night

Builds gxcull_1203h and gxearly_1203h, `vsync=0`, last windows (fps / GPU ms / GPU idle before the run).

| Switch | Result | Verdict |
|---|---|---|
| `gxcull=1` | gor_01 35.5 -> 39.6 fps, GPU 19.5 -> 16.9 ms; pik_00 30.8 -> 31.4 fps, GPU 21.2 -> 20.8 ms; no crash | WINNER, plain code (`cullstat` Debug counter kept) |
| `gxsvcflush=1` | gor_01 34.0 -> 37.8 fps (idle before run 9.3 -> 6.8 ms); pik_00 30.6 -> 32.9 fps | WINNER, plain code |
| `gxearly=32/64` | gor_01 16-20 / 23-28 fps, pik_00 19 / 24 fps; GPU busy 20 -> 24-30 ms | LOSER at every setting, deleted |
| `cmdprobe2` (`gpuprobe probe=cmdlist`) | control draw OK; first CALL case `cb_size8` HANGS, GPU dead | `gxcall` not viable as built (docs/archive/PORT_3DS_PICA_RENDER_DESIGN.md 2.7, stage 8) |

PMU on core 2 (c2prof_1203h, gor_01, with the profiler's own overhead): IPC 0.336; data-dependency stall cycles 32% of cycles;
instruction-buffer stalls 8-10%; LSU-full 2%; D-cache read misses about 2-3.5 per Kcyc; I-cache misses about 3-4 per Kcyc;
branch mispredicts about 2 per Kcyc; TLB misses about 0.1 per Kcyc. Calibration: L1 4, L2 27, FCRAM 168 cycles.

Reading: core 2 is latency-bound (stalls on data dependencies and memory), not instruction-bound. Fewer instructions help
less than fewer dependent loads, fewer cache lines touched and more independent work per stall (prefetch, batching).

Gate (Azahar, seed 1, determ_ab, old build `gxcull=1 gxsvcflush=1` against the new default): gor_01 6 of 6 identical (shots 185-190). pik_00 not run (cap of 3 Azahar runs: one scene is two runs).

## Console 2026-12-04: gxcull + gxsvcflush combined (old build)

Manifest `base1204.json`, run `sum_1204`, `vsync=0 seed=1`, 6 windows. CORRECTION: the step had no `cia` key, so
session.py only restarted the installed game: the console ran build #1223 e493d757 (gxcull, gxsvcflush, vshent,
vramtabledyn), NOT HEAD 29aba82f. c2lay and c2size are not in these numbers. The gxnofence A/B (`nofence_1204`)
ran the same old build and is not valid either.

| Scene | Old default | Combined | GPU busy | GPU idle before the run (record late, starved) |
|---|---|---|---|---|
| gor_01 | 34-35 fps | 39.4-41.8 fps | 18.9 ms | 5.0 ms (4.7 ms) |
| pik_00 | 31 fps | 33.4-34.1 fps | 20.8 ms | 8.5 ms (8.1 ms) |

No crash in this run (the collected crash.txt is an old one: build #154, `ARQInit: no DMA thread`, the thread-limit
failure fixed by the create retry). The GPU still waits on core 2 (record late) for most of its idle time.

## Core 0 wait, gxlatefence (2026-12-05) - REMOVED

Switch `gxlatefence` (hand the record over first, wait for the GPU after the frame end upkeep) was tested on the console on
2026-12-05 (build #1334, vsync=0, seed=1, median fps): gor_01 L0 41.2, L1 41.2; pik_00 L0 34.3, L1 31.9. No gain, so the code,
the stats and `latefence.json` are deleted. The question it answered stays: the core 0 wait that no other switch covers is the
drawdone fence (1.4 to 1.8 ms of a 24.5 ms frame in gor_01, `build/console-session/head_1204`); the gxback tail behind core 0
(gxback busy 20 ms against core 0 22.8 ms) is the cause.

## Console 2026-12-05: gpukick, gxnofence (2026-12-05)

Build #1334, vsync=0, seed=1, median fps over the run windows (noisy but consistent).

| Scene | K0 | K1 | K2 | K3 | K5 |
|---|---|---|---|---|---|
| gor_01 | 41.3 | 38.0 | 38.2 | 38.0 | 29.7 |
| pik_00 | 34.3 | 32.0 | 32.7 | 28.5 | 32.0 |

`gpukick` (stream a native record to the GPU in pieces while gxback decodes it) tested 2026-12-05, lost, removed: the switch,
its counters, `gpukick.json` and its doc rows are deleted. K0 is the plain path.

`gxnofence` (the frame end does not wait for the words side; upkeep one frame later): gor_01 42.8 against 41.2 (+4%), pik_00
34.6 against 34.3 (no change). KEPT AS A SWITCH, default 0, for the owner to decide. Risks: (1) the switch was set to default 1
once and reverted (commit b42c183a): console run head_1204 hung with it on (GPU fence wait, `done` 3 behind, `busy` 0, decode
thread stuck); (2) it needed a race fix (4b7f2f17: the game thread's frame hooks, e.g. the devupdate pause, recorded and submitted
a record while gxback still ended the frame; lost record, fence wait on a seq never rendered), so `plat_gpu_sync` now waits for
the decode thread first; (3) the hang cause was not proven fixed, and a CIA push between runs (p1204b.json, step NF) is the race
test that has not been run to a verdict. The gain is small (+4% on one scene) against a hang that costs the whole console. Decision
for the owner: keep default 0, or run the NF race test and the exit stress test with `gxnofence=1` first.
