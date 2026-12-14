# Plan: `ctr-devkit`, reusable developer tools for any 3DS homebrew

Status: planned 2026-11-22. Owner's decisions:
- MIT licence.
- Built in this repository as a self-contained folder (`libs/ctr-devkit/`) and moved to its own repository once proven. **Done 2026-12-08:** the kit is its own repository (https://github.com/SilentMystification/ctr-devkit, MIT, history kept) and `libs/ctr-devkit` is a git submodule of it. Changes to the kit are committed and pushed in the kit repository, then the submodule pointer is committed here. How this repository uses it: `docs/CTR_DEVKIT.md`.
- libctru only: no dependency on TTYD or on the port's `plat/` layer.

One small family of modules that work alone or together. An app links only the modules it wants.

| Module | What | Plan |
|---|---|---|
| `crash` | Crash and hang handler: report, crash screen, thread dump, `svcBreak` capture | this file |
| `devupdate` | Over-the-air CIA install and relaunch; recovery mode after a crash | [DEVUPDATE_PLAN.md](DEVUPDATE_PLAN.md), whose library moves to `libs/ctr-devkit/devupdate/` |
| PC tools | `crash_report.py`, `devupdate.py`, `fbi_install.py`, `pc_sample.py` (sampling profiler), `hw_harness.py` | moved from `tools/port3ds/` once generic |

## `crash` module

Source: today's `port3ds/plat/crash.c` (624 lines, commit 8591dbb), which is already game-agnostic in behaviour. What ties it to our platform layer, with the replacement for each:

| Today (`plat_*`) | In the library |
|---|---|
| `plat_crash_line`, `crash.txt` writing, `plat_log_crash_close`, `plat_console_trylock` | **Sinks:** the library writes the report to a callback the app provides (a log line sink), plus an optional file path it writes itself with plain `FILE*` and no heap. The app wires its live log or other channels to the line sink |
| `plat_build_string`, `plat_set_map_name`, `plat_set_phase`, `plat_qtm_available`, game frame | **An app-info callback** that fills a small struct (build, scene name, frame, free text lines). TTYD reports its map and phase there |
| `plat_switch_int` / `plat_switch_value` (`crashtest`, `crashwait`, `wdog`) | **Config fields** in `CrashConfig`; the app reads its own switches and fills them |
| `plat_crash_gpu_down` / `plat_set_gpu_abort`, `plat_set_audio_abort`, `plat_cpu_limit_restore` | **Shutdown hooks** registered by the app and run in order before the crash screen and before exit |
| `plat_thread_register`, `plat_stack_register`, `plat_crash_install_thread` | **The library's own thread registry:** `crash_thread_register(name)` called at each thread's entry; it installs the handler for that thread and records its handle and stack bounds |
| `plat_wd_progress`, `plat_wd_hold`, `plat_wd_quiesce`, `plat_wd_counter` | **The library's watchdog API:** `crash_wd_progress()`, `crash_wd_hold(bool)`, `crash_wd_quiesce()` |
| `plat_exit_process`, `plat_fatal` | `crash_fatal(fmt, ...)` and the exit path inside the library. The app keeps its own `plat_fatal` as a one-line wrapper |
| `plat_uptime_ms` | `svcGetSystemTick` directly |

API sketch:
```c
typedef struct {
    const char* report_path;          /* e.g. "sdmc:/3ds/app/crash.txt"; NULL = none */
    void (*line_sink)(const char* line, void* user);
    void (*app_info)(CrashAppInfo* out, void* user);
    int  watchdog_seconds;            /* 0 = off */
    int  screen_wait_seconds;         /* default 300 */
    bool wrap_svcbreak;               /* needs -Wl,--wrap=svcBreak at link time */
    void (*on_recovery)(const char* report, void* user); /* e.g. devupdate_enter_recovery; NULL = exit */
    void* user;
} CrashConfig;

void crash_init(const CrashConfig* cfg);
void crash_thread_register(const char* name);       /* call at each thread's entry */
void crash_add_shutdown_hook(void (*fn)(void* user), void* user, int order);
void crash_wd_progress(void);
void crash_wd_hold(bool hold);
void crash_wd_quiesce(void);
void crash_fatal(const char* fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
void crash_test(const char* kind);                  /* "segv", "fatal", "break", "hang" */
```

What it keeps from today:
- one report path for exceptions, fatals, the watchdog and `svcBreak`;
- second-fault protection;
- report and exit deadlines enforced by the watchdog thread;
- the per-thread SVC 0x3B context dump;
- the crash screen on both displays;
- the CPU-limit restore as a shutdown hook.

**Report format.** It's line-based and versioned (`[CRASH] v1 ...`), so `crash_report.py` works for any app given that app's ELF. The build ID in the report selects the ELF.

## `devupdate` extras: `files` and `queue` (built 2026-11-22)

Owner request: no live scripting, but send input files to the console and queue several test runs, so a walk (a series of runs) goes by itself. Both are generic and live in `libs/ctr-devkit/devupdate/` (`files.c`, `queue.c`); TTYD only supplies glue (`port3ds/plat/devupdate.c`). Details and the manifest format are in `libs/ctr-devkit/README.md`.

- **`files`** (`put`, `get`, `ls`, `rm`): one app-chosen SD folder (`files_dir`, TTYD: `sdmc:/3ds/ttyd/queue/`), CRC32-checked uploads written to `<name>.part` and renamed on success. The bytes go through a store callback set (`DevUpdateStore`: write, append, rename, remove, mkdir, flush, read). The port passes one that queues onto its SD service on core 1; the default is stdio; recovery mode always uses stdio.
- **`files` read-only root** (`files_ro_dir`, TTYD: `sdmc:/3ds/ttyd/`): paths starting `@/` (`files get @/previous.log`, `files ls @/`) read the game's own folder with stdio on the server thread; put and rm answer `error 20 read-only`. `devupdate.py log [--prev] [-o FILE]` prints the last 200 lines of `latest.log`.
- **`queue`** (`add`, `list`, `clear`, `start`, `status`, plus `pull` on the PC): entries `{name, switches, padfile, until, frames, timeout_s, collect}` stored on the card. `start` relaunches the title for entry 1 (APT deliver arguments, as `restart`), each entry ends on its `until` pattern, frame count or timeout, logs `[QUEUE] entry N <name> done result ...`, appends a line to `results.txt` and relaunches for the next; after the last it logs `[QUEUE] done`. A crash is recorded by the recovery thread and the queue goes on. The run state travels in the launch arguments (`ctrdkq=N`), so a cold start never continues a queue.
- **Choices:** the console has no JSON parser (the PC turns the manifest into tab-separated lines) and no regex library (a small matcher: literals, classes, `* + ?`, anchors, top-level `|`).
- **Azahar** has no APT relaunch; `azahar-session start --supervise` emulates it (marker file, arguments in a file, a supervisor that starts the title again). What stays untestable there is whether APT keeps the deliver arguments across a self-relaunch on a real console, and the relaunch timing.
- **Walks are for milestones.** The owner wants console walks rarely; the TTYD tool `tools/port3ds/hw_walk.py` takes an explicit list only, prints the entry count and estimate first, and the docs say so.

## `devupdate` protocol, `--stage` and failure handling (2026-11-23)

Owner requirement: **no state of the running game may prevent an update.** Hardware finding that started this: build #465 refused every push with `error 17 write failed at ~8-9 KiB: e0e083f2 (install cancelled)` when the PC sent the incoming build's version text; without the sidecar the same CIA installed.

**Wire format (v1, little-endian).** A 64-byte header (`proto.h`: magic `CDU1`, version, command, flags, payload size, payload CRC32, argument length, title ID, 32-byte token), then `args_len` argument bytes, then the payload. Flags: bit 0 relaunch after the push, bit 1 jump to the pushed title, bit 2 `VERSION` (the argument area starts with one length byte and that many text characters, then the switch text), bit 3 `STAGE` (see below). The device decodes the header and the argument area in `proto.c`, plain C with no libctru, so `devupdate.py selftest` builds the very same file with gcc (`selftest_host.c`) and feeds it the packets the PC tool really builds (`request_prefix`): version text of length 0, 1, 14, 47 and a raw 255-byte length, with and without switches, with `--bad-crc`, with and without `--stage`. Each decoded field, and the offset where the payload starts, must match. The decoder keeps at most 47 characters of a longer text but always consumes all of it, so the bytes that follow are never shifted; a length byte that promises more than the area holds is flagged and the area is kept as switch text.

**What the framing review found.** The parse (old code: `devupdate.c` `handle_client`, the `FLAG_VERSION` block) and the PC's `push()` agree byte for byte (the self-test shows the payload offset exactly `64 + args_len`), so the version text itself does not shift the stream. What differed with a version text is the shape of the traffic: the first segment carries header and arguments together and the payload's recv sizes then follow the network's segmentation, so AM was fed writes of arbitrary, odd sizes and offsets right across the CIA header (the failures were at 8-9 KiB, where the 0x2020-byte CIA header ends). The device now fills a 64 KiB buffer before each AM write: every write is a whole chunk at a 64 KiB multiple, the last one short, whatever the network does. This is the fix for the pattern; it is not proven on the console (the cause is not reproducible off hardware), which is why the failure path below reports AM's code and stage, and why `--stage` exists.

**`--stage`.** `push --stage` sends flag bit 3. The device writes the CIA to `<files_dir>/stage.cia.part` through the app's store callbacks (TTYD: core 1's SD service), renames it to `stage.cia` after the CRC matches, flushes, reads the file back and checks the CRC again, and only then starts the AM install and feeds AM from the file in 64 KiB chunks. A slow or interrupted network can then not break AM's stream, and what AM sees is a plain local file. The staging file is removed afterwards (also after a failure). It needs `files_dir`; the app's `on_begin`/`on_resume` still bracket the whole push.

**Automatic fallback.** `push` (no flag) tries the direct install. If the console answers `error 5, 13, 14, 15, 17 or 18`, or the connection breaks, the PC waits 4 s (the console shows the error for 3 s, then resumes the game) and sends the same CIA with `--stage` once. `--no-stage-fallback` and `--bad-crc` never retry.

**Failure handling.** Every failed push replies `error <code> <what>: stage=<stage> at=<offset> rc=<hex> (install cancelled, old install kept)` and logs the same: `13` AM_StartCiaInstall (`stage=am-start`), `14`/`15`/`16` connection closed, receive timeout, sleep, `17` AM or store write (`am-write`, `am-write-staged`, `stage-receive`, `stage-create`, `stage-rename`, `stage-open`), `5` CRC (`crc`, `stage-receive`, `stage-verify`), `18` AM_FinishCiaInstall (`am-commit`). `rc` is AM's (or the store's) result code, for a CRC error the CRC received. Before AM_FinishCiaInstall the install is cancelled with AM_CancelCIAInstall, so the old install stays; the commit moves the handle to AM (libctru), so there is nothing to cancel afterwards; that a failed commit keeps the old title is AM's behaviour and is a hardware check item. The app is resumed (`on_resume`) and the PC may retry at once.

**Pause bounded, relaunch bounded.** `on_begin` (TTYD: `port3ds/plat/devupdate.c`) waits at most 2 s for the game thread to reach a frame boundary (`plat_frame_poll`, also polled inside the Options menu loop). Past that the update goes on with the game thread running, it holds at its next frame boundary, and the log line names what it was in: phase, map, Options menu open, save busy, stereo on, watchdog holds. `on_ready` waits for a card write only (up to 10 s); it no longer waits for the watchdog hold count, which the Options menu, a load and the pause itself all raise. After the install the library gives the process 8 s to end (the app's exit path through the game thread); if the game thread never reaches a frame boundary (a stuck load or loop), the server thread ends the process itself with the relaunch set (`recovery_exit(true)`). A failed or crashed state cannot hold an update: the recovery thread serves pushes with no pause at all.

## Steps

1. **Hardware check of today's handler:** `crashtest=segv` and `hang` on the console. This verifies SVC 0x3B and the real exception path before the code moves.
2. **Extract to `libs/ctr-devkit/crash/`,** with the replacements above. Nothing should change in behaviour for TTYD: the same report lines, the same screen. `port3ds/plat/crash.c` shrinks to glue: config, sinks, app info, shutdown hooks.
3. **Example app** `libs/ctr-devkit/examples/crash/`: a few lines of setup plus `crash_test` from buttons. It runs as a 3dsx and as a CIA.
4. **`devupdate`** follows DEVUPDATE_PLAN.md inside the same folder. The `on_recovery` hook connects the two.
5. **README** for the family: what each module does, the link flag for `svcBreak`, and the dev-only warning for `devupdate`.

**Done when:**
- TTYD's `crashtest` kinds behave exactly as before on Azahar and hardware, with the glue only;
- the example app builds standalone from `libs/ctr-devkit/` with only devkitPro installed.

## Supervisor (phase 1: design and skeleton, 2026-11-26)

**Owner goal.** The PC and the New 3DS stay unattended while the planner pushes CIA builds again and again. The console must never need a manual reboot. **Owner decisions:**
- a custom system module runs all the time, outside the game's process (development only, never in a release);
- no automatic rollback: a new build can always be pushed and launched, whatever the game's state (hung, crashed, ended, boot-looping, not running, at the HOME Menu);
- an optional ctr-devkit add-on (`libs/ctr-devkit/supervisor/`): an app opts in, and nothing breaks without it;
- installed and removed from the game's developer Select menu, through AM, not with FBI or PC steps;
- the supervisor can be updated remotely.

**Console fact (owner, 2026-11-26):** after a PICA hang, ending and relaunching the game does not reset the GPU. The next process hangs at its first frame.

### Facts

Sources: a Luma3DS master snapshot (13.x era: it has the plugin loader, the hb autoboot and the memory-mode override) at `~/Documents/GitHub/ftpd/_examples/Luma3DS-master`; libctru headers and `libctru.a` under `/opt/devkitpro`; the build in this repository. **V** = verified in that source or by a run here; **A** = assumed; **T** = test on the console. The console's Luma3DS version is not known here (Rosalina menu > System info): the facts hold for the version above.

| # | Fact | |
|---|---|---|
| F1 | PM launches any title through loader. For a `00040130` title, when the Luma3DS option "Enable loading external FIRMs and modules" is on, the loader first opens `/luma/sysmodules/<title ID>.cxi` from the SD card and uses it; otherwise the title comes from NAND (`loader.c` `RegisterProgram`, `patcher.c` `openSysmoduleCxi`). The title database is never checked. So a supervisor can be a NAND title (AM install) or an SD file (needs that option on) | V |
| F2 | Nothing in Luma3DS starts an extra system module at boot. Its `/luma/sysmodules/<name>.cxi` only replaces the 5 FIRM modules by name (`arm9 firm.c`). PM starts NS at boot with its dependencies (`pm launch.c` `autolaunchSysmodules`). Starting a module at boot would mean an ExHeader override of NS or of the HOME Menu (`/luma/titles/<tid>/exheader.bin`, it needs "game patching" and "external modules" on) that adds it as a dependency. If that dependency fails to load, NS or the HOME Menu does not start, so the console does not boot until a person changes the Luma config (SELECT at boot) or takes out the SD card | V (source), so this design does not use it |
| F3 | Launched with `PMAPP_LaunchTitle(..., 0)`, a module is not an application and not a dependency, so it runs until the console reboots: the app ending, crashing or being ended does not touch it. A launch of a title that already runs returns at once with success (`launch.c` `LaunchTitle`: `foundProcess`) | V (source) |
| F4 | PM panics (the console stops) when NATIVE_FIRM launches a `00040130` title whose low byte is not `02` (`launch.c`, `panic(4)`). The supervisor's title ID is `0004013000FD8A02` (RSF UniqueId `0xFD8A`, Category Base, Version 2, as Luma's `pm.rsf`). Checked in the built CIA and CXI | V (build) |
| F5 | Luma3DS's sm does not check the ExHeader service access list (`sm processes.c`: "Service access list checks removed"). Any process gets `pm:app`, `am:net`, `ns:s`, `ptm:sysm`, `soc:U`. But session counts still apply: `pm:app` has 4 sessions system-wide (`pm main.c`), Rosalina holds one all the time, so a client opens it only for one call | V |
| F6 | Luma3DS's kernel extension dispatches SVCs from its own table with no check of the process's SVC access mask (`k11_extension svcHandler.s`). `svcGetProcessInfo` type `0x10001` returns a process's title ID (`GetProcessInfo.c`). With `svcGetProcessList` and `svcOpenProcess`, any process sees whether the game runs | V (source); Azahar answers too (the app build reported `state=stopped`, so the calls succeeded there) |
| F7 | A thread with an exception handler in its TLS (libctru `threadOnException`) gets its own faults. Luma3DS shows its exception screen only when the handler is missing or invalid (`fatalExceptionHandlersMain.c` `isExceptionFatal`). The supervisor installs one on each thread, and the handler calls `svcExitProcess`. `svcBreak` from a process that is not debugged goes to Luma's own handler (`svc.c` `BreakHook`), so the module links with `--wrap=svcBreak`, and its wrapper ends the process | V (source); T (behaviour) |
| F8 | PM ends processes in two steps: notification `0x100`, then after the timeout `svcTerminateProcess` by force (`termination.c` `commitPendingTerminations`). Also at shutdown and reboot. So a hung game is ended by `PMAPP_TerminateTitle(tid, timeout)`, and a supervisor that does not answer `0x100` cannot hold up a reboot. On the app's end PM sends `0x110` to NS, the same path as an app that crashed | V (source); T (a game hung in the GPU wait ends) |
| F9 | Rosalina, a system module, uses `soc:U`. Its socket context comes from the SYSTEM region (`minisoc.c`, `MEMOP_REGION_SYSTEM`), it waits for `soc:U` to be registered, and it holds the NDM "infrastructure" exclusive state, so Wi-Fi does not change to StreetPass when the lid closes. `SOCU_Initialize` passes the caller's process ID, so each process has its own socket context: the game's socket context ending does not close the supervisor's sockets | V (source); A (independence); T |
| F10 | The supervisor's ExHeader has `MemoryType: Base` (2026-12-03, like every Luma3DS sysmodule; it was `System`), so its heap comes from the Base region. Its heap is fixed and small (0x31000 bytes). The 0x60000 socket context is not in it: `main.c` allocates it from the SYSTEM region with Luma's SVC 0xA2 (`svcControlMemoryEx`, as Rosalina's `minisoc.c`). libctru's default heap setup takes all free memory of the resource limit, which would starve the system | V (libctru `allocateHeaps.o` uses the resource limits; Rosalina source); T (the Base region has room for this process; SVC 0xA2 works from this module) |
| F11 | Reboot paths: Rosalina reboots with `APT_HardwareResetAsync()` with no `aptInit` (`menus.c`); libctru also has `PTMSYSM_RebootAsync` and `NS_RebootSystem`. `NS_RebootToTitle(mediatype, tid, memtype)` reboots straight into a title: NS writes the title into the deliver-argument block, which survives the warm reboot and is read again by Luma3DS (`arm9 deliver_arg.c`: the block at 0x20000000, CRC checked, title at +0x440, "run the title" flag at +0x460) | V (source and headers); T (`NS_RebootToTitle` from a module on Luma) |
| F12 | Launch arguments across a supervisor launch: `devupdate_launch_args()` reads `sdmc:/3ds/ctrdk-launch-args.txt` (prefix `ctrdk:`, deleted after reading) whenever APT has no deliver arguments, on a console too (`devupdate.c`). A module cannot set APT deliver arguments (no APT application state), so it writes that file, then launches the game | V (source) |
| F13 | `GSPGPU_ResetGpuCore` exists (libctru `gspgpu.h`). Whether GSP accepts it from a process that does not hold the GPU right, and whether it frees a stuck PICA, is not known | T |
| F14 | A warm reboot (any path in F11) resets the GPU with the rest of the SoC | A (it is a full reset; the deliver-argument register is the one thing kept) |
| F15 | AM installs a `00040130` CIA to NAND (`AM_StartCiaInstall(MEDIATYPE_NAND)`) on Luma3DS, the way FBI installs system titles | A; T |
| F16 | Azahar cannot start a custom module through PM (not tried; its PM is HLE). The app build of the same server runs there | V (app build: ping, status, an unknown command and a bad header answered as specified) |

### What runs where

| Piece | Where | Does |
|---|---|---|
| `ctrdk-supervisor.cia` (`supervisor/main.c`, `server.c`, `supervisor.rsf`) | its own process, core 1, priority 48, from start until reboot | TCP 5051 (protocol below); watches the game's title ID; phase 2 terminates, installs, launches and resets |
| `ctrdk_supervisor_client` (`supervisor/client.c`, `include/ctrdk/supervisor.h`) | in the app, development builds | `ctrdk_supervisor_status()`, `install(cia, game_tid, port)`, `uninstall()`, `ensure()` |
| `ctrdk-supervisor-app.3dsx` (`supervisor/app_main.c`) | Azahar | the same server as an ordinary app, for protocol tests |
| `devupdate.py supervisor ping|status` | PC | talks to port 5051 (`--sv-port`, `$CTRDK_SV_PORT`) |

**How it gets started.** On demand, never at boot (F2):
- `ctrdk_supervisor_install()` starts it at once after the install, so no reboot is needed (`reboot_needed` is set only if the start fails);
- the app calls `ctrdk_supervisor_ensure()` as the first thing in `main()`, before the GPU, audio or the disc. After any reboot, the first launch of the game starts it again;
- a boot-looping game still starts it, unless the build fails before that line.

**What is not covered:** a cold boot or a power loss with nobody there. Until someone launches the game once, nothing listens. (Open question Q1.)

### Protocol (port 5051)

devupdate's 64-byte `CDU1` header and text replies, ended by `done` or `error <code> <text>`, so `devupdate.py`'s `Link` works unchanged. Command 1 (`ping`) is shared with devupdate. The supervisor's own commands are `0x100` and up, so they never collide with devupdate's. The optional `token=` in `sdmc:/3ds/ctrdk/supervisor.cfg` is checked as devupdate checks its token.

| Cmd | Name | Reply | Phase |
|---|---|---|---|
| 1 | ping | `pong supervisor version=<stamp> kind=sysmodule uptime=<s> game=<tid> state=running|stopped|unknown pid=<n> proto=1` | 1 (built) |
| 0x101 | status | `status key=value` lines: kind, version, uptime, ip and port, game title, state, pid, last heartbeat, commands | 1 (built; heartbeat says `none`) |
| 0x102 | terminate | `PMAPP_TerminateTitle(game, 3 s)`: notification `0x100`, then by force (F8). Then a GPU reset attempt (F13) | 2 |
| 0x103 | launch `<switches>` | writes `ctrdk:<switches> ctrdk_from=supervisor` to `sdmc:/3ds/ctrdk-launch-args.txt` (F12), then launches the game through NS (`NS_LaunchTitle`, so NS and the HOME Menu know it is the application; T) | 2 |
| 2 | push (CIA) | **always** terminate, then install through AM (`MEDIATYPE_SD`, 64 KiB writes, CRC before the commit, cancel on error, as devupdate), then launch with the switches. A CIA with the supervisor's own title goes to NAND (update, below) | 2 |
| 6 | files get/ls | read-only: the app's folder (`sdmc:/3ds/<app>/`: `latest.log`, `previous.log`, `crash.txt`, `gpuhang/`), so logs and dumps come back even when the game is gone | 2 |
| 0x104 | watch `<N>` / `0` | arms or disarms the watchdog (policy below) | 2 |
| 0x105 | reboot `[title]` | last resort: `NS_RebootToTitle(SD, game)`, else `APT_HardwareResetAsync()` (F11) | 2 |
| 0x106 | exit | the supervisor ends (for its own update and for uninstall) | 2 |

Every request has a time limit (10 s per receive, as devupdate). No request waits for the game. One client at a time. A stuck PC is dropped by the receive timeout.

### Heartbeat

The supervisor knows the game is alive from two signals:
- **the process** (F6): it runs, or it does not;
- **a heartbeat** (phase 2): the supervisor registers a service `ctrdk:sv` (one IPC port, 2 sessions). The game calls `ctrdk_supervisor_heartbeat(frame, flags)` once per second at a frame boundary: one IPC call, a few microseconds. `flags` are `paused` (Options menu, developer menu, an update in progress), `loading`, `recovery` (the crash screen is waiting for the PC). A heartbeat that does not change means the game loop is stuck, even when devupdate's server thread on port 5050 still answers.

Without the supervisor, the client's heartbeat does nothing. It tries the service again once every 10 s and does `ensure()` then.

Why not the other signals:
- a TCP ping to port 5050 only shows that devupdate's thread is alive, not the game loop;
- a counter in an SD file wears the card and is slow;
- shared memory needs the same IPC to exchange the handle.

### Policy

The supervisor acts only when the PC asks, or after the PC armed the watchdog. A paused or recovering game is never "hung".

- **Push:** terminate (3 s) -> GPU reset attempt -> install -> launch with switches -> reply `done` after the launch call. The PC then waits for the first heartbeat.
- **Watchdog** (armed with `watch N`): no heartbeat change for N s while the process runs and the flags are neither `paused` nor `recovery` -> terminate -> GPU reset attempt -> relaunch with the last switches -> one line in `sdmc:/3ds/ctrdk/supervisor.log`. At most 2 relaunches per push. After that it disarms and waits for the PC.
- **Boot loop:** nothing automatic beyond staying reachable (owner decision). The game starts it before it can crash, so the PC can always push a fixed build.
- It never blocks on the game: all calls into PM, NS and AM have timeouts or return at once (F3, F8), and the server thread never waits on the game.

### GPU hang: which side does what

1. **The game, at start-up** (another agent adds this): it resets the GPU before its first frame. It holds the GPU right after `gfxInit`, which is the natural place for `GSPGPU_ResetGpuCore`.
2. **The supervisor, between terminate and launch:** it opens `gsp::Gpu` and calls `GSPGPU_ResetGpuCore`, first without the right, then with `GSPGPU_AcquireRight` (the game is gone; the HOME Menu may hold the right), then it releases the session. This is a fallback for a hang that stops the game before its own reset (for example in `gfxInit`, waiting for the GX queue). Whether GSP accepts each step is test item H4.
3. **Neither works** (the relaunched game gives no heartbeat within 30 s, and its log shows it stuck at frame 0): the PC sends `reboot`. The supervisor calls `NS_RebootToTitle(MEDIATYPE_SD, game, 0)`. The reboot resets the GPU (F14) and comes back in the game, whose `ensure()` starts the supervisor again. So the console stays reachable with no person. Only if that call fails, it uses `APT_HardwareResetAsync()`. That comes back at the HOME Menu with nothing listening, so the PC runner stops with a report.

### Install, update, uninstall

- **Never in a release.** The supervisor CIA is never inside the game's CIA, and `tools/port3ds/release.py` packages only `ttyd.cia`, `ttyd.3dsx` and `res/`. The game only installs it from a file that the developer puts on the SD card. In TTYD that file is `sdmc:/3ds/ttyd/queue/ctrdk-supervisor.cia`, sent with `devupdate.py files put`. The row ("Luma module") is on the Options menu's Debug tab, which exists only in Debug mode: a release player does not see it by default.
- **Install:** `ctrdk_supervisor_install()` installs it to NAND through AM. It refuses any CIA whose title ID is not `0004013000FD8A02`, so it never writes another title to NAND. Then it writes `supervisor.cfg` (port, the game's title ID) and starts it.
- **Update** (phase 1): put the new CIA, then Options menu Debug tab row "Luma module" A (remove), then A (install). Install ends a running old supervisor first (`PMAPP_TerminateTitle`, 3 s).
- **Update** (phase 2, remote): `devupdate.py supervisor push ctrdk-supervisor.cia`. The supervisor installs its own title to NAND (its code is already loaded; F15), launches the game if it is not running, replies, and exits. Then the game's `ensure()` starts the new one within 10 s.
- **Uninstall:** `ctrdk_supervisor_uninstall()` ends it, deletes the NAND title (the fixed title ID only) and removes `supervisor.cfg`.
- **If the supervisor crashes:** it ends itself quietly (F7) and the console goes on. Nothing starts it at boot (F2), so a broken supervisor can never stop the console from booting. The worst case is that the next `ensure()` starts it again, and it crashes again, once per game launch.

### What still needs a person

These cannot be fixed from software:
- a kernel panic, or an ARM9 or ARM11 kernel exception (the Luma3DS exception screen);
- a PM panic (F4 is why the title ID is fixed);
- an exception screen of another system module;
- a power loss;
- a cold boot (Q1);
- a game build that crashes before `ensure()`.

How to keep them rare:
- the supervisor itself never reaches an exception screen (F7);
- it uses no GPU, APT or HID;
- it starts nothing at boot;
- keep the console on the charger with the lid open: no sleep, Wi-Fi stays on (F9).

### PC side: the unattended runner (phase 2 contract)

`devupdate.py loop manifest.json`. Each entry: `{cia, switches, until, timeout_s, collect}`. For each entry:

| Step | Talks to | Time limit | On failure |
|---|---|---|---|
| 1. `supervisor ping` | supervisor | 10 s, 3 tries | stop, report "supervisor gone" (the only stop besides the end) |
| 2. push the CIA (terminate, install, launch) | supervisor | 120 s | retry once; then fall back to devupdate on 5050 (`push`, with its `--stage` fallback); then go to step 6 for this entry |
| 3. wait for the first heartbeat (`status`) | supervisor | 60 s | `terminate` + `launch` once; then `reboot` (wait 90 s for the supervisor's ping after it); then record "no start" |
| 4. run: poll `status` every 5 s until the `until` pattern (in `latest.log`) or `timeout_s` | supervisor (+ `files get @/latest.log`) | `timeout_s` | record "timeout" |
| 5. collect `latest.log`, `crash.txt`, `gpuhang/*` | supervisor `files` (devupdate if the game still answers) | 60 s | record "no logs" |
| 6. one line in `build/loop/<run>/results.tsv`: entry, result, times, the paths it collected | - | - | - |

- After the last entry the runner prints the table and exits 0.
- It exits 2 only when the supervisor does not answer in step 1. Then the report says which entry was running and the last status the runner saw.
- The runner never waits without a time limit. It polls only the console, never an agent.
- The planner starts the runner as one background job.

### Test plan (console, owner-gated)

- **H1** Install from the Select menu. Then `devupdate.py supervisor ping` from the PC.
- **H2** Ping while the game is at the HOME Menu, after the game is closed, and while the game is hung (`gpuhangtest=600`). Expect: it answers, `state=` is right.
- **H3** In the game's crash screen (`crashtest=segv`): the supervisor still answers.
- **H4** After `gpuhangtest`: terminate from the supervisor (phase 2 build). Then test each GPU-reset step of "which side does what", and relaunch. Expect: the next game reaches frame 1, or the step fails with a known `rc`.
- **H5** `reboot`: `NS_RebootToTitle` comes back in the game, and the supervisor answers within 90 s.
- **H6** Uninstall from the Select menu. Then the ping fails, and a reboot is clean.

### Open questions for the owner

1. **Q1, cold boot:** does "always" include the console after a power loss or a manual reboot with nobody there? If yes, the only way found is a boot-time dependency through a Luma ExHeader override (F2), with the boot risk given there. Recommendation: no; keep the start on demand.
2. **Q2, Wi-Fi:** should the supervisor hold the NDM exclusive infrastructure state like Rosalina (F9)? Then Wi-Fi does not change to StreetPass when the lid closes, but StreetPass and SpotPass stay off while it runs.
3. **Q3, the watchdog default:** off until the PC arms it (this design), or on at a fixed N after each supervisor launch?
4. **Q4, carrying the CIA:** keep the supervisor CIA as a separate file put on the SD card (this design; a release can never carry it), or embed it in the romfs of `--dev` builds only? Embedding needs a CMake option that `release.py` refuses.

### State of phase 1

- **Built:**
  - `ctrdk-supervisor.cia` (73,984 bytes) and `.cxi`, title `0004013000FD8A02` (checked in both files);
  - `ctrdk-supervisor-app.3dsx`;
  - `ctrdk_supervisor_client`;
  - the game dev build with the Select-menu row.
- **Run in Azahar (the app build):** `ping` and `status` answered, an unknown command got `error 4`, a bad header got `error 1`.
- **Not run:** the module itself (Azahar cannot start it, F16); nothing on the console.
- **Phase 2:** built; see the next section.

### Phase 2 (built 2026-11-26)

**Owner questions still open; each choice is a switch** (`sdmc:/3ds/ctrdk/supervisor.cfg`, `include/ctrdk/supervisor.h` lists every key):

| Question | Default built | Switch |
|---|---|---|
| Q1 cold boot | on demand only: no ExHeader override at boot | none in code; an override would be an owner step on the SD card (F2) |
| Q2 NDM hold | off | `ndm_hold=1` (Rosalina's calls: `NDMU_EnterExclusiveState(INFRASTRUCTURE)`, `NDMU_LockState`) |
| Q3 watchdog | off until the PC sends `watch N` | `watch=N` arms it at every supervisor start |
| Q4 carrying the CIA | a separate SD file (`files put`, Select menu), never in the game CIA | remote update: `supervisor self-update` |

Other switches: `gpureset=0|1|2` (default 2), `launch=ns|pm` (default ns), `launch_flags=` (default 1), `terminate_ms=` (3000), `max_relaunches=` (2), `recover=0|1` (1), `reboot_max=` (3), `reboot_window_s=` (1800), `relaunch_on_exit=0|1` (0), `resume=0|1` (1), `log=0|1` (1, `sdmc:/3ds/ctrdk/supervisor.log`, moved to `supervisor.old.log` past 256 KiB).

**Commands as built** (`supervisor/server.c`):

| Cmd | What it does |
|---|---|
| 0x102 terminate `[gpureset=N]` | `PMAPP_TerminateTitle(game, terminate_ms)` (0x100, then PM's forced end); if the process still runs 1 s later, `svcTerminateProcess` on it. Then the GPU reset attempt. Reply: `terminate pm=<rc> pid= ms= forced= kill= state=` and `gpureset ...` |
| 0x103 launch `<switches>` | ends the game first when it runs (a launch of a running title does nothing, F3), GPU reset, writes `ctrdk:<switches> ctrdk_from=supervisor` to `sdmc:/3ds/ctrdk-launch-args.txt`, `NS_LaunchTitle(game, launch_flags)` (or `PMAPP_LaunchTitle`). A failed launch removes the file, so a later manual start does not pick up the switches |
| 2 push | terminate, `AM_StartCiaInstall(SD)`, 64 KiB writes at 64 KiB offsets, CRC before `AM_FinishCiaInstall`, cancel on error (devupdate's error codes and `stage=` words), GPU reset, launch. On a failed install the old build is launched again, so the PC can retry here or on 5050. A title other than `game=` is refused (`error 24`); with `game=` empty the pushed title becomes the game. The supervisor's own title: NAND install, launch the game if it is not running, reply, exit |
| 6 files `get|ls` | read-only, `dir=` (written by the app's `ensure()`: its working directory); `@sv/...` is `sdmc:/3ds/ctrdk/`. Two passes over the first N bytes, so a log the game appends to still matches its CRC |
| 0x104 watch `N` | arms (0 disarms); the relaunch count starts at 0 |
| 0x105 reboot `[hard|dry]` | replies first, then `NS_RebootToTitle(SD, game, 0)`; if it fails, or nothing happens for 15 s, `APT_HardwareResetAsync` |
| 0x106 exit | replies, then the module ends |

**Bounded waits.** The module sets `srvSetBlockingPolicy(true)`: a full service port (pm:app has 4 sessions) fails at once instead of waiting. PM's terminate has its own timeout. `GSPGPU_AcquireRight` can wait while another process holds the right, so the GPU reset runs on its own thread; the server waits 2 s at most, and while an earlier attempt still waits in GSP the next one is skipped. Receives time out after 15 s (push) or 10 s (header). Nothing waits for the game.

**GPU reset** (F13, H4): opens its own `gsp::Gpu` session with raw IPC (no `gspInit`, which would register an interrupt queue and take the right): `ResetGpuCore` (0x001B0000), then `AcquireRight(0)` (0x00160042), `ResetGpuCore`, `ReleaseRight` (0x00170000). Each result is in the reply and the log. Needs only the `gsp::Gpu` session (Luma's sm does not check the RSF list, F5; the RSF lists it anyway).

**Heartbeat** (`supervisor/hb.c`, `client.c`): service `ctrdk:sv`, 3 sessions. Command `0x00010080` (frame, flags) -> `0x00010080` (0, watch seconds). `ctrdk_supervisor_heartbeat(frame, flags)` only stores two words; a client thread (priority 0x3F, the app's core) sends them once per second, so the game's frame loop never waits on IPC. Without the service it looks again every 10 s and calls `ensure()` (every 60 s when the supervisor is not installed). With devupdate linked, the thread adds `paused` while an update holds the app (`devupdate_busy()`) and `recovery` in recovery mode. TTYD (`port3ds/plat/boot.c`, dev builds only): `ensure()` after the log starts, before the GPU, audio and the disc; one heartbeat per `plat_frame_poll`, `loading` while a watchdog hold is up.

**Watchdog** (`supervisor/wd.c` thread, `policy.c` rules, plain C, tested on the PC by `devupdate.py selftest`; since 2026-12-04 it no longer runs on the server thread, so a hang in soc or in a request cannot stop it; details and limits: `docs/archive/SUPERVISOR_PM_PANIC.md` section 6): off -> nothing; the PC ended the game -> nothing; `paused`/`recovery` -> the timer restarts; a game whose process is gone -> nothing, or a relaunch with `relaunch_on_exit=1`; no change of the frame value for N s (4 N with `loading` and before the first heartbeat) while the process runs -> **no terminate**: the reboot ladder (`NS_RebootToTitle`, `APT_HardwareResetAsync`, `PTMSYSM_RebootAsync`, `svcKernelSetState(7)`), at most `reboot_max` per `reboot_window_s` (counter on the SD), breadcrumbs in `sv_state.txt` / `sv_crumbs.log`, then a relaunch of the game after the reboot (`resume=1`). "Unknown" process state (emulators) relaunches while the budget lasts. The thread exists only with a game and `watch` > 0.

**PC side** (`devupdate.py`): `supervisor ping|status|terminate|launch|push|files|log|watch|reboot|exit|self-update`, and `loop manifest.json` as in the runner contract above. Manifest entries: `{name, cia, switches, until, frames, timeout_s, watch, collect}`; an entry without `cia` launches the installed build. Per-step limits are manifest fields (`push_timeout_s` 120, `start_timeout_s` 60, `reboot_wait_s` 90, `poll_s` 5, `log_poll_s` 10). Results: `build/loop/<run>/results.tsv`, `loop.log`, and `NN_<name>/` with `latest.log`, `crash.txt`, `gpuhang/*`. Exit 2 (with the entry and the last status in `loop.log`) only when the supervisor stops answering.

**Tested off the console:**
- `devupdate.py selftest`: 80 of 80 (the push framing as before; each supervisor request through the device's decoder; 29 cases of the watchdog policy and the text helpers, `policy.c` built with gcc; the runner against mock consoles: pattern end, frame-count end, push fallback to 5050 after two refused supervisor pushes, exit 2 when the supervisor is gone).
- Azahar, the app build (`ctrdk-supervisor-app.3dsx`, which sends itself heartbeats through the real client and service), two sessions, 2026-11-26:
  - `ctrdk:sv` registered, 1 session, the heartbeat count and frame value rose once per second (status `heartbeat=23 frame=1198`), then froze at `app_hb_stop`;
  - `files get @/latest.log` (70,890 bytes) and `gpuhang/dump_1.bin` (76,800 bytes) byte-identical; `ls @/`, `ls @/gpuhang` right; `@/../ctrdk/supervisor.cfg` -> `error 20 bad path`; a missing file -> `error 21`; `put` -> `error 20 read-only`; an unknown command -> `error 4`; `log --sv` returned the module's log;
  - `reboot --dry` answered; `terminate` with the game not running: `state=stopped (nothing to end)`;
  - `terminate` with `gpureset=2`: Azahar logs `ResetGpuCore` as unimplemented and its `AcquireRight` handler fails an assertion, which ends the emulator. Hence the app build's `gpureset=0` default;
  - `watch 5` armed; it did not fire, as specified: Azahar's process list reports the game `stopped` (it is not running), and a stopped game is never relaunched. The relaunch decision itself is covered by the policy self-test;
  - `launch "map=gor_01 wdog=9"`: args file `ctrdk:map=gor_01 wdog=9 ctrdk_from=supervisor` written, `NS_LaunchTitle` rc 0 (Azahar's NS: nothing starts; the supervisor kept answering);
  - `push build/3ds/game/ttyd.cia` (4,365,760 bytes, 3.3 s): `ok receiving`, `installing`, `installed 000400000fd88600`, launch rc 0;
  - `self-update ctrdk-supervisor.cia`: installed `0004013000fd8a02` to NAND (the title folder appeared in the profile's NAND), launched the game because it was not running, replied `exiting`, and the app ended.

**Only the console can show:** that PM starts the module and the module runs beside the game (F16); `PMAPP_TerminateTitle` on a hung game (H4); whether GSP accepts `ResetGpuCore` from this process and whether it frees a stuck PICA (H4; Azahar does not implement it, and its `AcquireRight` from the holder of the right fails an assertion that ends the emulator, so the app build defaults to `gpureset=0`); `NS_LaunchTitle` from a module with the HOME Menu in front, and the flags it needs; AM writing the module's own NAND title while it runs (F15); `NS_RebootToTitle` coming back in the game (H5); the heartbeat across two processes; NDM.

### One-time console install (owner)

**Superseded 2026-11-30** ("Supervisor: boot safety" below): the NAND route stopped the owner's console; the module now loads from the SD card, which needs Luma3DS's "Enable loading external FIRMs and modules" on. The steps below still apply with that option on; step 4's row installs the SD file.

1. Build the supervisor: `tools/port3ds/build.sh libs/ctr-devkit/supervisor`. It gives `build/3ds/supervisor/ctrdk-supervisor.cia`.
2. Push a game build that has the Select-menu row (this commit or later), as usual.
3. Send the supervisor to the SD card: `devupdate.py --ip $N3DS_IP files put build/3ds/supervisor/ctrdk-supervisor.cia`. It goes to `sdmc:/3ds/ttyd/queue/`.
4. On the console: ZL+SELECT opens the Options menu at the Debug tab. Go to "Luma module: not installed" and press A. The status row then shows `install: ok 00000000`, the row `running`, and the log has `menu: supervisor install: ok 00000000`.
5. From the PC: `devupdate.py --ip $N3DS_IP supervisor ping`. Expect: `pong supervisor ... state=running`.
6. To remove it: the same row, A (it shows `off`).

## Supervisor: boot safety (2026-11-30)

**What happened.** Dev build #747 (a5373b9a) ran `svinstall`: AM installed the supervisor to NAND and `ctrdk_supervisor_install` started it through PM. The console stopped at once. After that, every TTYD launch stopped the console in its boot-time `ctrdk_supervisor_ensure()` (`PMAPP_LaunchTitle(0004013000FD8A02)`); the log ends at `boot: argc ...`, because the launch never returns.

**Root cause (evidence).** Luma3DS's ARM11 dumps `crash_dump_00000023/24.dmp` (one per boot, both identical): process `loader`, undefined instruction, core 1, pc `14001900`, lr `14001e94`, r0 `e0c046f8`.

| Evidence | What it shows | |
|---|---|---|
| The code dump ends with `e7f000f0` (`udf #0`) right after a function with loader's `lzss_decompress` loop; a build of loader from the Luma3DS snapshot here (`sysmodules/loader`, devkitARM) has the same bytes, with `panic()` (`__builtin_trap`, util.h) right after `lzss_decompress` | the trap is loader's `panic()`: an `assertSuccess`/`panic` in `loaderHandleCommands` (LoadProcess is inlined there) | V |
| r6:r8 = `00040130`:`00fd8a02`, r7 = `00021000` (the code set's 0x21 pages), r11 = `0001dbb7` = text size `1cbb8` + 0xFFF, and the stack holds `00012d90`: the ExeFS `.code` size of the module built at 16:06 (exactly those sizes) | the panic is inside `LoadProcessImpl`/`loadCode` for the supervisor, after `IFile_GetSize` of `.code` returned its size | V |
| r0 = `e0c046f8`: level 28 (usage), summary 6, module 17 (FS), description 760 | the failing call is an FS call. Every later failure in `LoadProcessImpl` (`svcCreateCodeSet`, `svcCreateProcess`) has a kernel result (module 1), so the call is `assertSuccess(IFile_Read(.code))` of the NAND title's ExeFS (`ARCHIVE_SAVEDATA_AND_CONTENT2`, loader.c loadCode) | V (registers); A (which FS call) |
| Why FS refuses the read is not known. The game CIA (an SD title) has the same NCCH flags (`...0007`: FixedCryptoKey, NoMountRomFs, NoCrypto) and loads; the supervisor is a NAND *system* title. One candidate: FS's handling of FixedCryptoKey for a system title ID | | T |

**Fix.**
1. **SD route (default).** The module comes from `sdmc:/luma/sysmodules/0004013000FD8A02.cxi`. With Luma3DS's option "Enable loading external FIRMs and modules" on, loader's `RegisterProgram` takes that file for this title and reads `.code` itself with `readSysmoduleCxiCode` (patcher.c): no title database, no FS content archive, no NCCH crypto (F1, V source). The install writes the CIA's NCCH content to that file (`.tmp`, then rename); the supervisor's own `self-update` does the same. The NAND title is used only when `sdmc:/3ds/ctrdk/sv_nand` exists (an experiment switch). Owner, once: SELECT at power-on, turn the option on.
2. **Guarded starts** (`supervisor/client.c guarded_start`, the only call of `PMAPP_LaunchTitle`): a kill switch `sdmc:/3ds/ctrdk/nosupervisor` (TTYD also `sdmc:/3ds/ttyd/nosupervisor`, which also stops the heartbeat thread's `ensure()`); the marker `sdmc:/3ds/ctrdk/sv_launch.pending` is written (closed, so on the card) before PM is asked and removed when PM answers, so after a console stop the next boot sees it and starts nothing (blocked until an install, an uninstall, the switch `svclear` or `ctrdk_supervisor_clear_block()`); a preflight first. SD route: the file as loader reads it (NCCH, program ID, NoCrypto, ExeFS and `.code` inside the file, a memory-region kernel descriptor, the LZSS footer's decompressed size against the code set's pages: the checks whose failure is a `panic()` in loader). NAND route: one `FSFILE_Read` of the whole `.code` through the title-content archive, the call that failed. A preflight failure goes to `sdmc:/3ds/ctrdk/sv_launch.failed` and nothing is started.
3. **TTYD glue** (`port3ds/plat/boot.c`): the boot log line `boot: supervisor route R (sd file, luma external modules, nand title) block B <why>`; switches `svuninstall` (removes the SD file and the NAND title before anything starts), `svclear`, `svinstall` (always installs: the update path). The Debug-tab row shows `blocked` / `no route`; A on it uninstalls whatever is there.
4. **PC.** `svcheck.py` (`devupdate.py supervisor check FILE`) runs the same checks plus loader's own LZSS algorithm (ported; the result equals the ELF's `.text` byte for byte, a host test), and `supervisor push`/`self-update` of the module refuse a file that fails. `devupdate.py luma-dumps` reads `sdmc:/luma/dumps/arm11|arm9` through the read-only `@luma/` root (devupdate's `files` and the supervisor's) and parses them (`lumadump.py`: process, title, exception type, fault status, registers; pc, lr and stack words symbolized for the ELF's process). The unattended runner collects new dumps and snapshots with each entry.

**Recovering the owner's console** (the installed build #747 still starts the NAND title at boot): delete title `0004013000FD8A02` in FBI (Titles, NAND), or start the bootstrap from the Homebrew Launcher and push a build of this branch (`devupdate.py bootstrap --cia ...`): it never starts the NAND title without `sv_nand`. Then `devupdate.py restart "svuninstall"`.

### Opt-in rule and the 2026-12-03 incident

**Owner rule:** the module is disabled, or at least does nothing and has zero load, unless a game is configured to use it.

**What happened (real console, SD route, `sdmc:/luma/sysmodules/0004013000FD8A02.cxi`).** After the module was installed, port 5051 never opened although PM reported the module as running. Then the console had a kernel panic. Luma3DS dumps (`devupdate/lumadump.py`):
- `crash_dump_26`: ARM11 core 1, prefetch abort, process `pm`, pc `d88007f8` (a result code used as an address), r0 `d9006407`, r4 `d88007fa` ("named port not registered": module 1, summary 4, description 1018, the `svcConnectToPort` result for a port that is not there yet), lr `00104e24`, sp `0fffffd8` (0x28 bytes below the top of the main thread's stack: `pm`'s `initSystem`, the start-up function before `main()`, see `docs/archive/SUPERVISOR_PM_PANIC.md`: this is `pm`'s power-on start, not a request from our module).
- `crash_dump_27`: ARM11 core 3, data abort, process `spi` (`0004013000002302`), far `0000000b`.
The module file is renamed to `.cxi.disabled`; the kill switches `sdmc:/3ds/ttyd/nosupervisor` and `sdmc:/3ds/ctrdk/nosupervisor` exist.

**Why the game side was a risk.** In Debug mode (the default of a dev build) the game started the supervisor by itself: `ensure()` at boot, then a heartbeat thread that looked for `ctrdk:sv` every 10 s and called `ensure()` again each time the service was missing. One `ensure()` is: `amInit` (an `am:net` session), `svcGetProcessList` and `svcOpenProcess` on every process, a read of the `.cxi` for the preflight, two SD writes, `pmAppInit` (`pm:app`, 4 sessions system-wide), `PMAPP_LaunchTitle`. A module that was missing or crashed was therefore started every 10 s. The Options menu row also called `status()` (AM + process list) on every entry to the tab. `srvSetBlockingPolicy` is not set on the game side (the default blocks when a port is full).

**What dump 26 says (docs/archive/SUPERVISOR_PM_PANIC.md, 2026-12-03).** The 0x28 bytes of stack show `pm`'s main thread inside `initSystem` (the "wait for srv" loop `for (res = 0xD88007FA; res == 0xD88007FA; ...) res = srvPmInit();`), two call levels deep, before `main()`. That runs once per boot, before any `pm:app` request can exist, and nothing of our module runs then. So the four earlier hypotheses of this plan (PM launching the module while srv does not know it; two threads in `pmAppInit`; PM's early exit handling; `PMAPP_TerminateTitle` during a launch) are all events of `pm`'s main loop, after `main()`: **dump 26 does not support any of them**. They stay as hardening (one PM call at a time, 60 s back-off, no start unless opted in), not as the explanation. Open: the exact faulting `pm` instruction (the console's `pm` binary is not available); whether the console's own baseline is unstable (dumps 15 `socket`, 21 `fs`, 22 `qtm` exist without the module); whether any SD file loaded into a boot module (`/luma/sysmodules/*.ips|.cxi`, `/luma/titles/*/code.*`, `exheader.bin` of the autostart switch) is bad. The `spi` abort (dump 27, far `0000000b`) has the shape of dumps 21 and 22: a driver with a zero or invalid bus table; cascade or independent is not decidable.

**Why port 5051 never opened (not proven; the log was not read).** The server thread waits for `soc:U` and loops. Candidates, ranked: (1) `socInit` or its buffer failed (the buffer was 0x20000 bytes from the module's own small heap, `MemoryType: System`, where the only sysmodule that does this, Rosalina, uses 0x60000 from the SYSTEM region in a Base process); (2) `soc:U` was busy or not registered for a long time; (3) `main` ended early: **one failed `fopen` of `supervisor.cfg` on an unreliable SD ended the module silently** (`enabled=0` default); (4) `srvEnableNotification` or `threadCreate` failed (also silent `return 0`). `socInit` fails at once with `0xD0401834` when `soc:U` has no free session and the thread is non-blocking.

**Fixes of 2026-12-03 (supervisor, all untested on hardware).**
- **Stage file.** `sdmc:/3ds/ctrdk/sv_stage.txt` is overwritten at each step (the last 8 steps, `N [uptime] step: result`) with `fflush`, `fsync` and `fclose`, so a silent stop is readable even when the append log failed. Steps: config read, enabled, boot escape, soc buffer (pointer, result, which call), heartbeat service, `srvEnableNotification`, server thread, main loop, each new `socInit` failure with its code, `socInit ok`, server loop, exit. The last step is also answered by `ctrdk:sv` command 3 (`ctrdk_supervisor_stage()`, no PM, no network), `devupdate.py supervisor status` (`status stage=`) and `supervisor selftest` (check `stage`). It is written only after the module read `enabled=1` (a module that is not opted in still touches nothing), except a config read error, which is also recorded.
- **`MemoryType: Base`** (as pm, sm, loader, rosalina; `ResourceLimitCategory: Other` as before). The heap is 0x31000 bytes. Risk (T): the Base region is small; the CIA is 43 code pages plus the heap and four stacks.
- **soc buffer 0x60000 from the SYSTEM region**, as `rosalina/source/minisoc.c`: Luma's `svcControlMemoryEx` (SVC 0xA2, `MEMOP_ALLOC | MEMOP_REGION_SYSTEM`, isLoader true) at 0x08100000 (above the malloc heap); when that SVC fails, `svcControlMemory` with the same op is tried; both results are logged. libctru's `socInit` then makes the memory block itself. A smaller size has no evidence of working.
- **Blocking policy.** The server thread calls `socInit` with `srvSetBlockingPolicy(false)` (blocking: a full `soc:U` waits for a free session, as Rosalina's thread does), then restores `true`. Every failure is logged with its code, a repeat only when the reason or code changes or every 30 tries; `0xD0401834` is named "soc:U port full". (libctru documents the policy as per thread; the main thread keeps non-blocking for PM.)
- **Config read.** A failed `fopen` (not ENOENT) or a read error is retried 3 times (100 ms apart) and, if it stays, recorded in the stage file before the module ends. The module ends quietly only for a file that is absent after the retries (never opted in), `enabled=0` or the kill switch.
- **Launch marker.** `guarded_start` reads `sv_launch.pending` back after writing it and starts nothing when it is not on the card (`sv_launch.failed`: "pending marker"); after the launch it retries the remove 3 times and records a marker that stays. Opt-in, the 60 s back-off and one PM call at a time are unchanged.

**The opt-in rule as built.**
- **Game** (`port3ds/plat/boot.c supervisor_wanted`): all of the switch `supervisor` (or `svon`), Debug mode, and neither kill switch. Otherwise: no `ensure()`, no heartbeat thread, no `pm:app`, AM or srv lookup, no snapshot at a crash, no `status()` when the Options menu draws the row (it shows `off (switch supervisor)`). `svinstall`, `svuninstall`, `svclear` and the menu's A are explicit actions: they work in Debug mode without the switch and only install or remove files; they start nothing.
- **Library** (`libs/ctr-devkit`): `ensure()` writes `enabled=1` to `sdmc:/3ds/ctrdk/supervisor.cfg`; `install()` never writes it and starts the module only when the file already says `enabled=1`; `uninstall()` removes the file.
- **Module** (`supervisor/main.c`): reads the configuration first. Without `enabled=1`, or with the kill switch `sdmc:/3ds/ctrdk/nosupervisor`, `main` returns before the L+R check, the log, `srvSetBlockingPolicy`, the heartbeat service, any thread and the network. What still runs: the C runtime, `srvInit`, `fsInit`, the SD mount and the read of one file (up to 3 tries when the read fails; needed to read the file at all).
- A stale `enabled=1` stays until `svuninstall` (or the file is deleted); a game started without the switch does not touch it.
- To use it: `devupdate.py restart "supervisor"` (or the same switch in the launch arguments) with the module installed; the first `ensure()` enables and starts it.

### In-game reboot command (2026-12-03, no sysmodule)

A GPU hang left the game process and its dev server (5050) alive while the GPU stayed dead; `GSPGPU_ResetGpuCore` from the app returned 0 and changed nothing. Only a reboot revives the GPU. So devupdate has a `reboot` command (`libs/ctr-devkit/devupdate`, number 9):
- **Config:** `DevUpdateConfig.allow_reboot` (false: the command answers `error 31`) and optional `on_reboot` (runs on the server thread first; non-zero refuses). TTYD sets `allow_reboot = !plat_retail()` (dev build and Debug mode on, because the server runs only then) and `on_reboot` writes the log to the card (`plat_log_crash_flush`: the log writer stays off afterwards).
- **Path (server thread, no GPU or gfx call):** reply `ok rebooting ...`; `nsInit` (service `ns:s`), `NS_RebootToTitle(MEDIATYPE_SD, own title ID, 0)`: the console reboots straight into the game (about 40 s). Fallback order: (1) NS_RebootToTitle; (2) when nsInit or the call fails, or the process still lives 15 s after a successful call: `APT_HardwareResetAsync`, which comes back at the HOME Menu, not in the game; (3) both failed: `error 31 reboot failed: ns=... apt=...` and the game keeps running.
- **Exheader:** `ns:s` is not in the retail rsf. For non-retail builds `port3ds/cmake/TtydCia.cmake` writes `build/3ds/<dir>/ttyd_dev.rsf` (the retail rsf with `ns:s` after `nfc:u`, 32 of 34 services) and uses it for makerom; a `--retail` build uses `port3ds/rsf/ttyd.rsf` unchanged. Luma3DS's sm does not check the list, but the dev CIA lists it anyway. Not proven on hardware: that a title (not a sysmodule) may open `ns:s` and that `NS_RebootToTitle` accepts the SD title from it (the supervisor module's own call has the same open question, H5).
- **PC:** `devupdate.py reboot [--wait N]` (default 120 s: waits until the old server is gone, then until `ping` answers again). `tools/port3ds/console_session/session.py`: after a failed attempt whose log or failure text matches a dead-GPU signature (`the GPU did not finish a frame`, `gxsplit: the decode thread is stuck`, `HANG no P3D completion`, a `[GPU]` hang line) and when the dev server answers a ping, it sends `reboot`, waits up to `--reboot-wait` (150 s), writes the lines to `session.log`, and goes on with the next attempt or step. Off with `--no-gpu-reboot`; at most `--max-gpu-reboots` (5) per session. Not used while a supervisor answers (it has its own terminate and GPU reset).

### Supervisor start path, rebuilt (2026-12-03)

Changes against the ranked causes above (all untested on hardware):
- **No start at boot, no loop.** The game no longer calls `ensure()` at boot. `plat_frame_poll` calls it once, at game frame 180 (`SV_START_FRAME`), on the game thread. The heartbeat thread only looks up the service every 10 s (one srv call); it calls no `ensure()`, PM or AM. `ctrdk_supervisor_install()` never starts the module.
- **One PM call at a time.** Every `pmAppInit` ... `pmAppExit` span (`guarded_start`, `pm_end`) holds one `LightLock`; a second start less than 60 s after the previous one in the same process is refused (`CTRDK_SV_ERR_BLOCKED`).
- **Module log.** `main.c` logs each init step to `sdmc:/3ds/ctrdk/supervisor.log`: `srvInit` result and tries, `fsInit`, config `enabled`, heap line (total, arena, in use, free, soc buffer pointer), heartbeat service registration, `srvEnableNotification`, server thread creation, then in the server thread each `soc:U` wait reason and `socInit ok`, then `listening on ...`. A silent stop leaves the last finished step as the last line (all `stop:` lines say why the process returned).
- **soc:U and the buffer.** `supervisor.rsf` lists `soc:U` (and `ns:s`, `pm:app`, `am:net`, ...); checked, nothing missing for `socInit`: it needs `CreateMemoryBlock` (listed, 30) and `soc:U`. The soc buffer is now 0x60000 bytes from the SYSTEM region through Luma's SVC 0xA2 (Rosalina's way), outside the 0x31000-byte heap; its pointer, result and the heap state are logged and written to the stage file.
- **`supervisor selftest`** (command 0x10B, `devupdate.py supervisor selftest`): per check `selftest NAME ok|FAIL detail` for version, network (ip), heap and soc buffer, config `enabled`, log file, SD write, heartbeat service registration, process list; last line `selftest result=PASS|FAIL`; exit status 1 on a failure. No PM call and the game is not touched.

### One-time owner test plan for the supervisor (owner present; nothing enabled yet)

Goal: find out in one supervised sequence whether the module starts and keeps the console alive. Stop at the first step that fails and take the back-out.

Before: power cycle the console. Build and have ready: dev game CIA, `build/3ds/supervisor/ctrdk-supervisor.cia`. Know the escapes: hold L+R at power-on (module ends at once when started at boot; irrelevant while autostart is off), SELECT at power-on (Luma menu: switch off "Enable loading external FIRMs and modules"), a PC to delete SD files.
1. Static check on the PC: `devupdate.py supervisor check build/3ds/supervisor/ctrdk-supervisor.cia` (must pass; the same preflight the game runs).
2. Keep the kill switch while installing: `sdmc:/3ds/ctrdk/nosupervisor` stays. Put the module on the SD card (`devupdate.py files put ctrdk-supervisor.cia`), push the dev game build, `restart "svinstall"` (kill switch set: it installs the SD file `sdmc:/luma/sysmodules/0004013000FD8A02.cxi` and starts nothing). Expect log `boot: svinstall: ok`.
3. Remove the kill switch (`sdmc:/3ds/ctrdk/nosupervisor` and `sdmc:/3ds/ttyd/nosupervisor`) over `files rm` or the SD card. Have a Luma dump pull ready (`devupdate.py luma-dumps`).
4. `devupdate.py restart "supervisor"`. Expect in `latest.log`: `boot: supervisor start deferred to game frame 180`, about 3 s later `supervisor: ensure at game frame 180: 00000000`. The marker `sv_launch.pending` exists for the moment of the PM call only. **If the console stops here:** hold the power button, power on holding SELECT, switch off "Enable loading external FIRMs and modules", boot; delete `sdmc:/luma/sysmodules/0004013000FD8A02.cxi`; read `sdmc:/luma/dumps/arm11` (`luma-dumps`); the pending marker stays and blocks every later start until `svclear`.
5. `devupdate.py supervisor ping` then `supervisor selftest`. Expect `pong supervisor ...` and `selftest result=PASS`. Read `supervisor.log` (`devupdate.py supervisor files get @sv/supervisor.log`): the init lines and `listening on`. **If 5051 stays closed:** the log's last line says the step (heap line with `soc buffer (nil)`: raise HEAP_SIZE; `soc:U not registered`: wait, it retries once per second; `socInit failed rc`: record the code; no log at all: the module ended before the log: `enabled=1` missing, or killed by a fault: check `luma-dumps`). The game is untouched either way; back out with step 8.
6. Heartbeat: `supervisor status` shows `heartbeat=N` growing and `service=registered`. Watchdog stays off (`watch=0`).
7. Only when 5 and 6 are good: `supervisor terminate --gpureset 2`, `supervisor launch`, and `supervisor reboot dry`. A real `supervisor reboot` last (the console reboots into the game; compare with the game's own `devupdate.py reboot`, which needs no module).
8. Back out: `devupdate.py restart "svuninstall"` (ends the module, deletes the SD file, the NAND title, the config), or create `sdmc:/3ds/ctrdk/nosupervisor` and reboot; the module file can also be renamed to `.cxi.disabled`. Autostart stays off throughout; do not turn it on in this test.

## Supervisor: phase 2 additions and power-on start (2026-11-30)

**Commands added** (`supervisor/server.c`, `devupdate.py supervisor ...`): `0x107 title <tid> [switches]` ends the game (and the last other title) and launches another title through NS (ftpd; back with `launch` or `title <game>`); `files` also serves `@luma/...` (Luma3DS's dumps) read-only; `0x10A autostart on|off|status`. Terminate (0x102, GPU reset), launch (0x103), push (2; the module's own CIA: SD route), files (6) and reboot (0x105) were built in phase 2.

**Power-on start (default off).** Luma3DS starts no extra module at boot (F2). The one verified hook: with "Enable game patching" on, loader takes `/luma/titles/<TID>/exheader.bin` for a non-sysmodule title (loader.c GetProgramInfoImpl, patcher.c loadTitleExheaderInfo: 0x400 or 0x800 bytes), and PM loads every dependency in that ExHeader before the title (pm launch.c loadWithDependencies; a loaded dependency is AUTOLOADED and lives as long as the title). So "on" writes the HOME Menu's ExHeader with the supervisor in a free dependency slot; "off" deletes it (`supervisor/autostart.c`, client `ctrdk_supervisor_autostart`, Debug-tab row "Luma module autostart", command 0x10A).
- The HOME Menu's ExHeader is not in any archive an app can open. **Owner, once:** dump it with GodMode9 (the HOME Menu title's NCCH, `exheader.bin`) to `sdmc:/3ds/ctrdk/autostart_base_exheader.bin`. "on" refuses a base that is not `00040030...`.
- "on" is refused unless: no `noautostart` file; Luma's external-modules and game-patching options on (SD boot); the module runs now from the SD route (it has loaded and started at least once).
- **Escapes:** hold SELECT at power-on and turn off "Enable game patching" (no override is read) or external modules (no SD module is loaded): Luma's own menu, verified in source; hold **L+R** at power-on: the module, started within 90 s of power-on, reads HID and ends before it does anything; `sdmc:/3ds/ctrdk/noautostart`: the same.
- **Risks (T):** if loader cannot load the module at boot, its `panic()` stops the console before the HOME Menu (escape: SELECT); if PM's dependency start fails, the HOME Menu does not start (same escape); after a system update the dumped ExHeader is stale: turn autostart off before updating, dump again after. Not run on hardware.

## Debugger (2026-11-30)

**Owner goal.** A debugger on the console for unattended development, without the Rosalina menu: real thread contexts and backtraces for hangs (the in-app watchdog's `svcGetThreadContext` fails with `f8c007f4` for every thread: SVC 0x3B is a stub in the kernel), crashes at boot, scripted gdb sessions, all from the PC.

### Facts

Sources as for the supervisor (the Luma3DS master snapshot at `~/Documents/GitHub/ftpd/_examples/Luma3DS-master`, libctru headers). **V** verified in source or by a run here; **K** known, not verified; **T** console test.

| # | Fact | |
|---|---|---|
| D1 | Rosalina's GDB server is started only from its menu (Debugger options > Enable debugger, `menus/debugger.c`). Rosalina registers one service, `plg:ldr` (main.c), with no debugger command; `config.ini` has no debugger key (arm9 `config.c`). So Rosalina's stub cannot be turned on without the menu, once per boot | V |
| D2 | Rosalina binds ports 4000-4002 (a free context per connection; extended-remote attach by PID) and 4003 for "Force-debug next application" (`gdb/server.c` GDB_RunServer, `menus/debugger.c`); at most 3 debuggees. Stop replies: SIGILL undefined instruction, SIGSEGV prefetch/data abort/unaligned, SIGSYS undefined SVC, SIGTRAP stop points (`swbreak`), SIGINT user/debugger break (`gdb/debug.c`). Its process list and screenshots are menu features | V |
| D3 | Luma3DS patches the kernel's svcDebugActiveProcess so any process may debug any process (arm9 `patches.c` patchKernel11: `tst r1,#1` -> `movs r1,#1`) | V |
| D4 | The kernel extension dispatches every SVC without the caller's SVC mask (F6); the debug SVCs 0x60-0x6D are the official ones (`k11_extension svc.c` buildAlteredSvcTable). The supervisor needs no new rights; `supervisor.rsf` lists them for makerom and clarity | V |
| D5 | After svcDebugActiveProcess the process is stopped while a blocking debug event waits for svcContinueDebugEvent ("only 1 blocking event can be enqueued at a time: they preempt all the other threads", Rosalina `gdb/debug.c`); an attach gives ATTACH_PROCESS, ATTACH_THREAD per thread, then EXCEPTION/ATTACH_BREAK (Rosalina `gdb.c`). svcGetDebugThreadContext works on a stopped thread (libctru svc.h). Continuing every event and closing the handle detaches | V (source); T |
| D6 | Software breakpoints are `svc 0xFF` (ARM `EF0000FF`, Thumb `DFFF`); on a debugged process the kernel extension reports them as STOPPOINT_SVC_FF, and Rosalina reports the pc unchanged. svcWriteProcessMemory keeps the caches coherent (Rosalina writes breakpoints with it alone) | V (Rosalina source); K (the pc value) |
| D7 | The kernel has no single step; Rosalina answers `vCont?` with `c;C`, and devkitARM's gdb 14 has no software single step for this target (`maint print architecture`: software_single_step 0). So the stub does `s` itself with temporary breakpoints at the decoded next instruction(s) | V |
| D8 | pm:dbg has 2 sessions; Rosalina holds one (main.c pmDbgInit), so one is free for a short call. 0x101 DebugNextApplicationByForce queues the next application PM launches; 3 RunQueuedProcess debugs and starts it (pm `pmdbg.c`, `launch.c`). With an NS launch between them, the game is under the debugger before its first instruction | V (source); T |
| D9 | Thumb undefined-instruction exceptions report pc 2 short (Rosalina's "kernel bugfix for thumb mode") | V (source) |
| D10 | With DBG_SIGNAL_FAULT_EXCEPTION_EVENTS a debugged process's faults go to the debugger; DBG_INHIBIT_USER_CPU_EXCEPTION_HANDLERS keeps the app's own handler out; with neither the fault reaches the app's handler (libctru DebugFlags; Rosalina's defaults) | V (headers); T |
| D11 | svcOutputDebugString in a debugged process is a debug event that stops it until continued (Rosalina auto-continues and forwards them as `O` packets) | V (source) |

**Ways without the menu, ranked** (owner requirement): (1) the supervisor debugs the game itself (D3, D4) and serves its own GDB stub and snapshot command: no menu, no Rosalina state: chosen; (2) turning Rosalina's server on programmatically: no IPC, no config key, no hook (D1): not possible; (3) a boot setting: none (D1). A patched Rosalina from `/luma/sysmodules` would be GPL code changed here and kept in step with Luma: rejected. Only Rosalina has its `monitor` commands (handles, MMU, svc catching), HIO file access, several debuggees at once, and the menu's process list; none is needed here.

### Design

| Piece | Where | Does |
|---|---|---|
| `supervisor/gdbstub.c` | plain C (module and host test) | the GDB remote protocol over an abstract target: `?` `g` `G` `p` `P` `m` `M` `qSupported` `qXfer:features:read` (Rosalina's register layout: r0-pc, cpsr as 25, d0-d15, fpscr, fpexc) `qC` `qfThreadInfo` `qThreadExtraInfo` (priority, core) `H` `T` `c` `s` `vCont` `Z0`/`z0` `D` `k`, ^C, `O` packets, QStartNoAckMode; `s` with temporary breakpoints (`gdbstub_next_pcs`: ARM B/BL/BLX/BX/LDM pc/LDR pc/MOV pc with conditions, Thumb B/Bcc/BX/BLX/POP pc/BL pairs); breakpoints removed at every exit |
| `supervisor/dbg.c` | the module | the target over the kernel's debug SVCs (D3-D11); `sv_dbg_snapshot` (attach; registers, priority, core and stack top per thread as text lines and to `sdmc:/3ds/ctrdk/snap/snap_NNN.txt`, 16 kept; detach); launch under the debugger (D8) |
| `0x108 snap [stack=N] [nosave]` | server.c, port 5051 | the snapshot lines to the PC |
| `0x109 gdb [launch [switches]] [pid=N]` | server.c, port 5051 | attach (or terminate, GPU reset, launch under the debugger), a `gdb rsp` line, then RSP on the same socket until gdb detaches or the socket closes; the game is detached (running) in every case, and the watchdog's timer restarts |
| watchdog | wd.c | a snapshot before a relaunch of a process that still runs (`snap_on_hang=1`, the default); none before the reboot ladder (the game is not touched) |
| service `ctrdk:sv` command 2 | hb.c; client `ctrdk_supervisor_snapshot` | the app asks for a snapshot of itself (its PID by IPC_Desc_CurProcessId); reply: result, snap number, (tid, pc, lr, sp) for up to 14 threads |
| `CrashConfig.remote_threads` | crash module | a hang report whose own thread dump failed asks for the remote threads and prints `[CRASH] thread <name> (stuck): tid= pc= lr= sp= (remote)` (names from the registered threads' IDs); the stuck thread's pc, lr and sp then drive the stack scan |
| `devupdate.py debug ...`, `ctrdk_dbg.py`, `gdb/*.gdb` | PC | `snap` (symbolized: pc, lr, and stack words whose previous instruction is a BL/BLX in the ELF), `snaps` (fetch `@sv/snap`), `symbolize`, `pipe` (gdb: `target remote | devupdate.py debug pipe`), `serve --listen 2345` (any RSP client, e.g. `pc_sample.py`), `gdb` (batch: `--hang`, `--crash`, `--launch`, `--read SYM[:N]`, `--break 'LOC if COND' --hits N`, `--script F`, `--gdb-timeout`; or `--interactive`). The ELF: `--elf`, or `--build 747` in `build/elfs/<build>_<commit>.elf` |
| `debug=0` | supervisor.cfg | every debugger command answers `error 25`; no snapshot on hang; command 2 refused |

**Master switch.** On the game side every piece runs only with the supervisor link (dev build, Debug mode on, no kill switch: `plat_supervisor_link()`). The module exists only on a development console the owner set up. Nothing runs until the PC or the app's hang report asks; the stub runs on the server thread (no extra thread or port).

**Flows.**
- *Hang (supervisor watchdog):* no heartbeat change for N s -> the game is NOT ended: reboot ladder, then a relaunch after the reboot (`docs/archive/SUPERVISOR_PM_PANIC.md` section 6). The PC's loop collects `snap/` with the entry; `debug symbolize` names the frames.
- *Hang (in-app watchdog):* the report's thread dump fails (`f8c007f4`) -> `remote_threads` -> the supervisor attaches, reads, detaches, answers -> real PCs in `crash.txt`.
- *Interactive or scripted:* `debug gdb --hang` (or `--read`, `--break`); a gdb that ends or times out closes the link, and the supervisor detaches.
- *Boot crash:* `debug gdb --launch --crash --switches "..."`: the game starts under the debugger at its entry, runs to the fault, gdb reports it and every thread, then detaches; the fault happens again without the debugger and the app's own crash handler writes its report.

### State (2026-11-30)

- **Verified on the PC:** `libs/ctr-devkit/devupdate/test_ctrdk_dbg.py`, 12 tests: devkitARM's gdb 14 against the stub through `devupdate.py debug gdb` -> a mock supervisor (CDU1 header, `gdb rsp`) -> `gdbstub_host` (the same `gdbstub.c`, a mock target): target.xml accepted, two threads with their extra info, backtraces through CFI over the stub's memory, registers, a symbol read, a breakpoint hit with commands, `stepi` through the stub's `s`, debug strings as `O` packets, detach; 12 next-pc cases; snapshot parsing and the return-address scan; Luma dump parsing; svcheck on the built module, the LZSS port equal to the ELF's `.text`, broken copies refused. `devupdate.py selftest` 80 of 80. Builds: the module and the dev game.
- **Not run:** everything on the console (D5, the pc value of D6, D8, D10; the snapshot's stop time; the NS launch under the debugger; the SD route; autostart). Order: below.

### Console test order (lowest risk first)

Prerequisites: `export N3DS_IP=192.168.8.221`; this branch's dev CIA and module built (`tools/port3ds/build.sh --dev`, `tools/port3ds/build.sh libs/ctr-devkit/supervisor`); `B=<build>` (the number build.sh prints). Every command is `libs/ctr-devkit/devupdate/devupdate.py ...`.

1. Recover (owner): FBI > Titles > NAND > `0004013000FD8A02` > Delete Title; or Homebrew Launcher, Y, `devupdate.py bootstrap --cia build/3ds/game-dev/ttyd.cia`. Otherwise `devupdate.py push build/3ds/game-dev/ttyd.cia`.
2. `devupdate.py ping`; `devupdate.py log | grep "supervisor route"`: `route 0 ... block 0`.
3. `devupdate.py restart "svuninstall"`; `devupdate.py log | grep svuninstall`: `ok`.
4. `devupdate.py luma-dumps --last 4` (read-only; the two loader dumps parse as above).
5. Owner, once: power-on holding SELECT, enable "Enable loading external FIRMs and modules", save. `devupdate.py restart ""`; the log line says `luma external modules 1`.
6. `devupdate.py supervisor check build/3ds/supervisor/ctrdk-supervisor.cia` (`loads`), `devupdate.py files put build/3ds/supervisor/ctrdk-supervisor.cia`, `devupdate.py restart "svinstall"`, `devupdate.py log | grep -E "svinstall|route"`, `devupdate.py supervisor ping`. If the console stops: power-cycle (the marker blocks every start), `devupdate.py log` (`block 2`), `devupdate.py luma-dumps --last 2`, report.
7. `devupdate.py supervisor status`; `devupdate.py supervisor files ls @luma/arm11`; `devupdate.py supervisor title <ftpd title ID>`, then `devupdate.py supervisor launch`.
8. With the game running: `devupdate.py debug snap --build $B`, then `devupdate.py ping` (the game goes on); note `stopped_ms`.
9. `devupdate.py debug gdb --hang --build $B -o build/dbg_hang.txt`; `devupdate.py debug gdb --read <a global>:4 --build $B`.
10. `devupdate.py debug gdb --break '<a per-frame function>' --hits 3 --build $B`; then `devupdate.py ping`.
11. Watchdog snapshot: `devupdate.py supervisor watch 20`, `devupdate.py supervisor launch "crashtest=hang crashframe=600 wdog=0"`; after the relaunch `devupdate.py debug snaps --build $B`.
12. In-app hang report: `devupdate.py restart "crashtest=hang crashframe=600"`; `devupdate.py log --crash | grep remote`: `[CRASH] thread ... (stuck): ... (remote)`.
13. Boot crash: `devupdate.py debug gdb --launch --crash --switches "crashtest=segv crashframe=1" --build $B -o build/dbg_crash.txt`: SIGSEGV with the faulting pc, then the app's own crash report.
14. Last, autostart (owner): GodMode9 dump of the HOME Menu ExHeader to `sdmc:/3ds/ctrdk/autostart_base_exheader.bin`; Luma "Enable game patching" on; `devupdate.py supervisor autostart on`; power-cycle and, without starting TTYD, `devupdate.py supervisor ping`. Each escape once: power-on holding L+R (`supervisor ping` fails, the HOME Menu is normal); `sdmc:/3ds/ctrdk/noautostart` present (the same); SELECT menu, game patching off (the same). Then `devupdate.py supervisor autostart off`.
