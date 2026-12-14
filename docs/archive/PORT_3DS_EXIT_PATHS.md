# Exit paths and hang classes

Status: 2026-12-05. Code only (compile checked, not run on a console or in Azahar).
Rules: every exit ends on the HOME Menu or in a devupdate relaunch, never a system restart (one exception, below).
One bounded shutdown for all paths: the exit controller `port3ds/plat/exitctl.c` (states E0 to E9, see
`docs/archive/PORT_3DS_EXIT_ROOTCAUSE.md`). Nobody waits for a person.

## Hang classes: the final path

Every detected hang takes the same path: the detector (the watchdog thread of `libs/ctr-devkit/crash`, which uses no
game thread, no log writer and no GPU) starts a hang report (bounded, ring and screen first, no card write when the
card is suspected) -> a bounded wait (`hangwait`, default 30 s; recovery mode: `recoverywait`, default 600 s) ->
`on_exit_request` -> `plat_exit_from_crash` -> `plat_exit_request` with a `HANG_*` reason and the RECOVERY flavour ->
E0 to E9 -> HOME Menu, or, with the `devupdate` switch, a relaunch of the title with plain arguments (the test
switches of the run that hung are not replayed). `lastexit.txt` names the reason; the next boot logs `lastexit: ...`
with `reason HANG_...` and `total N ms`.

| Class | Detector | Reason in lastexit | Test |
|---|---|---|---|
| game thread: no frame (deadlock, endless loop, wait that never ends) | watchdog, `wdog` s (default 10; 60 s when no vblank tick either) | `HANG_FRAME` | `hangtest=main`, `crashtest=hang` |
| game alive but slow, log flood | progress watchdog: fewer than `slowframes` (30) frames in `slowdog` s (60), generous (0.5 fps) | `HANG_SLOW` | `hangtest=slow slowdog=10` |
| no frame since start | watchdog, `bootdog` s (300) | `HANG_BOOT` | none (a boot hang) |
| log writer stuck (card, socket) | health check, once a second: queue has lines and the tail does not move for `logdog` s (30) | `HANG_LOG` | `hangtest=log logdog=8` |
| GPU hang (fence wait) | resets first (`gpuhangrecover`); then the watchdog (frames stop); the fence wait itself at 2x `wdog` (30 s at least) of owned time | `HANG_FRAME`, or `HANG_GPU` from the wait | `gpuhangtest=N` |
| gxsplit decode thread stuck | `wait_pos` -> `plat_fatal` -> crash report -> bounded wait `crashwait` -> exit | `CRASH` | none |
| render, decode, audio thread stuck | the game thread waits on it: no frame -> `HANG_FRAME` | `HANG_FRAME` | |
| exit itself stuck | the guard thread (HARD_BOUND + 3 s) -> `plat_exit_terminal` (record through a bounded helper, GPU reset when owned, aptExit bounded, end) | `TERMINAL` line in the record | |
| recovery mode with nobody asking for an exit | `recoverywait` s, extended while a push runs | the hang class, else `HANG_RECOVERY` | `crashtest=fatal recoverywait=8` |
| crash (fault, fatal, svcBreak) | exception handler | `CRASH`, `FATAL` | `crashtest=...` |
| whole console hang (kernel, bus) | nothing on the ARM11 can act. Opt-in supervisor and the untested ARM9 path (`libs/ctr-devkit/arm9link`, `third_party/luma-watchdog`) only; unchanged | none | |

Bounds that did not exist before: the crash screen wait with a negative `crashwait` waited for ever (a bug: the
unsigned compare); it now means no wait. Recovery mode waited for ever; now `recoverywait`. The watchdog's START poll
after a missed report deadline waited for ever; now the same bound.

The one exception to "no system restart": the devupdate `reboot` command with a proven-dead GPU (a fence wait is
overdue, `plat_gpu_hung`): `DEVUPDATE_REBOOT`, NS_RebootToTitle in E9, then the hardware reset. With a healthy GPU the
command is now `REBOOT`: the bounded exit with the RESTART flavour and a relaunch of the title (the Reboot Game path).

## Switches (Debug mode)

`wdog=S` (10), `slowdog=S` (60), `slowframes=N` (30), `bootdog=S` (300), `logdog=S` (30), `hangwait=S` (30),
`recoverywait=S` (600), `crashwait=S` (300), `hangtest=main|slow|log[:FRAME]` (makes the hang on purpose, default
frame 120). The frame path pays one counter store (`plat_wd_progress`) as before. The detector thread runs in Debug
mode only (the owner's rule: nothing in the background with Debug mode off); a retail build still ends a crash screen
after `crashwait`, but a hung game there is ended only by the user (HOME).

## Audit (what happened before this change)

| Class | Detected by | Reached exitctl | Bounded | End |
|---|---|---|---|---|
| main thread stuck | watchdog, Debug mode only (`crash.c` `watchdog_main`) | yes after the report, reason `WATCHDOG`/`CRASH` | the report 5 s; the screen wait 300 s | HOME; with devupdate: recovery mode, no bound |
| slow, heartbeat moves | nothing | no | no | none |
| GPU hang | gpu.c fence wait: dump, up to 3 resets in 10 s; then the watchdog | yes (watchdog) | no bound without the watchdog | as above |
| gxsplit stuck | `plat_fatal` after 60 stuck polls | yes via crash | screen wait | as above |
| log writer stuck | nothing; crash path wrote to the card and could block | no | the report deadline only | none |
| render, decode, audio stuck | only through the frame stall | yes | | |
| exit stuck | per-state bounds, guard thread, terminal path (record write could block on a stuck card) | yes | yes except the record write | HOME |
| recovery mode | none: the server stayed up until a PC command | yes on a command only | no | waited for ever |
| whole console | none | no | no | needs a person |

## HOME Menu, sleep and the exit while suspended (2026-12-05, branch home-suspend-fix)

Every watchdog treats "the app is away" (libctru `aptIsActive()` false, the lid closed) as no time passing; `crash_away()` in
`crash.c` is the one test (a Debug-mode switch can fake it). A stay of any length ends in a clean resume or a clean Close.

| Watchdog | During a long HOME or sleep | Gap that was fixed |
|---|---|---|
| frame, progress (slow), boot, app health (log writer) | exempt; counters restart each second while away | the log health counter kept its count across the stay |
| crash screen and recovery waits (`screen_wait`, `hangwait`, `recoverywait`) | the clock restarts while away | they ran down in HOME and ended the run |
| owned clock (fence wait 10 s, 30 s; gxsplit stuck 3 s; deadlines) | stands still while not owned | a fold after a long gap counted the whole stay as owned time; now folded at 60 Hz by the vblank thread and a gap over 5 s counts as nothing |
| supervisor heartbeat | `PAUSED` also while `!aptIsActive()` (not only after the game thread's hook) | a game thread inside a load when HOME was pressed left the supervisor's timer running |
| ARM9 link (`A9L_F_PAUSED`) | set by the game thread's hook only (gpuown.c); unchanged | none found in this repo; the ARM9 side is not in it |

Exit while suspended (HOME, Close): E1 now opens the GPU fences (`exitgpu_open_fences`: `plat_gpu_closed` and the render
thread's discard flag) when the exit starts unowned. Before, the game thread (`plat_gpu_sync`) and the decode thread
(`gxback`, core 2, a frame-end fence wait) waited for a fence that cannot complete without the GPU right, until E4; E2 and E3
each ran out and the decode thread was still alive when the process ended (kernel fault on core 2). E3 now names the threads
it left, E4 joins them again once, and the record says whether they ended.

Tests (Debug mode): `hangtest=home:FRAME:SECONDS` (a fake stay), `hangtest=homeclose:FRAME` (the APT exit while away).
