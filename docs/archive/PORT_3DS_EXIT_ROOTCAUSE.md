# Exit, restart and relaunch: root cause and a single shutdown design

Status: analysis and design, 2026-12-04. Code only, no console or Azahar runs were made for this document.
A coder implements section 8 next; sections 9 to 13 are the rules and the acceptance gate it must meet.

## 1. Verdict in one paragraph

The console does not die because one step of the exit is slow. It dies because **more than one thread is
allowed to end the process, each on its own timer, and none of them checks what the others or the GPU are
doing.** Today at least six independent "killers" exist: the game thread's `plat_quit`, the devupdate server's
8 s relaunch deadline, the crash guard thread (raw `svcExitProcess`), the crash watchdog's exit deadline, the
supervisor's PM terminate (then `svcTerminateProcess`), and PM itself after an application jump. When the normal
exit is late for any reason, a second exit starts **in parallel** with the first one. Both tear down GSP, the GX
queue, citro3d and APT at the same time, or one of them ends the process while a helper thread is still inside
a GSP call or the PICA is still reading the process's memory. That is the "same style" crash at every
transition (push, restart, relaunch, Reboot Game, recovery). Each previous fix made one step faster or bounded
one wait, but left the multi-owner structure in place, so the next slow step reopened the race.

gxsplit=1 (eb5f5734, 2026-12-01) did not create the problem; it added one more GPU-producing thread with its
own unbounded or long waits, which made a late exit (and so the race) more frequent.

## 2. Evidence

### 2.1 The newest failure (build #1248, `build/console-session/g01long/steps/LONG.gor_01.L0/attempt1/latest.log`)

| log line | what | seconds after "relaunch requested" (one `pace` line = 1 s) |
|---|---|---|
| #230 | `game thread paused at frame 2052` (in `plat_devupdate_frame`, after `plat_gpu_sync`) | -0.1 |
| #231 | `paused after 40 ms (phase "frame hooks")`: a clean pause at the frame boundary | -0.1 |
| #233 | `cpu limit: 30% (devupdate transfer)` | 0 |
| #234 | `relaunch requested` (server thread, `hand_over`, devupdate.c:513) | 0 |
| #235-#247 | 13 `pace` lines, 0 game frames | 1..13 |
| #248 | `devupdate: relaunching` (game thread, plat/devupdate.c:170) | ~13 |
| #249 | `the relaunch did not end the process in 8 s; ending it` (server, devupdate.c:1130) | ~13 |
| #250-#258 | 10 more `pace` lines | 14..23 |
| #259 | `devupdate: recovery mode` | ~23 |
| #262 | `recovery: waiting for the PC` | ~24 |
| (end) | `[log: 28371 bytes lost]`, the console stops answering ping | |

`crash.txt` of the same run ends with a truncated entry `[CRASH] v1 watchdog: no frame for 10 s
(thread=main ...)`: the watchdog was still running 10 s after "relaunching", so the game thread never reached
`plat_wd_quiesce` (boot.c:413), the second statement of `plat_quit`. The first statement is `qx("start")`
(boot.c:412), an SD write (`fopen`/`fwrite`/`fclose` of `lastexit.txt`).

The same pattern, to the second, is in `base_1204b/steps/BASE.gor_01.B0/attempt1/latest.log` (#174 requested,
12 pace lines, #187 relaunching, #188 "ending it", #198 recovery mode, console unreachable) and in
`p1204b/steps/GP.pik_00.G1/attempt1/latest.log` (13 pace lines, then the same three lines).

Two facts follow:

1. **The server thread itself was blocked for 12-13 s** between logging "relaunch requested" and signalling the
   game thread. The game thread can only log "relaunching" after `on_relaunch` (plat/devupdate.c:316) signals
   `s_resume`, and the server's deadline check (devupdate.c:1128) runs only when the server returns to its loop.
   Both lines appear together, at 12-13 s, in all three runs. The deadline was armed (devupdate.c:511) *before*
   the slow work, so it was already 4-5 s overdue when the server got back to it. In the run where the game did
   not pause (`head_1204`), "ending it" came at the expected ~8-9 s.
2. **Two exits then ran at the same time**: the game thread entered `plat_quit(1)` and the server thread entered
   `recovery_exit(true)` -> `on_recovery_exit` -> `crash_recovery_exit` -> `crash_exit_process` (crash.c:326),
   which runs the EXIT hooks (`plat_gpu_exit_release("crash exit")`, plat/crash.c:123) and `aptExit()` while the
   game thread runs its own sequence (devupdate_stop, quit hooks, gpu_shutdown, gfxExit, exit()).

What blocked both the server and the game thread for 12-13 s is not proven by the logs (section 4, RC3 gives the
ranked candidates and the instrumentation). The design below removes the dependency instead of guessing.

### 2.2 A second mode: the pause does not reach a frame boundary (`head_1204`, build #1235)

`the game thread did not reach a frame boundary in 2000 ms; going on (phase "frame hooks")`, then
`gpu: fence wait for seq 239: done seq 236 ... render phase 0` repeated every 2 s forever, the 8 s deadline,
recovery, then `gpu: exit (crash exit): GX queue idle, no reset`. The game thread was in `gpu_fence_wait`
(gpu.c:294). Its loop only escalates when the render thread is in phase 1 (gpu.c:309); in any other phase it
`continue`s **without a bound** (gpu.c:310). So a fence that cannot arrive (render thread parked or the record
never submitted) is an infinite wait on the game thread. With gxsplit the records come from the decode thread
(`gxback`, core 2), so "the record was never submitted" has one more way to happen.

### 2.3 The problem is old

- `docs/archive/handoffs/SESSION_2026-11-30.md` lines 93-96: "Exit to HOME Menu crashes the game", "'Reboot Game'
  crashes the console ... relaunch with the GPU in flight", "the crash screen cannot close back to the HOME
  Menu", "console unreachable after the #797 install + first hw_baseline restart". All before gxsplit.
- `tex2_1202/session.log` and `next_1203/session.log`: a `gpuprobe` step ends ("GPUPROBE COST DONE"), the next
  restart gives "unreachable: no start and no answer". gpuprobe mode has no game, no gxsplit thread.
- `20261201-162446/session.log` (16:24, the day gxsplit merged): "no start: no new boot line" twice.
- Commit f4aa0dc7 (2026-12-03) already saw "its 8 s relaunch deadline fired during the joins"; it moved
  `devupdate_stop` to the front of `plat_quit`, which cannot help when the deadline fires before `plat_quit`
  starts (2.1).

## 3. Today's relaunch sequence, step by step

Server thread (`du-server`, core 1, priority 0x30, devupdate.c:1285):

1. `handle_client` -> `CMD_RESTART` -> `begin()` -> `on_begin` (plat/devupdate.c:204): updater screen (CPU
   draw), `s_pause_req = 1`, waits up to 2 s for `s_paused`; grey the top screen, mute (gain only, the audio
   thread keeps mixing: plat/audio.c:43-50), hold the watchdog, **core 1 limit to 30 %**
   (plat/devupdate.c:245 -> boot.c:261).
2. `hand_over` (devupdate.c:458): `set_next`, `on_ready` (save wait, up to 10 s), reply to the PC,
   **arm the 8 s deadline** (devupdate.c:511), log "relaunch requested", `status()` -> `on_status` ->
   `updater_redraw` (CPU draw, a soc call), `s_relaunch_req = true`, `devupdate_prepare_relaunch()` ->
   `emu_write_args()` (an SD write through stdio, also on the console since 6b0b24af) and
   `aptSetChainloaderToSelf` + `aptSetChainloaderArgs`, then `on_relaunch` (plat/devupdate.c:316):
   `crash_guard_arm("relaunch", 15000)`, `s_pause_req = 1`, `crash_wd_hold(false)`, signal `s_resume`.
3. Back in `serve()`: every 0.5 s, if the deadline passed: `recovery_exit(true)` (devupdate.c:1131).

Game thread (core 0), parked in `plat_devupdate_frame` (plat/devupdate.c:148) inside `plat_frame_poll`
(boot.c:265), which `vi.c:606` calls in the "frame hooks" phase; before it parks, `plat_devupdate_frame` calls
`plat_gpu_sync` (the render thread, and since 4b7f2f17 the decode thread, have run everything recorded):

4. Wakes, logs "relaunching", `plat_quit(1)` (boot.c:409):
   `qx("start")` (SD write) -> `plat_wd_quiesce` -> `plat_devupdate_stop` (join server 2 s, recovery thread
   1 s, socExit, amExit) -> quit hooks in registration order: `host_threads_stop` (1 s per OS thread),
   `gx_split_stop` (join through `plat_thread_join` = **10 s**, thread.c:106), card, ARQ, alarm ->
   `plat_console_halt` (0.2 s) -> `gpu_shutdown` (gpu.c:10748: busy wait 3 s, `wait_idle`,
   `ns_shutdown_wait`, vblank stop, `C3D_Fini` on a helper bounded 4 s, then `gfxExit`; on any timeout
   `plat_gpu_exit_release`) -> `plat_vblank_stop` -> `plat_gpu_exit_release("plat_quit")` (gpu.c:10698:
   GX idle 600 ms, reset if not idle, probe, gfxExit, all on a helper bounded 2.5 s) -> render thread join
   1.5 s -> audio, job, disc -> supervisor stop 3 s -> cpu limit restore -> `plat_sd_stop` (flush up to 10 s,
   join 2 s) -> watchdog and guard join -> log stop -> chainloader re-arm -> `qx("exit()")` -> `exit(0)`
   (atexit handlers, then libctru `__appExit` -> `aptExit` performs the chainload).

Crash library side, started by the server in step 3:

5. `crash_recovery_exit` -> `crash_exit_process` (crash.c:326): `crash_guard_arm("exit", 12000)` (replaces
   the 15 s "relaunch" guard), up to 1 s hold wait, EXIT hooks (`plat_gpu_exit_release` first: whoever calls it
   first wins, the second caller returns at once, gpu.c:10699), `aptExit()`, `svcExitProcess()`.
6. Guard thread (crash.c:127): at the armed time, **raw `svcExitProcess()`**, whatever the other threads are in.
7. Watchdog (crash.c:1072): an exit deadline that passes -> guard 2.5 s -> `crash_exit_process()` (already
   started: straight to `svcExitProcess`). A deadline that passes outside an exit -> `try_recovery()`
   (recovery mode, guard disarmed, crash.c:433), and from then on a later `crash_recovery_exit` cannot claim the
   exit (`claim_exit`, crash.c:367) and parks forever (devupdate.c:414).

So the "8 s forced end" is not `svcTerminateProcess`: it is `recovery_exit` -> `crash_exit_process` -> EXIT
hooks -> `aptExit` -> `svcExitProcess`, started on the server thread while the game thread runs `plat_quit`.

## 4. Root causes

Labels: **[old]** existed before gxsplit (2026-12-01 15:38); **[gxsplit]** added or made worse by it.

**RC1 [old]: many exit owners, no single state.** Exit can be started by `plat_quit` (8 call sites), the
devupdate deadline, `recovery_exit` (devupdate), the crash guard, the crash watchdog, the crash screen, the
supervisor (`sv_terminate`, actions.c:71: PM terminate, then `svcTerminateProcess` after 1 s), and PM after an
application jump. Two of them run at once whenever the first is slow. `plat_gpu_exit_release`'s "first caller
wins" turns that race into: the loser skips the GPU release and goes on to `exit()`/`aptExit` while the winner's
helper is still inside GSP.

**RC2 [old]: deadlines are measured by a thread that can itself be stalled, and from the wrong moment.** The
8 s deadline is armed before the server's own slow work (2.1). The guard deadlines are plain uptime and keep
running across HOME and sleep. None of them knows whether the GPU is idle.

**RC3 [old, made visible by 6b0b24af]: core 1 is starved during an update, and SD writes sit on the exit path.**
During the transfer the app's core-1 time is capped at 30 % (boot.c:261, since 2026-11-22). On core 1, above the
server (0x30), are the audio thread (0x1A, still mixing while "muted"), the vblank thread (0x20) and the disc
thread (0x2C); below it are the SD worker (0x3E) and the log writer (0x3F). Evidence of starvation: "first write
to AM done 27154 ms after the request" (p1204b #184, head_1204 #344). The relaunch then does SD writes on the
critical path: `emu_write_args` on the server thread before the game thread is woken (on the console only since
6b0b24af, 2026-12-03) and `qx()` on the game thread before anything else (every step of `plat_quit` reopens
`lastexit.txt`). Ranked candidates for the 12-13 s stall: (a) an SD/stdio call waiting behind a starved
low-priority core-1 thread that holds the FS session or a newlib lock; (b) the CPU redraw in `updater_redraw`
under the cap; (c) `aptSetChainloader*` (no IPC in libctru, unlikely). Instrumentation to settle it: step
timestamps in `hand_over`/`on_relaunch` (section 12). The design removes SD writes and the 30 % cap from the
exit path, so it does not depend on which one it was.

**RC4 [old]: bounded waits that "go on" while work is still in flight.** `plat_gpu_exit_release` gives up after
2.5 s and returns while its helper may still be in `GSPGPU_ResetGpuCore` or `gfxExit` (gpu.c:10716).
`gpu_shutdown` gives up on `C3D_Fini` after 4 s and then starts a second helper that also waits on the GX queue
and calls `gfxExit` while the first one may still be in citro3d (gpu.c:10791). Joins that time out leave the
thread running ("left running", thread.c:98), and a left thread may still produce GPU records or GSP calls after
the GPU is released. Ending the process in that state is exactly "force-end while GSP/the GPU is busy".

**RC5 [gxsplit]: one more GPU producer with long waits.** `gx_split_stop` joins with 10 s (gx_split.c:1156,
thread.c:106), longer than every outer deadline. The decode thread can be waiting on a record or fence when
`s_dead` parks the render thread (the racing exit sets it first), so it never drains; the game thread's
`wait_pos` turns 3 s without progress into a fatal (gx_split.c:1189), which is a crash *inside* an exit.
4b7f2f17 makes the frame-hook pause wait for the decode thread first, which fixes the clean pause; it does not
help when the pause is missed (2.2) or the exit is a racing second exit.

**RC6 [old]: unbounded and interrupt-dependent waits.** `gpu_fence_wait` loops forever when the render phase
is not 1 (gpu.c:310). `gpu_shutdown`'s `wait_idle()` and `ns_shutdown_wait()` depend on GSP interrupts. The
render thread's park is described as "wakes at the next GSP event". Full list in section 11.

**RC7 [old]: GPU ownership is tracked in four places and not checked by the exit reset.** gpu.c (`s_apt_hold`),
crash.c (`s_apt_sleep`), devupdate.c (`s_paused`, `s_sleeping`) and boot.c (cpu limit hook) each follow APT on
their own. `exit_release_main` resets the GPU when the GX queue is not idle without checking that this process
holds the GPU right (gpu.c:10666), and an exit can start while the app is suspended (power off from the HOME
Menu, a supervisor terminate during HOME, a devupdate deadline that passes during HOME: the deadline check at
devupdate.c:1128 runs before the `s_paused` check at :1142).

## 5. Why the forced end kills the whole console

On a forced or racing end, one or more of these holds at the moment the process dies:

- The PICA or a DMA engine (display transfer, memory fill, texture copy) is still executing a command list that
  reads or writes the process's linear heap or VRAM. The kernel frees the process memory; the GPU keeps using
  it (3dbrew "GPU taken away with a frame in flight"). The next owner (HOME Menu, loader for the relaunch) gets
  a hung PICA or corrupted memory.
- A thread is inside a GSP IPC (`ResetGpuCore`, `ReleaseRight`, `FlushDataCache`, `RegisterInterruptRelayQueue`
  teardown in `gspExit`) when the process ends; another thread of the same process has already closed the GSP
  session (two `gfxExit` paths). GSP's state for this client is half torn down.
- `aptExit` with a chainload has told NS to jump; if the process then hangs, PM/NS end it by force after their
  own timeout, with the GPU right still held.
- Luma halts the whole system when a system module faults (dumps 28/29 were loader and gsp). A GSP or loader
  fault therefore looks like "the console died, no ping", not like an app crash.

`NS_RebootToTitle` does not help afterwards: it does not reset a dead PICA, and it needs NS and loader alive.

## 6. Why the previous fixes did not stop it (the meta-cause)

| fix | what it did | why the crash came back |
|---|---|---|
| f4bfecd4 / 9cf8dbfd | hang waits bounded, GPU handed back on every exit | added `plat_gpu_exit_release` with "first caller wins" and a 2.5 s give-up; a second exit owner can win the race and the loser exits without waiting |
| c24bb2b1 / 31f45988 | allocator locks, bounded exit waits, updater stopped before the GPU | bounds every step but sums them to far more than the 8/12/15 s killers; a bounded step that times out continues with work in flight |
| 3e2d3467 | join every thread | joins of 1-10 s each make `plat_quit` longer, so the outer deadlines fire more often |
| f4aa0dc7 | stop devupdate first | the deadline can fire before `plat_quit` starts (2.1); the server thread is the one that fires it |
| 59ac1917 | thread create retry 5 s | treats the symptom of threads left behind by a bad exit; adds 5 s at the next start |
| 6b0b24af | args file on the console | adds an SD write on the server thread before the game is woken, inside the deadline window |
| 4b7f2f17 | pause waits for gxback | correct for the clean pause; not for a missed pause or a second exit |

The pattern: **every fix added a timer or a wait to a structure that has several independent timers and no
owner.** Each new wait lengthens the normal exit; each new timer is one more killer. There was no invariant
such as "only one thread ends the process" or "the process never ends while a GPU or GSP operation is
outstanding", and no test that runs an exit 20 times in a row, so each fix was proven by one lucky run.

## 7. Design rules (the invariants)

1. **One owner.** Exactly one function ends the process: `plat_exit_run()` on the exit controller thread.
   Everything else *requests* an exit. The first request wins; later requests can only raise the severity
   (happy -> restart -> recovery), never start a second sequence.
2. **No raw end.** Nobody calls `svcExitProcess`, `exit()`, `aptExit()` or `svcTerminateProcess` on this
   process except the controller's final state. The crash guard, the devupdate deadline and the watchdog exit
   deadline become requests to the controller (or are deleted).
3. **No end with GPU work outstanding.** The process may end only after (a) every GPU-producing thread has
   acknowledged stop or has been fenced off (its GPU entry points return at once), (b) the GPU was proven idle by
   a bounded poll, or a GPU reset was done (when allowed, section 9), and (c) no thread of this process is
   inside a GSP call (an in-flight counter around every GSP call made on the exit path).
4. **Every wait is a poll against `svcGetSystemTick`** with an explicit bound, and a timeout advances the state
   machine exactly as success would, with the result "timeout" recorded and the sequence switched to the
   recovery flavour. No step waits for an interrupt, a vblank, a citro3d callback, an svc timer or a signal from
   a thread that may be stuck, without such a bound.
5. **Time in HOME, an applet or sleep is not counted** by any hang detector, deadline or budget (section 10).
6. **No SD write and no CPU cap on the critical path.** The core-1 limit goes back to the game value before the
   controller starts; `lastexit.txt` is written through a file handle opened at boot (section 12).
7. **Deterministic order, same for every path.** Paths differ only in the requested flavour and the final
   action (HOME, relaunch self with args, jump to another title).

## 8. The shutdown state machine

### 8.1 Pieces

- `port3ds/plat/exitctl.c` (new; keep the generic part game-agnostic so it can move to ctr-devkit later):
  - `plat_exit_request(reason, flavour, target)` - any thread, any context, lock-free (atomic CAS on one word).
    `reason`: HOME_EXIT, POWER_OFF, APT_EXIT, REBOOT_GAME, OPTIONS_RELAUNCH, CHAINLOAD, DEVUPDATE_RESTART,
    DEVUPDATE_PUSH, DEVUPDATE_LAUNCH, DEVUPDATE_REBOOT, SUPERVISOR, CRASH, FATAL, WATCHDOG, RECOVERY_EXIT,
    BOOT_ERROR. `flavour`: HAPPY (only HOME_EXIT, POWER_OFF, APT_EXIT, BOOT_ERROR) or RESTART or RECOVERY.
    `target`: none, self with args (copied into a static buffer at request time), title id.
  - The exit controller thread: created at boot, core 0, priority 0x18 (above every app thread on core 0, so it
    runs even when the game thread spins), 16 KiB stack, waits on one `LightEvent` with a 100 ms timeout loop
    (it also polls the request word, so a lost signal costs 100 ms, not a hang). It owns the whole sequence.
  - Per-thread stop protocol: every thread the port creates registers `{name, stop flag, ack flag, gpu_producer,
    handle}` in the existing thread registry (plat/thread_reg.c). Stop = set flag, signal its event; ack = the
    thread sets `ack` and returns. Joins are `svcWaitSynchronization(handle, bound)`.
  - A global `gpu_closed` flag checked at the top of every GPU entry point (record, submit, fence wait, GX
    call in gx_split decode, vblank pacing, `gspWaitForVBlank` users). Once set, those functions return at
    once. This is how a thread that does not ack is fenced off from the GPU.
- `port3ds/plat/gpuown.c` (new): the one GPU-ownership state (section 10).

### 8.2 States and budgets (budgets are in owned time; total hard bound 7 s)

| # | state | does | bound | on timeout |
|---|---|---|---|---|
| E0 | REQUESTED | record reason/flavour/target, requester thread, uptime, ownership; write lastexit header | - | - |
| E1 | DISARM | stop every other killer: devupdate deadline off, crash guard off, watchdog into "exit" mode (it only reports), supervisor heartbeat flag EXITING; core-1 limit back to the game value; audio output stopped (ndsp channels paused, mixer thread told to sleep) | 50 ms | go on |
| E2 | STOP_GAME | ask the game thread to park at its next frame end (the existing frame-hook pause point, after `plat_gpu_sync`); if the requester *is* the game thread, it parks itself now and the controller continues | 1500 ms | flavour = RECOVERY; game thread is left parked or running, fenced by `gpu_closed` later |
| E3 | STOP_PRODUCERS | OS host threads cancelled (`host_threads_stop`, 300 ms total, not per thread); gx_split: `s_dec_quit`, decode thread drains the ring and acks (it already exits when the ring is empty, gx_split.c:1078); render thread finishes its current record and acks; card/ARQ/alarm/job/disc stop | 1500 ms total | RECOVERY; set `gpu_closed` |
| E4 | SET gpu_closed | from here no app thread starts a new GPU or GSP call; vblank thread stopped (bounded 300 ms) | 300 ms | RECOVERY |
| E5 | GPU_IDLE | poll: GX queue not running (`gxCmdQueueWait(NULL, 0)` style, no blocking wait) and `s_gpu_done_seq == s_gpu_submitted_seq`, every 2 ms against the tick | 500 ms HAPPY, 300 ms others | RECOVERY |
| E6 | GPU_RESET | only when allowed (section 9): `GSPGPU_ResetGpuCore` on a helper; the controller polls its done flag | 300 ms | record "gsp no answer"; go on (section 9.4) |
| E7 | GSP_RELEASE | idle and not reset: `C3D_Fini` + `gfxExit` on a helper; otherwise `GX_BindQueue(NULL)`, no `C3D_Fini` (its queue wait cannot end on a reset or hung GPU), then `gfxExit`. In-flight GSP call counter must reach 0 | 800 ms | record; go on to E8 only when the counter is 0, else wait the remainder of the hard bound (section 9.4) |
| E8 | SERVICES | ndsp exit, devupdate listener close + socExit + amExit (no thread joins needed: the server thread checks `gpu_closed`/exit flag and is never inside GSP), SD worker: flush with 500 ms bound, log: final flush to the RAM ring only | 700 ms | go on |
| E9 | FINAL | write lastexit (pre-opened handle), set the chainloader and args here and only here (`aptSetChainloader*`), `aptExit()`, then `svcExitProcess()` | aptExit 1500 ms (a watchdog of the controller's own: if `aptExit` has not returned, `svcExitProcess` - safe now, the GPU is idle or reset and released) | - |

Notes:
- Any flavour except RECOVERY with a proven idle GPU never resets it (policy change, section 9.1). Every other case
  resets it (owner decision 2026-12-04), subject to the two guards in section 9.
- Diagnosis: every record line also goes to the live log ("exit: ..."), the live log queue is drained to the card and
  the socket before each `lastexit.txt` write, and `lastexit.txt` is written (FS_WRITE_FLUSH) after every state E1 to E7,
  and before and after the reset ("E6 reset begin" is the last line when the reset kills the console).
- A step that times out switches the flavour to RECOVERY, which adds the reset in E6 even on a happy path.
- Waits that can wait on an event (thread ack, helper done) use `LightEvent_WaitTimeout` in 10-50 ms slices
  *and* check the tick; a signal that never comes costs the slice, not the exit.
- The game thread's own call (`plat_quit` from the Options menu, Reboot Game, `vi.c:607`) becomes
  `plat_exit_request(...)` followed by `plat_exit_park_self()`: the game thread parks (it is now "stopped") and
  the controller runs E1-E9. No exit work runs on the game thread, so a stuck game-side lock cannot stall it.

### 8.3 What changes per component

- **devupdate (libs/ctr-devkit/devupdate/devupdate.c)**: delete `s_relaunch_deadline` and its check
  (:511, :1128-1132). `hand_over` stores the next target and args, replies to the PC, then calls the app's
  `on_relaunch`, which only calls `plat_exit_request(DEVUPDATE_RESTART, RESTART, self+args)`. `emu_write_args`
  moves to E9 (or is dropped on the console in favour of the deliver arg plus a RAM copy written with the
  lastexit handle). `recovery_exit` becomes a request too; the library keeps a generic `on_exit_request` callback
  for other apps. The server sleeps after a relaunch request; it never ends the process.
- **devupdate glue (port3ds/plat/devupdate.c)**: `on_begin` no longer lowers the core-1 limit for a restart
  (only for a push, and only while bytes flow); `on_relaunch` no longer arms a crash guard.
- **crash library (libs/ctr-devkit/crash/crash.c)**: `crash_exit_process`, the guard thread and the watchdog's
  exit deadline call the app's exit hook `on_exit_request(RECOVERY)` instead of `svcExitProcess`. The guard
  keeps one last-resort role: if the controller has not reached E9 by the hard bound + 3 s (10 s), it calls the
  controller's `plat_exit_terminal()` (E6 gated reset with a 300 ms bound, `gfxExit` on a helper with a 300 ms
  bound, `aptExit`, `svcExitProcess`), never a bare `svcExitProcess`. The crash screen's "START to exit" is a
  request.
- **gpu.c**: `plat_gpu_exit_release`, `gpu_shutdown` and `gpu_abort` fold into E4-E7. No second helper while a
  first is in citro3d. `gpu_fence_wait` gets a hard bound (3 s owned time) in every render phase and checks
  `gpu_closed`.
- **gx_split.c**: `gx_split_stop` uses the E3 budget (not 10 s); `wait_pos` returns (no fatal) when an exit is
  in progress; the decode thread checks `gpu_closed` before each event.
- **supervisor**: before `sv_terminate`, send the game an "exit" request through the existing link and wait
  up to 10 s for the process to end; PM terminate after that; `svcTerminateProcess` only after a further 10 s,
  logged as "forced". Its stale-heartbeat timer ignores time while the game reports "suspended" (section 10).
- **boot.c**: `plat_quit`, `plat_shutdown`, `plat_user_error` and `message_screen` become requests; `qx()`
  disappears (E-states write the record).

## 9. GPU reset policy

### 9.1 When

- **Policy change 2026-12-04 (first console gate, build #1269; FLAGGED FOR THE OWNER):** the reset runs only when E5 did
  NOT prove the GPU idle, or the flavour is RECOVERY. A RESTART flavour (devupdate restart, Reboot Game, Options
  relaunch, chainload) with a proven idle GPU skips the reset, like a happy exit, and E7 then does `C3D_Fini` + `gfxExit`.
  Reasoning: the reset exists to clear a GPU that may still run or hang; an idle GPU, proven by E5 (queue idle, every
  record done, render thread stopped), has nothing to clear. The old exit path that worked on the console (build #1257)
  never reset a healthy GPU; the new controller did, and the console died right after `on_relaunch` (the log has no
  line after it; whole system unreachable). `GSPGPU_ResetGpuCore` on a healthy GPU is the only new step on that path.
  The owner rule "reset in recovery/restart/any other path, but not when not safe" is kept for every path where the
  GPU is not proven idle, and for all recovery flavours; "not safe" now also covers "not needed and not proven harmless".
  Reverting is the one condition in `exitctl.c` (E6, `idle && s_flavour != PLAT_EXIT_RECOVERY`).
- **Policy change 2026-12-05 (console evidence):** the reset decision comes from E5 alone, for every flavour. Every exit
  whose E6 called `GSPGPU_ResetGpuCore` (hang exits, crash recovery, a RECOVERY flavour made by an E2/E3/E4 timeout while
  the GPU was proven idle) left the next process with a GPU that passed the start-up probe but never finished the first
  frame (fence seq 1 never done), and the next process's own reset (rc 0) did not recover it; only a power cycle did
  (also 3dbrew-level fact in CTR_DEVKIT_PLAN: a reset "returned 0 and changed nothing"). Why the call itself leaves the GPU
  unusable is not known (no console access; GSP state after the call is not observable from the app). So: idle -> never
  reset (every flavour); not idle -> E5 waits 700 ms (was 300) for the GPU to drain, and if the done sequence moved in
  the last 250 ms the GPU is slow, not hung: no reset. Only a GPU that did not move is reset (it is hung anyway, and
  then the reset can not make it worse). Hang exits use the RESTART flavour; timeouts still raise it. The last-resort
  terminal path still resets (the controller itself is stuck).
- Left threads: when the game thread is not parked at E3 (crash, hang, E2 timeout), E3 opens the GPU fences first
  (as for a suspended exit) so gxback and the render thread leave their fence waits; gxback drops the rest of its ring
  once the GPU is closed (stop flag value 2). E3/E4 lines name every left thread (gxback, render, gpprof, ...).
- Was: **Never** on the happy exit (user closes to HOME, power off, APT exit) when E5 reached idle.
- Was: **Always** (subject to 9.2) on: devupdate restart, relaunch, push, reboot; Reboot Game; Options relaunch;
  chainload to self or another title; supervisor terminate or relaunch; crash, fatal, watchdog; recovery-mode
  exit; any step timeout on any path (it switches the flavour to RECOVERY).

### 9.2 The two guards (checked at the reset site, inside E6 and in `plat_exit_terminal`)

1. **This process owns the GPU**: `gpuown_state() == OWNED` *and* `gspHasGpuRight()` (libctru gspgpu.h:122).
   Not during HOME, an applet (error display, software keyboard, mii selector...), the power menu, sleep, or
   the sleep transition (the GPU may be powered down). When the state is not OWNED the exit does no reset and no
   GPU wait at all: the system already took the GPU, and the app's command lists were drained by the APT hook
   (gpu.c:9992 `apt_hook_first` waits for the render thread and the native queue before suspend).
2. **The reset call is bounded**: `GSPGPU_ResetGpuCore` runs on a helper thread (priority 0x19, core 0 or 2);
   the controller polls its done flag for 300 ms. A reset that does not return means GSP itself is stuck.

### 9.3 What the reset touches, and what it does not

From the code and 3dbrew (the libctru and citro3d sources are not in this tree, only headers under
`/opt/devkitpro`; statements marked "unverified" must be checked on the console before relying on them):

- `GSPGPU_ResetGpuCore` resets the PICA200 core: command processor, geometry and fragment pipeline. A command
  list, memory fill (PSC0/PSC1), display transfer (PPF) or texture copy in progress is aborted **without its
  completion interrupt** (unverified for PSC/PPF). libctru's GX queue waits for that interrupt forever, which
  is why `gpureset_core` (libs/ctr-devkit/gpureset/gpureset.c:24) calls `gxCmdQueueInterrupt` itself.
- It does not clear VRAM or FCRAM, so framebuffer contents stay. It is not known to reset the LCD/PDC
  (display controller) configuration (unverified); the HOME Menu sets its own framebuffer formats and addresses
  and builds its own PICA state from scratch when it takes the GPU right, so it does not depend on the app's
  PICA registers.
- Harm on a healthy, idle GPU: none known from the code. Possible effects: the last display transfer of the
  app's final frame may be cut, so one stale or partly written frame may show until HOME redraws (cosmetic). No
  real harm was found. Real harm is only possible without guard 1 (resetting under the HOME Menu's own command
  list would hang HOME) or with GPU producers still running (a race with the render thread); E3/E4 exclude the
  second.
- `gpureset_core`'s synthetic `gxCmdQueueInterrupt` runs on the calling thread and races with libctru's GSP
  event thread, which calls the same function. On the exit path it is not needed: E7 unbinds the queue
  (`GX_BindQueue(NULL)`) and nobody waits on it again. Keep the synthetic interrupt only for the in-game hang
  recovery, and there only after the render thread is parked.

### 9.4 If GSP does not answer

The reset helper or `gfxExit` helper did not return within its bound. The process must not end while one of its
threads is inside a GSP call that may be using the GPU right (rule 3). The controller waits until the hard
bound (7 s from E0). If the call still has not returned, GSP itself is hung; nothing the app does can make the
GPU usable again. The controller then records `gsp: no answer` in lastexit and does E9 anyway (aptExit, then
svcExitProcess). This is the only remaining case where the console can be lost, and it is no longer caused by
the app's own exit.

## 10. GPU ownership and HOME/sleep (normal scenarios, never a reset)

### 10.1 One state

`gpuown.c` keeps `OWNED`, `RELEASED` (suspend: HOME, applet, power menu), `SLEEPING`, `CLOSED` (after E7).
It is set from one APT hook registered first (`APTHOOK_ONSUSPEND` -> RELEASED, `ONSLEEP` -> SLEEPING,
`ONRESTORE`/`ONWAKEUP` -> OWNED after citro3d's restore hook, `ONEXIT` -> exit request with the current state).
It also provides `owned_ms()`: a clock that does not advance while the state is not OWNED. gpu.c's
`s_apt_hold`, crash.c's `s_apt_sleep`, devupdate's `s_paused`/`s_sleeping` and boot.c's limit hook read this
module instead of their own hooks.

### 10.2 Audit: places that can mistake HOME/sleep for a hang, or reset while not owning

| # | where | today | fix |
|---|---|---|---|
| H1 | devupdate deadline, devupdate.c:1128 | checked before the `s_paused` test (:1142), plain ticks: fires during HOME/sleep and ends the process | removed (8.3) |
| H2 | crash guard, crash.c:127-141 | plain uptime; an armed guard ("relaunch" 15 s, "exit" 12 s, "crash report" 15 s) fires during sleep | owned time; terminal path only |
| H3 | `exit_release_main`, gpu.c:10666 | resets when the GX queue is not idle, no ownership check (power off from HOME, exit request while suspended) | guard 1 |
| H4 | `gpu_fence_wait`, gpu.c:294-323 | 2 s timeouts on wall time; a fence pending at suspend can be reported as overdue on resume (only the phase test protects it) | owned time; bound in every phase |
| H5 | `wait_idle` reset, gpu.c:671 | checks `s_apt_hold` (good) but the 3 s timer counts suspend time | owned time |
| H6 | gx_split `wait_pos`, gx_split.c:1184-1194 | 60 x 50 ms on wall time, then fatal | owned time; no fatal during exit |
| H7 | crash watchdog, crash.c:1090-1103 | treats `!aptIsActive()`, sleep, and a >3.5 s wake gap as suspend (good); its exit/report deadlines (`s_deadline_ms`) are wall time | owned time for deadlines |
| H8 | devupdate pause, plat/devupdate.c:161 | 120 x 2 s wall time, then the game resumes by itself | owned time |
| H9 | supervisor heartbeat, supervisor/wd.c:573 | stale = no heartbeat change; the game sends none while suspended, so a long HOME visit looks stale | the heartbeat flags SUSPENDED (sent by the hook) and the module does not count that time |
| H10 | cpu limit hook, boot.c:183-198 | sets 30 % on suspend/sleep, restores on resume; an exit from HOME keeps 30 % through the exit | E1 restores the game value |
| H11 | `apt_hook_first` waits 4 s for the render thread, gpu.c:10014 | bounded (good); a timeout logs and goes on with a frame possibly in flight | on timeout set `gpu_closed` and request a RECOVERY exit only if the state is still OWNED after resume |

## 11. Timers, events and interrupts the exit/recovery code depends on

| where | depends on | can it fail to fire after a GPU hang or in HOME/sleep | replacement |
|---|---|---|---|
| gpu.c:10650 `gx_idle_wait` | libctru GX queue `isRunning`, cleared by the P3D/PPF/PSC interrupt | yes (hung PICA: never) | E5 tick poll, timeout -> reset |
| gpu.c:10744 `C3D_Fini` | `C3Di_WaitAndClearQueue(-1)`: GX interrupts | yes, unbounded | not called unless E5 proved idle |
| gpu.c:10759 `gpu_shutdown` busy wait | `s_done` from the render thread | thread may be stuck | E3 ack + tick bound |
| gpu.c:10768-10769 `wait_idle`, `ns_shutdown_wait` | render thread signal; native queue interrupts | yes | folded into E5 |
| gpu.c:10669-10673 park wait after reset | "the render thread wakes at the next GSP event" (vblank) | yes (vblank events stop with the GPU released or asleep) | `gpu_closed` makes the thread return at its next check; the controller does not wait for it beyond E3 |
| gpu.c:10713 exit-release done flag | a helper thread being scheduled | helper at 0x30 on core -2 may not run | helper priority above producers; controller checks its own tick bound and rule 3 |
| gpureset.c:27 synthetic `gxCmdQueueInterrupt` | none (called directly), but races the GSP event thread | race, not a missed event | exit: not used (9.3) |
| gpureset.c:54 probe | P3D interrupt of the probe list | yes | bounded already (200/400 ms); not needed on exit: E9 follows the reset, the next start runs `gpureset_startup` |
| gpu.c:304 fence wait | `s_fence_ev`, signalled from the P3D callback | yes | owned-time bound, every phase |
| gx_split.c:1143, :1185 | `s_ev_work`, `s_ev_done` between game and decode threads | decode thread may be stuck | 50/200 ms slices already; add the E3 bound and the exit check |
| plat/devupdate.c:162 | `s_resume` from the server thread | server may be stalled (2.1) | the controller, not the server, wakes the game thread for an exit |
| crash.c:127 guard, crash.c:1037 watchdog | `svcSleepThread` on their own threads (core 1, 0x1A) | they run, but core 1 is capped | they only request; the controller is on core 0 |
| sdio.c:563 flush | worker on core 1 at 0x3E | starved under the cap | E1 restores the cap; E8 bound 500 ms |
| libctru `aptExit` | APT/NS replies | NS may be busy | E9 own bound, then `svcExitProcess` (safe: GPU idle or reset and released) |

Test for this section (Azahar): `gpuhangtest` with interrupts held back (the existing switch hangs the PICA so
no P3D comes) plus `exittest=restart`: the exit must reach E9 within the 7 s hard bound, lastexit must show E5
timeout, E6 reset done (Azahar's reset is likely a no-op, so the test proves the sequencing, not the hardware),
E7 without `C3D_Fini`.

## 12. lastexit.txt

Opened at boot with `FSUSER_OpenFile` (direct FS, not stdio), kept open, written with `FSFILE_Write` at offset 0
and `FSFILE_SetSize`, three times only: after E0, after E7, and in E9. One line per state:

```
exit #<n> build <build> reason <reason> flavour <HAPPY|RESTART|RECOVERY> by <thread> uptime <ms> own <OWNED|...>
cpu <limit before>/<after E1>
E1 disarm ok 2 ms
E2 stop_game ok 18 ms (parked at frame 2052)
E3 producers ok 41 ms (gxback ok, render ok, os 3/3, card ok) | timeout 1500 ms (left: gxback)
E4 gpu_closed 43 ms (vblank ok)
E5 gpu_idle ok 2 ms (done 2052 = submitted 2052) | timeout 300 ms (done 2050 submitted 2052)
E6 reset skipped (RESTART, GPU proven idle) | done rc 00000000 in 4 ms | skipped (not owned: RELEASED) | no answer 300 ms
E7 gsp ok 22 ms (c3d_fini yes, gfxExit ok, in-flight 0)
E8 services ok 60 ms (ndsp ok, soc ok, am ok, sd flushed)
E9 chainload self args 212 bytes | home | title 0004000000123400
total 191 ms
```

The next boot logs it (plat/devupdate.c:453-463 already does this) and the test tools parse it. A boot that
finds a record without an `E9` line logs `lastexit: incomplete, last state <Ex>`.

For the 12-13 s stall (RC3), until the design lands: one log line with the elapsed ms after each call in
`hand_over` (`on_ready`, reply, `status`, `prepare_relaunch`/`emu_write_args`, `aptSetChainloader*`,
`on_relaunch`) and after `qx("start")` in `plat_quit`.

## 13. Entry points: today and new

Every path below calls `plat_exit_request` and then the same E0-E9. "Blocks" lists what can hold it today.

| path | entry (file:line) | today | can block today | new |
|---|---|---|---|---|
| HOME Menu close / power off (APT exit) | vi.c:607, options_menu.c:555 (`aptMainLoop()` false -> `plat_shutdown`) | `plat_quit(0)` on the game thread | all of section 3 step 4; 30 % cap left on (H10) | request(APT_EXIT, HAPPY); game thread parks |
| Options "Exit"/chainload | menu.c:524-532 | save wait 10 s, `aptSetChainloader`, `plat_quit(0)` | save wait + step 4 | request(CHAINLOAD, RESTART, title) |
| Options relaunch | menu.c:727 -> plat/devupdate.c:104 `plat_relaunch` | `plat_quit(1)` | step 4 | request(OPTIONS_RELAUNCH, RESTART, self+args) |
| Reboot Game (OSResetSystem) | os.c:307 | `plat_quit(1)` on a game thread (may be an OS thread, not main) | step 4; `host_threads_stop` skips the caller only | request(REBOOT_GAME, RESTART, self+args) |
| devupdate restart / push / launch | devupdate.c:1084-1097 -> `hand_over` :458 | section 3 steps 1-7 | 2.1, 2.2 | request from `on_relaunch` |
| devupdate reboot | devupdate.c:974-1008 | `NS_RebootToTitle`, then `APT_HardwareResetAsync` after 15 s | NS on a hung GPU | request(DEVUPDATE_REBOOT, RECOVERY); E9 calls `NS_RebootToTitle` instead of aptExit (the GPU is reset and released first) |
| devupdate deadline | devupdate.c:1128 | `recovery_exit(true)` | races step 4 | deleted |
| recovery-mode exit | devupdate.c:486 `recovery_exit` -> plat/devupdate.c:327 | `crash_recovery_exit` -> `crash_exit_process` | claim lost -> parks forever (2.1) | request(RECOVERY_EXIT, RECOVERY) |
| supervisor terminate / relaunch | supervisor/actions.c:71-93, wd.c:395 | PM terminate, `svcTerminateProcess` after 1 s; `NS_RebootToTitle` | force end with GPU busy | link "exit" request, wait 10 s, PM, force only after 20 s and logged |
| crash (exception) | crash.c:833, :836, :941 | report, screen, wait, `crash_exit_process` | EXIT hooks race other exits | screen then request(CRASH, RECOVERY) |
| fatal | plat/crash.c:65 -> crash path | same as crash | same | request(FATAL, RECOVERY) |
| watchdog | crash.c:1052, :1082, :1135 | report or `crash_exit_process` | raw end | request(WATCHDOG, RECOVERY) |
| crash guard | crash.c:127-141 | raw `svcExitProcess` | GPU in flight | `plat_exit_terminal` (8.3) |
| boot errors | boot.c:494-505 `plat_user_error`, boot.c:472 `message_screen` | gfx init, START wait, `exit(0)` | none major | request(BOOT_ERROR, HAPPY) after the START wait |
| gpuprobe / calib | gpuprobe_mode.c:1603, calib_mode.c:1572 | `plat_quit(0)` without a game GPU | probe lists may be in flight (tex2_1202, next_1203) | request(..., RESTART): they always reset (guarded) |
| devupdate.c:297 `devupdate_relaunch` | library helper | `exit(0)` | as step 4 | calls the app's `on_exit_request` |

## 14. Acceptance gate (every build, before any console session)

Azahar, automated (tools/port3ds/run_azahar.py + devupdate_azahar.py; fast boot, seed=1, direct map boot,
short runs), each loop N = 20, lastexit.txt checked after every iteration:

1. devupdate restart (with args; check the args arrived).
2. devupdate push of the same CIA ("already installed" path) then restart.
3. Reboot Game (a test switch `exittest=reboot:F` calls OSResetSystem at frame F).
4. Options relaunch (`exittest=relaunch:F`).
5. Exit to HOME (`exittest=home:F`, then the harness starts the title again).
6. Crash (`crashtest`) -> recovery -> restart from the PC.
7. Watchdog (a stall switch) -> recovery -> restart.
8. GPU hang without interrupts (`gpuhangtest`) -> exit within the bound (section 11).
9. Each of 1-3 with gxsplit=0 and gxsplit=1.

Pass for each iteration: the process ended and the next boot line appeared within 15 s; lastexit has E9; total
under 7 s (under 1.5 s on the happy path); no `timeout` in E2-E8 except in test 8; no "left running";
`thread create retry` never logged at the next start; the next start's `gpu: start-up check` answered.

Console (after Azahar passes; short runs; standing unattended rules apply): N = 10 devupdate restarts in a
loop, 3 Reboot Game, 1 HOME close and start from HOME; then during gameplay: HOME and back 5 times, close the
lid and wake 3 times, open the power menu and cancel once. Pass: no reset logged for HOME/sleep/power menu, no
hang report, no watchdog entry, fps back to the pre-test value within 2 s of resume, every exit as above.

## 15. Implementation order for the coder

1. `gpuown.c` and `owned_ms()`; switch H1-H11 timers to it (no behaviour change on the happy path).
2. `exitctl.c` with E0-E9 and lastexit through the boot-time handle; `plat_quit` becomes a request +
   park; gpu.c exit functions folded into E4-E7; `gpu_closed` checks.
3. Remove the devupdate deadline, the raw guard end and the watchdog's direct exit; route crash/recovery
   exits into the controller; `plat_exit_terminal` as the last resort.
4. gx_split and fence-wait bounds; supervisor terminate order.
5. Stress test tooling and the gate (section 14); then the instrumented console run.

## 16. Enforcement: all exits go through the one controller (owner rule, 2026-12-04)

Every existing and every future exit path calls `plat_exit_request` (or `plat_exit_now` from the game thread). Nothing
else ends the process, resets the GPU, tears down GSP or starts a system transition.

- **The rule.** Outside the exit controller (`port3ds/plat/exitctl.c`) no file calls: `svcExitProcess`, `exit()`,
  `_exit()`, `abort()`, `aptExit`, `svcTerminateProcess`, `PMAPP_TerminateTitle`, `NS_RebootToTitle`,
  `APT_HardwareResetAsync`, `PTMSYSM_RebootAsync`, `PTMSYSM_ShutdownAsync`, `svcKernelSetState`, `aptSetChainloader*`,
  `APT_PrepareToDoApplicationJump`, `APT_DoApplicationJump`, `GSPGPU_ResetGpuCore`, the port's reset wrapper
  `gpureset_core`, `gspExit`, `C3D_Fini` or `gfxExit`.
- **The check.** `tools/port3ds/lint_sanity.py`, rule `exitprim` (it runs with the other lint rules; `--self-test` covers
  it). A hit that is not in `lint_sanity_baseline.txt` fails the lint. The baseline holds no `exitprim` entry.
- **The allow-list** (only these call the primitives): `port3ds/plat/exitctl.c` (the controller); the functions named
  `exitgpu_*` in `port3ds/plat/gpu.c` (the controller's GPU steps: close, idle poll, guarded reset, release, and the
  in-game hang reset); `libs/ctr-devkit/crash/exitprims.c` and `libs/ctr-devkit/devupdate/exitprims.c` (the libraries'
  fallbacks for an app without a controller, and the chainloader, reboot and hardware-reset calls the controller makes in
  its last state); `libs/ctr-devkit/gpureset/gpureset.c` (provides the reset primitive; its callers are linted); and
  `pm_end` in `libs/ctr-devkit/supervisor/client.c` (ends the supervisor module, another process). The supervisor
  module itself (`libs/ctr-devkit/supervisor/`, a separate process) is not linted. The dev tool modes (`gpuprobe_mode.c`,
  `calib_mode.c`) are skipped by the lint as before; their last call is `plat_exit_now(TOOL_MODE, RESTART)`.
- **Who may only request.** The crash handler (`CrashConfig.on_exit_request`), the watchdog and the guard
  (`on_guard_expired` goes to `plat_exit_terminal`), devupdate (`on_relaunch`, `on_recovery_exit`, `on_exit_request`),
  recovery mode, the supervisor client link and the Options menu. A request can only raise the severity (HAPPY, RESTART,
  RECOVERY); it never starts a second sequence.
- **A new exit path:** call `plat_exit_request(reason, flavour, target, ...)`. Add a reason to `PlatExitReason` when none
  fits. Do not add a file to the allow-list without the owner's agreement.

### 16.1 What was built (first implementation)

Controller thread and states E0-E9 (`exitctl.c`), the record through a boot-time FS handle, GPU ownership and the owned
clock (`gpuown.c`), the GPU steps (`exitgpu_*`), the crash and devupdate library changes (section 8.3), `exittest=` in
Debug mode (`home`, `reboot`, `relaunch` at a frame) and the stress test (`tools/port3ds/exit_stress.py`). Not done in
this pass: the supervisor terminate order and its heartbeat flag (another change owns `libs/ctr-devkit/supervisor`; the
call site for the suspend flag is `gpuown.c`, marked TODO), the H5/H9-H11 timers (listed in 10.2), and the `gpuhangtest`
exit sequencing test on Azahar.

### 16.2 The Azahar gate as built, and what Azahar cannot show

`tools/port3ds/exit_stress.py [--paths P,...] [-n N] [--gxsplit 0|1]` runs N iterations per path (default 20, the gate) and
judges `sdmc:/3ds/ttyd/lastexit.txt` after each one, then boots again (run B: the next start must log the previous record
with an E9, no thread-create retry, a start-up check that answered, and for `restart` the launch arguments). Paths:
`home` (`exittest=home:F`), `reboot` (`exittest=reboot:F`), `relaunch` (`exittest=relaunch:F`), `restart` (a devupdate
restart from the PC), `crash` (`crashtest=fatal`, recovery, restart from the PC), `watchdog` (`crashtest=hang wdog=3`,
recovery, restart), `gpuhang` (`gpuhangtest=F wdog=3`: the render thread never gets its GPU answer, the watchdog fires,
recovery, restart). Not covered in Azahar: a devupdate PUSH of the same CIA ("already installed", needs the AM install of
a running title), the supervisor paths, HOME, sleep and the power menu (no APT suspend in Azahar), and what the GPU does
after a reset (Azahar's reset is a no-op: the runs prove the sequencing, not the hardware). The console gate is
`tools/port3ds/console_session/exitgate.json` (10 restarts, 3 Reboot Game, 1 HOME close without any push after the first
install; HOME x5, lid x3 and the power menu are owner-manual prompts).

Azahar's guest clock runs faster than the wall clock, so the args file of a long run reads as "from the future" at the next
boot and is ignored; the harness checks that E9 wrote the file (`ctrdk-launch-args.txt`) for the paths that run long.
