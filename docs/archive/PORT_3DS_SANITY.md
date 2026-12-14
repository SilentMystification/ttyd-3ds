# Sanity sweep: crash and hang classes before hardware (2026-12-01, branch `sanity`)

Scope: `port3ds/plat`, `port3ds/game`, `libs/ctr-devkit` (crash, devupdate, gpureset, supervisor client) and the
`TARGET_PORT` code in `src/` and `rels/`. Method: code read of the exit, crash, GPU, audio, disc, save and network
paths; three new static checks; one audit build. Base: `port3ds` at `51d0ccc5`. No console was used. Azahar does not
show most of these faults (it allows races, out-of-range reads, CPU writes to VRAM and calls to closed services).

Likelihood words: **high** = the code path runs in normal play and the fault needs only timing; **medium** = a
path that runs sometimes (map change, HOME, a GPU hang, a switch that is planned as default); **low** = a rare
path, or an effect that is not a crash.

Not done here (other agents): the GPU-hang stall repro and the exit paths (branch `hangstall`), cheats, resolution
modes, the `cs_s6` merge. `port3ds/game/gx/gx_split.c` was not read for edits and not changed.

## 1. Findings

| # | Class | Where | Why it can crash or hang on the console | Likelihood | State |
|---|---|---|---|---|---|
| 1 | Data race: allocator with no lock | libctru `linearAlloc` / `linearFree` / `vramAlloc` / `vramFree` (the objects `linear.o`, `vram.o` import no lock function). Callers: render thread `plat/gpu.c:1726` `reap_targets` (`C3D_RenderTargetDelete`, `C3D_TexDelete`) and `plat/vramtex.c:392`, `:431`; game thread `plat/gpu.c:999` `plat_gpu_stream_alloc`, `:2294` `C3D_TexInitVRAM`, `plat/menu.c:844`, `:858`, `:862` (HUD), `plat/port_linstat.c` `ls_largest` (Debug mode, every 60 frames, real allocations); audio thread `plat/audio.c:522`, `:596`, `:732`, `:750` (`ndspvoices`) | Each caller had its own lock (`s_tex_lock`, `s_stream_lock`, the vramtex lock). Two threads were inside the allocator at one time. The free list and the address tree then go wrong: two blocks share memory, or a walk follows a freed node. The GPU then reads a vertex stream that another thread fills with texture data. Copy targets are freed by the render thread 3 frames after a map change, while the game thread allocates the streams and targets of the new map. This is the same window as the open GPU hang (31-51 frames after a map load). The link to the hang is not proven. | high | **fixed** (`plat/heaplock.c`) |
| 2 | GPU taken away with a frame in flight | `plat/gpu.c:8706` `apt_hook_first` | With `gxsubmit=1` a native frame runs on the port's own GX queue (`s_nq`). citro3d's suspend hook waits only for citro3d's queue. HOME, lid close or exit then released the GPU with a command list and a display transfer in flight (3dbrew GPU pitfall). | medium (only with `gxsubmit=1`, which is in config B) | **fixed** |
| 3 | GPU reset and SD dump under the crash screen | `plat/gpu.c:234` `gpu_fence_wait`, `:537` `wait_idle`, `:8780` `gpu_reset_try` | After a crash on a thread that is not the game thread, `gpu_abort` parks the render thread. The game thread then waits for it with no end. Each timeout wrote a hang dump to the SD card (beside the crash report's writes) and reset the GPU core, up to 3 times, while the crash screen was up. | medium (needs a crash first) | **fixed** |
| 4 | Wait with no limit that a GPU reset does not end | `plat/vramtex.c:726` (`C3D_SyncTextureCopy`, render thread, each texture promotion), `plat/gpu.c:2374` (game thread, texture read-back), `:8967`, `:9017` (screenshots), `plat/stereo.c:501` | `C3D_Sync*` ends in `gspWaitForPPF` / `gspWaitForPSC0`: a `LightEvent_Wait` on an event of libctru. `gpureset_core` ends only the GX queue wait. If the GPU hangs during one of these calls, the thread never returns and the reset has no effect. citro3d also clears the event after it starts the transfer: a transfer that completes first loses its wake-up. | medium | open, step A |
| 5 | Thread stack too small | `libs/ctr-devkit/supervisor/client.c:753` (heartbeat thread, 4 KiB) | The thread calls `ctrdk_supervisor_ensure` when the supervisor is installed and not running: file reads, `snprintf` with 64-bit values, a 512-byte block. Measured frames: 2.4 KiB (`guarded_start` 848, `_svfprintf_r` 792, `ctrdk_supervisor_ensure` 296, `snprintf` 152, others). A thread stack has no guard page: an overflow writes into the heap block below it. | medium (Debug mode, supervisor installed) | **fixed** (8 KiB) |
| 6 | Large stack array on a small thread stack | `plat/discfmt.c` `gcz_page` (4104-byte array; frame 4144 bytes) on the 16 KiB `dvd` thread | Each GCZ block-pointer page read put 4.1 KiB on the stack of the file thread, below `io_thread`, `read_now`, `discfmt_read`, `gcz_load`, `gcz_locate`. The inflate frames (1.9 KiB) come after it. No overflow was measured, but the margin was small for a thread that also logs (a log line is 1.7 KiB of frames). | low (GCZ images only) | **fixed** (the page buffer is in the `Discfmt` block) |
| 7 | Thread stack too small | `libs/ctr-devkit/crash/crash.c:1192` (watchdog thread, 8 KiB) | After a missed deadline this thread runs the exit hooks, the app's log function, the recovery hand-over and `aptExit` itself. One log line is 2 KiB of frames. | low | **fixed** (16 KiB) |
| 8 | Exit with a hung GPU: no reset (class 4) | `plat/gpu.c:9115` `gpu_shutdown` (hung path: `gpu_abort`, return), `plat/boot.c:305` `plat_quit`, `libs/ctr-devkit/crash/crash.c:339` (`aptExit`) | Both exits go to `aptExit` with the GPU still hung and a frame in flight. The HOME Menu needs the GPU. The next launch resets it (`gpureset_startup`), but the HOME Menu does not. | medium (after each GPU hang) | open: for `hangstall` (step B) |
| 9 | Service used after it closed | `plat/audio.c:1246` `ndsp_shutdown` | `ndspExit` ran (from `exit()` and from the crash path) while the audio thread still filled buffers, called `ndspChnWaveBufAdd` and `DSP_FlushDataCache`. The calls fail (closed session); the game's mixer also ran during the C library teardown. | low | **fixed** (the thread leaves first; 0.2 s limit) |
| 10 | Exit path: waits with no limit, no guard | `plat/sdio.c:539` `plat_sd_flush` (also an `atexit` handler), `:558`, `post()` at `:448`; `ndspExit` (libctru joins its thread with no limit); `plat/boot.c:306` stops the watchdog first | If the SD worker or the DSP does not answer, the exit never ends: a black screen until the power button is held. With Debug mode off there is no guard thread at all. | low | open, step C |
| 11 | Threads alive while GSP closes | `plat/boot.c:309-314`: `plat_devupdate_stop` comes after the GPU shutdown; `plat/menu.c:316` `plat_notice` and `:386` `plat_updater_lines` do not look at `s_console_halted` | During a relaunch the updater thread can draw its view into the bottom frame buffer after `gfxExit` freed it, and call `GSPGPU_FlushDataCache` on the closed session (the class of the Reboot Game errors). | low | open: for `hangstall` (step D) |
| 12 | Shared crash-handler stack | `libs/ctr-devkit/crash/crash.c:48`, `:904` (one 16 KiB stack for all threads) | The first crashed thread stays on this stack while the crash screen waits (300 s, or with no limit in recovery mode). A second thread that faults starts at the top of the same stack and writes over the first thread's frames before it parks. | low | open, step E |
| 13 | Crash report reads allocator lists while other threads run | `libs/ctr-devkit/crash/crash.c:413` (`linearSpaceFree`, `vramSpaceFree`), `plat/port_linstat.c` `plat_linstat_largest` (real allocations) | The other threads are not stopped during a report. The probe allocated beside their allocations (finding 1 again). | low | **fixed** with 1 (the readers wait 50 ms for the lock; the probe gives 0 without it) |
| 14 | Disc data used without a check | `game/fst.c` `port_fst_load`, `port_fst_find` | A damaged file table (name offset, directory end index or parent index out of range) sent the path walk outside the table. An out-of-range read ends the process on the console. | low (needs a damaged image with a good header) | **fixed** (the table is checked at load; the three retail discs pass) |
| 15 | Uninitialised local read (the `partyChkGnd` class) | 176 places in 82 files of `src/`, `rels/`, MusyX and the SDK headers (section 5) | The value read is a register or stack leftover. It is fixed on the GameCube and different in the port. Most places are `switch` statements with no `default` that cannot reach the read. Pointer cases are the dangerous ones (for example `evt_mobj.c:4999` `npc`, `battle_stage_object.c:4268` `unit` and `part`, `fadedrv.c:260` `entry`, `rels/jin/.../unit_faker_mario.c:182` `p`). GCC does not report a local whose address goes to another function (the `partyChkGnd` shape). | medium as a group, each one low | open, step F (the audit build is ready) |
| 16 | NDSP buffer freed while the DSP can read it | `plat/audio.c:520` `cache_free`, `cache_get` (LRU eviction right after `channel_release`) | `ndspChnWaveBufClear` takes effect at the next DSP frame. The sample copy can be freed and used again (by a GPU stream) before that. The DSP reads by physical address: no fault, but noise for one or two frames. Streams already wait 4 wakes (`free_wake`). | low (`ndspvoices=1` only) | open, step G |
| 17 | Wait that cannot end after shutdown | `plat/vblank.c:59-61` `plat_vblank_wait_past` | After `plat_vblank_stop` the function calls `gspWaitForVBlank`. After `gspExit` that wait never returns (it is a `LightEvent_Wait`; the comment at `:116` says it returns an error). Only a thread that waits for a retrace during the exit is affected (the translator thread of `gxthread`). | low | open, step H |
| 18 | APT requests not served | `plat/devupdate.c:157` (game thread parked up to 240 s), long loads | While the game thread does not call `aptMainLoop`, HOME, sleep and the power button get no answer. The console does not sleep with the lid closed during an update pause. No crash. | low | noted |
| 19 | Two callers of `aptMainLoop` | `libs/ctr-devkit/crash/crash.c:728` | After a crash on another thread the crash screen calls `aptMainLoop` on that thread, and the game thread can call it once more before it blocks in `wait_idle`. | low | noted (step E) |

Checked and found correct (no change): GX queue capacity (`s_gx_entries` limits of 20 and 24 against citro3d's 32
entries; `NS_QMAX - 32` for the native queue); CPU writes to VRAM (none: VRAM pointers go only to GPU operations,
`plat_gpu_peek_argb` only reads); the VRAM tier of `memplace.c` (GPU-only placements); CISO and GCZ header checks
and the inflate bounds (`tools/port3ds/test_discfmt.c` passes with AddressSanitizer); `game/card.c` offsets and
sizes; devupdate header and argument lengths (`du_proto_check_header`, `DEVUPDATE_MAX_ARGS + 1` buffer); the job
system's wake protocol; `plat_quit`'s order for the vblank thread and the console (the `quitorder` rule now checks it).

## 2. What was fixed (this branch)

All fixes are bounded and change nothing in the normal path except one uncontended lock per allocator call.

1. **Allocator lock** (finding 1, 13). New file `port3ds/plat/heaplock.c`. The linker sends the 14 entry points of
   the linear and VRAM allocators to it (`--wrap` list in `port3ds/CMakeLists.txt`, now in every build, retail too).
   One `LightLock` with an owner. `linearSpaceFree` and `vramSpaceFree` wait at most 50 ms (the crash report
   calls them). `plat/port_linstat.c` keeps its table and gets the blocks from the wraps; its bisection probe
   (`ls_largest`, `plat_linstat_largest`) now holds the lock. Checked in the ELF: 139 call sites go to the wraps; the
   only direct calls are the ones inside the two files.
2. **APT hook waits for the native queue** (finding 2): `apt_hook_first` calls `ns_shutdown_wait()` (2 s limit, no
   wait with `gxsubmit=0`).
3. **No hang dump and no GPU reset after `gpu_abort`** (finding 3): `s_dead` is tested in `gpu_fence_wait`,
   `wait_idle` and `gpu_reset_try`. A reset for the crash exit (finding 8) must call `gpureset_core` directly.
4. **Stacks** (findings 5, 6, 7): heartbeat thread 4 -> 8 KiB; watchdog thread 8 -> 16 KiB; the GCZ page buffer
   moved from the stack to the `Discfmt` block.
5. **Audio thread stops before `ndspExit`** (finding 9): `s_audio_stop`, signal, `threadJoin` 0.2 s; not from the
   audio thread itself.
6. **File table check** (finding 14): `port_fst_load` refuses a table whose names or directory indices leave it
   (the existing "file table is damaged" screen).
7. **Audit build**: `-DTTYD_WARNINGS=ON` now adds `-Wuninitialized -Wmaybe-uninitialized` (finding 15).

## 3. Static checks (new)

- `tools/port3ds/lint_sanity.py` (rules `wait`, `gspexit`, `quitorder`, `vramwrite`, `rawalloc`, `wraplist`, `stack`,
  `smallstack`; `--self-test`). Accepted hits are in `tools/port3ds/lint_sanity_baseline.txt` (33 entries: idle
  workers, the open waits of findings 4, 10 and 17, three arrays that run on large stacks, three small threads that
  were measured). Result now: 34 hits, 0 new. A new hit makes the exit status 1.
- `tools/port3ds/stack_frames.py --elf <elf> [--min N] [--match REGEX]`: frame sizes from the disassembly. Largest
  port frames: `plat_lz_pack` 16448 (boot, main thread, 256 KiB stack), `gcz_page` 4144 (now gone),
  `port_card_import` 2968 (boot), `tile_level` 2752 and `box_first` 2152 (job worker, 32 KiB),
  `realign_loop` 1632 (audio thread, 32 KiB), `handle_client` 1440 (updater thread, 24 KiB).
  Largest game frames: `chorogun_escape` 8040, `_object_fall_attack` 5688, `winFontSet*` 4160-4248 (game threads:
  256 KiB main, 64 KiB others).
- `tools/port3ds/lint_pica.py`: 0 hits (unchanged).
- Thread stacks (bytes): main 0x40000; game host threads 64 K; render 64 K; job 32 K; audio 32 K; log 32 K; sdio
  32 K; card 32 K; updater 24 K; dvd 16 K; vblank 16 K; alarm 16 K; arq 16 K; crash handler 16 K (shared);
  watchdog 16 K; heartbeat 8 K; guard 4 K (no calls with large frames).

## 4. Step list for the planner (one narrow step per Sonnet agent)

- **A (finding 4).** Replace the five `C3D_Sync*` calls by one helper in `plat/gpu.c`: wait for the bound queue
  (`gxCmdQueueWait` with a limit, as `ns_wait_gpu`), add the transfer, `gxCmdQueueRun`, then poll
  `gxCmdQueueWait(NULL, SYSCLOCK_ARM11 / 10)` until done or until `gpu_reset_pending()`. On a reset: return 0 and
  let the caller skip its read. Sites: `vramtex.c:726`, `gpu.c:2374`, `:8967`, `:9017`, `stereo.c:501`. Check:
  determ gor_01 and pik_00 identical with `vramtex` on; `gpuhangtest=N` during a promotion recovers.
- **B (finding 8, for `hangstall`).** On both exits with a hung GPU (`gpu_shutdown` hung path; the crash exit when
  `s_fence_overdue` was set), call `gpureset_core()` once and `GX_BindQueue(NULL)` before `aptExit`. Console
  check: crash-screen exit after `gpuhangtest` returns to the HOME Menu without a restart.
- **C (finding 10).** `plat_quit`: arm a guard for the whole exit. Start the crash library's guard thread in every
  mode (it has no I/O; the owner must agree: it is a background thread with Debug mode off), or bound
  `plat_sd_flush` with a static event and `LightEvent_WaitTimeout` (10 s) and skip the `atexit` flush after a
  time-out. Check: the exit recipes; a build with a test switch that parks the SD worker still exits.
- **D (finding 11, for `hangstall`).** `plat_quit`: call `plat_devupdate_stop()` before the GPU shutdown, or make
  `at_seg`, `plat_updater_lines` and `plat_updater_screen` return when `s_console_halted` is set. Check:
  `devupdate_azahar.py` restart and push cycles; no GSP error lines in the Azahar log.
- **E (findings 12, 19).** Do this only if a report shows two faults. Crash library: run the handler on the
  faulting thread's stack (`RUN_HANDLER_ON_FAULTING_STACK`) and move to the shared 16 KiB stack only after the
  `s_in_crash` exchange is won, so a thread that parks never writes the shared stack. Also park the game thread in
  `plat_frame_poll` when a crash report runs on another thread (no second `aptMainLoop` caller).
- **F (finding 15).** Triage of the 176 places of section 5: for each, find whether the read is reachable. If it
  is, give the local the value the GameCube reads (from the matching build's register use) under `TARGET_PORT`, as
  was done for `partyChkGnd`, and add the row to `docs/KNOWN_GAME_BUGS.md`. Start with the pointer cases. Then
  search by hand for the shape GCC does not report: a local passed by address to a function that can return
  without a write (`grep` for `&a, &b, &c` style out-parameters in `src/party`, `src/mario`, `src/driver/hitdrv.c`).
  The GameCube build must stay 100 %.
- **G (finding 16).** `plat/audio.c`: free a cache entry only 4 wakes after its last user left (`free_wake`, as
  the streams do). Check: `ndspvoices=1` audio compare unchanged.
- **H (finding 17).** `plat_vblank_wait_past`: return at once when `s_run` is 0; correct the comment at
  `vblank.c:116`.
- **I (console, with the next session).** Run the hang repro (gor_00, pik_00 after a warp) on this branch's
  build. If the hang rate drops, finding 1 was a cause. No new switch: the lock has no off state.

## 5. Uninitialised locals (GCC `-Wmaybe-uninitialized`, audit build of 2026-12-01)

Command: `tools/port3ds/build.sh --dev --no-cia . -DTTYD_WARNINGS=ON` (then build again with
`-DTTYD_WARNINGS=OFF`; the option is cached). Format: file: variable (line).

- `libs/dolsdk2004/include/dolphin/gx/GXVert.h`: tu (78), w (81)
- `libs/musyx/src/musyx/runtime/hardware.c`: pos (509)
- `libs/musyx/src/musyx/runtime/hw_dspctrl.c`: addr (1003), base (1063), zeroAddr (1073), tmp_addr (1075)
- `libs/musyx/src/musyx/runtime/snd3d.c`: xPan (1372), yPan (1372), zPan (1372), occl (1408), pitch (1408), vol (1417)
- `libs/musyx/src/musyx/runtime/snd_midictrl.c`: sign (730)
- `libs/musyx/src/musyx/runtime/synth.c`: new_id (266)
- `libs/musyx/src/musyx/runtime/synthdata.c`: sdirTab (411)
- `rels/bom/src/bom_01.c`: start (594)
- `rels/eki/src/eki_00.c`: start (329)
- `rels/end/src/end_00.c`: y (1807), x (1870)
- `rels/gor/src/event/evt_yuuranking.c`: head (73), str (95), title (251), ret (899)
- `rels/gor/src/gor_00.c`: cur (3628)
- `rels/jin/src/unit/unit_faker_mario.c`: p (182), p (225)
- `rels/las/src/las_05.c`: curDiff (164), nextDiff (164), result (179)
- `rels/las/src/unit/unit_boss_black_peach.c`: start (5664)
- `rels/muj/src/muj_12.c`: cur (869)
- `rels/rsh/src/rsh.c`: list (1592), index (1819), x0 (1883), y0 (1883), x1 (1887), y1 (1887)
- `rels/rsh/src/rsh_00.c`: start (199)
- `rels/rsh/src/rsh_05.c`: start (347)
- `rels/rsh/src/rsh_06.c`: start (354)
- `rels/rsh/src/unit/unit_boss_moamoa.c`: start (1277)
- `rels/tik/src/tik_05.c`: rz (1146), cur (1517)
- `rels/tou/src/tou_02.c`: start (195)
- `rels/tou2/src/tou_03.c`: start (245)
- `rels/tou2/src/unit/unit_iron_sinemon.c`: id1 (568), id2 (569)
- `rels/tou2/src/unit/unit_iron_sinemon2.c`: id1 (567), id2 (568)
- `rels/yuu/src/event/evt_yuucounter.c`: scale (263), xOfs (294), iconId (302)
- `rels/yuu/src/event/evt_yuunpc.c`: start (367), x (965), z (965), d (1930)
- `rels/yuu/src/event/evt_yuuranking.c`: head (73), str (95), title (253), ret (928)
- `src/battle/ac/ac_power_gauge.c`: iconOn2 (360), iconOff2 (394), iconOff (396), iconOn (404)
- `src/battle/battle_audience.c`: good (535), chance (1727), flip (2726), subtract (3915), type (3982)
- `src/battle/battle_audience_kinopio.c`: scale (280)
- `src/battle/battle_break_slot.c`: k (596)
- `src/battle/battle_menu_disp.c`: ofs (262), ofs (363), steps (1507)
- `src/battle/battle_seq.c`: sx (3019), sy (3019)
- `src/battle/battle_seq_end.c`: msg (1050)
- `src/battle/battle_stage_object.c`: rotY (3227), part (4268), unit (4268)
- `src/battle/sac/sac_genki.c`: icon (1201)
- `src/battle/sac/sac_suki.c`: icon (741)
- `src/cam_road.c`: s (612)
- `src/driver/animdrv.c`: heap (8058), heap (8102)
- `src/driver/envdrv.c`: x0 (1406), x1 (1406), y0 (1406), y1 (1406)
- `src/driver/fadedrv.c`: entry (260), id (271)
- `src/driver/hitdrv.c`: distance (1490), entryId (1761), radius (1768)
- `src/driver/imgdrv.c`: flags (264)
- `src/driver/msgdrv.c`: rubyX (1470)
- `src/driver/npcdrv.c`: total (2957)
- `src/driver/shadowdrv.c`: size (1833)
- `src/effect/eff_fire.c`: n (370), h (434), w (434)
- `src/effect/eff_gonbaba_breath.c`: count (261)
- `src/effect/eff_kiss.c`: h (365)
- `src/effect/eff_mahorn2.c`: h (278), w (278)
- `src/effect/eff_mizutama.c`: count (54)
- `src/effect/eff_mobj_broken.c`: col (186), row (187), depth (188), s (188)
- `src/effect/eff_splash.c`: maxT (306)
- `src/effect/eff_stageclear.c`: n (148)
- `src/effect/n64/eff_sweat_n64.c`: spread (72)
- `src/event/evt_johoya.c`: initEndPos (347), tagEndPos (348)
- `src/event/evt_mario.c`: tx (1741), tz (1741), ty (1743)
- `src/event/evt_mobj.c`: anim (3347), mode (3645), anim (4718), npc (4999)
- `src/event/evt_movefloor.c`: dir (361), t (370)
- `src/event/evt_msg.c`: name (799), name (990)
- `src/event/evt_sub.c`: el (2377)
- `src/event/evt_uranaisi.c`: initEndPos (588), tagEndPos (588), initEndPos (665), tagEndPos (665)
- `src/event/evt_win.c`: id (1707), name (1921)
- `src/event/evt_window.c`: msg (256), icon (348), target (356), coins (429), coins (452)
- `src/koopa_hit.c`: r2 (230), n (231)
- `src/manager/fontmgr.c`: r (986), g (987), b (988)
- `src/manager/winmgr.c`: name (1103), name (1108), name (1604), name (1605)
- `src/mario/mario_hit.c`: outPos.x (352), outPos.y (353), outPos.z (354), outNrm.x (355), outNrm.y (356), outNrm.z (357)
- `src/mario/mario_kemuri.c`: dist (288), scale (292)
- `src/mario/mario_motion.c`: rub (720), x (1339), z (1339)
- `src/parse.c`: newStart (95)
- `src/party/party_cloud.c`: height (1228)
- `src/party/party_motion.c`: sd (2647), lim (3182), d (3185), lim (3588), d (3591)
- `src/party/party_move.c`: bx (2531), by (2532), bz (2533)
- `src/romfont.c`: glyph (615)
- `src/sequence/seq_e3.c`: idx (412)
- `src/unit/party/unit_party_yoshi.c`: p (2562)
- `src/window/win_log.c`: sel (711)
- `src/window/win_mario.c`: anims[1] (239), anims[0] (263)
- `src/window/win_root.c`: ret (340)

## 6. Checks of this branch

Dev 3dsx (`tools/port3ds/build.sh --dev --no-cia`), Azahar, one instance at a time. The machine ran 6 instances
of other agents, so the game ran at about 20 game frames per second.

- Builds: dev, and dev retail (`--dev --retail --no-cia`): both link. The audit build (`-DTTYD_WARNINGS=ON`) builds.
- `determ_ab.py --build <base 3dsx> --build-b <this branch> --a "" --b "" --scenes gor_01`: shots 185-190, 6 of 6
  identical (base = `port3ds` at `51d0ccc5`; content 91.6 % of pixels off the commonest colour).
- Exit to Home Screen recipe (docs/archive/PORT_3DS_AZAHAR_SANITY_20261130.md): `menu: exit to the HOME Menu`, then the
  exit ran to its last log line (`cpu limit: original 0%, nothing to restore`). No warning line from the exit, no
  error line in the Azahar log after boot.
- Reboot Game recipe: `menu: Reboot Game`, `OSResetSystem(reset 0, code 00000004, menu 0)`, then the same last line.
  No error line in the Azahar log after boot (the base build's fix for the 6 `svc 0x32` errors holds).
- Crash recipe (`nodevupdate crashtest=fatal crashframe=300 crashwait=5`): the report and `[CRASH] crash screen
  drawn` came. The memory line shows the bounded probe working (`largest block 16900 KiB`). The runner stopped the
  emulator at the first `[CRASH]` line, so the exit after the 5 s wait was **not** seen in this run.
- Exit to Home Screen with `gxone=1 gxchunk=1 gximmfl=1 gxsubmit=1`: **not checked**. The run reached frame 661 of
  the 700 the pad script waits for when the 110 s limit ended. 241 of 300 frames were native frames with no fault.
- `tools/port3ds/test_discfmt.c` on the host with `-fsanitize=address,undefined`: all passed.
- `lint_sanity.py`: 0 new hits. `lint_sanity.py --self-test`: ok. `lint_pica.py`: 0 hits.
- No file in `src/` or `rels/` was changed: the GameCube matching build was not run.
- Not checked: any console behaviour; the LTO release build; JP and PAL builds (the file table check was run
  against the three disc images with a host script: 0 entries refused).
