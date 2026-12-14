# Azahar sanity checks of the switches merged on 2026-11-30

Purpose: the Azahar step of the switch lifecycle (docs/AGENT_RULES.md, "Switch lifecycle"). These results are **not
decisions**. Azahar only shows that a switch runs and keeps the picture. The console A/B decides. Azahar times are
ratios between two runs of one build, not console times.

Build: port3ds `bec06f95` (includes `881569b7`), release LTO CIA (`TTYD_CCACHE=1 tools/port3ds/build.sh`), build #805.
`tools/port3ds/build.sh --dev` also built clean. Worktree `.claude/worktrees/sanity-20261130` (disc hard-linked from the
main checkout). At most 2 Azahar instances ran at the same time. Other agents used the machine during the runs, so the
timings are rough.

Abbreviations: K = `gxone=1 gxchunk=1`. I = `gxone=1 gxchunk=1 gximmfl=1` (hw_baseline `I`). Scenes come from
`gx_perf_ab.SCENES`. battle = `map=gon_02 story=30 battle=1 btlauto=perfect`. determ = `determ_ab.py`, shots 780-785.

## Result table

| Switch | Verify run (counters) | determ (A vs B, shots 780-785) | Azahar-only magnitude (`gx_perf_ab`, core-0 busy ms, A -> B) | Sanity verdict |
|---|---|---|---|---|
| `nmap=2` on K | gor_01, usu_00, battle reach frame 841. `state checks ... differ 0` in every window (gor_01 4 windows, usu_00 3, battle 3). **`batch checks` differ is not 0**: gor_01 16/0/5/1, usu_00 4/40/35, battle 85/6/80 (of 1.7k-20k checks per window). No `nmap verify: item`, no `bake refused`. | - | - | **FAIL (batch-token check)**, state check passes. See "Findings" 1. |
| `nmap=1` on K | gor_01 frame 841: `native 13740` per 60 frames, `mesh hit 13483 learn 0 miss 1`, bakes refused 0, arena 448 KB. `gxchunk frame 840 ... differ 0 ... records over 0`. | gor_01 6/6, usu_00 6/6, battle 6/6 identical (K vs K+nmap=1) | gor_01 36.0 -> 31.9 (-4.1); usu_00 33.9 -> 32.6 (-1.3) | Runs, picture identical. Console list: yes, but see the nmap=2 finding. |
| `nanim=2` on I | gor_01, pik_00, battle frame 841. `nobj frame N: ... verify checks ... differ 0` in every line (totals at 841: gor_01 5954, pik_00 10396, battle 13267 checks, 0 differ). No `nobj verify:` warning. | - | - | PASS |
| `nanim=1` on I | gor_01 frame 841: 46 native draws per frame (624 vertices for 624 GX vertices, 840 indices), fallback bake 0, cpu 0. | gor_01 6/6, pik_00 6/6, battle 6/6 identical (I vs I+nanim=1) | gor_01 35.7 -> 34.7 (-1.0); pik_00 43.2 -> 36.1 (-7.1, noisy: other load) | PASS |
| `gxfifo=2` | gor_01 (D), pik_00 (D), gor_01 (K) frame 841: `gxfifo frame 781: verify 4.67M-4.70M checks, 0 mismatches (total)` | - | - | PASS |
| `gxfifo=1` | - | gor_01 6/6, pik_00 6/6 identical ("" vs gxfifo=1) | gor_01 (D) 32.0 -> 30.4 (-1.6) | PASS |
| `gxown=60` census | gor_01 (`gxownmode=2`), pik_00, battle with `gxone=1 gxchunk=1 gximmfl=1 gxthread=0 gxown=60 gxthreadstats=60`. The census prints and `gxown_report.py` parses it. **All 24 `[GXOWN] check` lines are `BAD`** (`ref 0`, `nested 351360`). pik_00 and battle hit the 300 s limit near or at frame 1501 (slow under the census; no crash); the census windows after 1141 are complete. | - | top subsystems below | Census runs: PASS. `gxownmode=2` check: **FAIL (tool bug)**. See "Findings" 2. |
| `gpustore=1` | - | gor_01 6/6, battle 6/6 identical ("" vs B) | - (cache switch; Azahar has no cache) | PASS |
| `gpuclean=1` | - | gor_01 6/6, battle 6/6 identical | - | PASS |
| `gpuplace=1` | - | gor_01 6/6, battle 6/6 identical | - | PASS |
| `peekinval=1` | - | gor_01 6/6, battle 6/6 identical | - | PASS |
| `pacing=1` | gor_01 frame 841: 23 `pace 1:` windows, shown 816, game frames 815 (difference at a window edge), dropped 0, vblank waits 0 | gor_01 6/6, battle 6/6 identical ("" vs pacing=1) | - | PASS |
| `gpufinite=0` (default 1) | - | gor_01 6/6, battle 6/6 identical ("" vs gpufinite=0) | - | PASS |

Every determ shot had content (gor_01 91.6 % of pixels off the commonest colour, pik_00 73 %, usu_00 72 %, battle 80-84 %).

## gxown census: top subsystems by GX callback time (per frame, Azahar, frames 1141-1501)

The callback ms come from callback ticks that the census hooks inflate. Use them for ranking only (handoffs/gxown2.md,
"Risks"). The shares use `--gx-ms 26.6` for gor_01 and the callback-ms sum for the other scenes.

| Scene | 1 | 2 | 3 | 4 | 5 |
|---|---|---|---|---|---|
| gor_01 | map 16.4 ms (mapDispMapGrp 8.8, mapDispMapObj 7.6) | characters: npc 8.8 | shadows 4.0 | characters: mobj 1.5 | characters: party 1.3 |
| pik_00 | map 27.2 ms (57 %) | characters: mobj 10.8 (23 %) | characters: npc 2.5 | shadows 2.3 | characters: party 1.7 |
| battle | map 10.6 ms (53 %) | characters: battle unit 5.3 (27 %) | window 1.4 | shadows 1.2 | battle UI 0.8 |

gor_01 also has an `(table full)` owner row (1090 events per frame): the 64-entry return-address table overflowed.

## Findings (no code changed)

1. **nmap=2 batch-token mismatches.** `gx_ret_vmesh` (port3ds/game/gx/gx_ret.c:335-343) counts `vtokdiff` when the
   gxbatch token that the GX path opens differs from the token learned on the previous draw. Example lines (gor_01):

       #350 nmap verify: state checks 23541 differ 0 | batch checks 20062 differ 16
       #413 nmap verify: state checks 13740 differ 0 | batch checks 13736 differ 5
       #402 nmap verify: state checks 7560 differ 0 | batch checks 7555 differ 80   (battle)

   Likely cause: the gxdlcache batch of those lists was re-formed or recycled between two draws (handoffs/nmap.md,
   "Risks": a recycled slot fails the member compare and relearns). With nmap=1, a wrong reuse is caught by
   `bat_open`'s checks (gor_01 nmap=1: `mesh hit 13483 miss 1`), and the determ shots are identical. Thus the
   mismatch is most probably a token change, not a wrong draw. But the handoff's pass rule (`differ 0`) is not met.
   Before the console A/B, the planner must decide whether the check must tell a relearn apart from a real
   mismatch, or whether nmap goes to the console as it is.
2. **gxownmode=2 check is always BAD.** Example: `#1337 [GXOWN] check 1260 draws 324280 ref 0 unbalanced 0
   open_at_enter 0 nested 351360 depth 0 BAD`. Likely cause: `ref = diff(gx_stat_draws, s_vd0)` (gx_own.c:292).
   `s_vd0` is set only at init (gx_own.c:346) and is never advanced per window. Also, `gx_stat_draws` is reset to 0
   at every frame end (gx_draw.c:3105, `gx_stat_draws = gx_stat_vertices = gx_stat_copies = 0`), but gx_own.c treats
   it as monotonic (its header comment). Thus `ref` is not the window's draw count. `unbalanced 0`,
   `open_at_enter 0` and `depth 0` are correct. `nested` counts the hooks that were ignored inside lists (it is
   information, not an error). The census counts use `diff()` per hook. A reset between two hooks loses the draws
   of that interval, so the `dsh` column can be a little low.
3. Timeouts under load: `gx_perf_ab` at its default `--long 100` timed out on some runs (nmap gor_01 A, nanim
   gor_01 B) while 2 instances and other agents' instances ran. A rerun with `--long 200` passed. The gxown census
   runs need more than 300 s for 1501 frames in pik_00 and battle.

## Console A/B list after this check

The switches that ran correctly in Azahar are `nanim`, `gxfifo`, `gpustore`, `gpuclean`, `gpuplace`, `peekinval`,
`pacing` and `gpufinite`. `nmap=1` is identical, but its `nmap=2` batch check is open (finding 1). `gxown` is a
debug-mode census tool, not an A/B switch. Its verify mode needs the fix in finding 2.

## Exact commands

From the worktree root. The CIA is `build/3ds/game/ttyd.cia`. A second worktree (`sanity-20261130b`, its own
Azahar profile) ran the run_azahar, census and perf runs with `--build` pointing at the same CIA.

    TTYD_CCACHE=1 tools/port3ds/build.sh --dev
    TTYD_CCACHE=1 tools/port3ds/build.sh

    # verify / counter runs (each followed by a copy of build/azahar-last/game_log.txt)
    R="python3 tools/port3ds/run_azahar.py --build build/3ds/game/ttyd.cia --long 300"
    $R --frames 841 --switches "<scene> gxone=1 gxchunk=1 nmap=2 gxthreadstats=60"              # gor_01, usu_00, battle
    $R --frames 841 --switches "map=gor_01 story=30 gxone=1 gxchunk=1 nmap=1 gxthreadstats=60"
    $R --frames 841 --switches "<scene> gxone=1 gxchunk=1 gximmfl=1 nanim=2 gxthreadstats=60"   # gor_01, pik_00, battle
    $R --frames 841 --switches "map=gor_01 story=30 gxone=1 gxchunk=1 gximmfl=1 nanim=1 gxthreadstats=60"
    $R --frames 841 --switches "<scene> gxfifo=2 gxthreadstats=60"                              # gor_01, pik_00
    $R --frames 841 --switches "map=gor_01 story=30 gxone=1 gxchunk=1 gxfifo=2 gxthreadstats=60"
    $R --frames 1501 --switches "map=gor_01 story=30 gxone=1 gxchunk=1 gximmfl=1 gxthread=0 gxown=60 gxthreadstats=60 gxownmode=2"
    $R --frames 1501 --switches "<scene> gxone=1 gxchunk=1 gximmfl=1 gxthread=0 gxown=60 gxthreadstats=60"   # pik_00, battle
    python3 tools/port3ds/gxown_report.py --log <log> --elf build/3ds/game/ttyd.elf --from 1141 [--gx-ms 26.6] --md <scene>.md
    $R --frames 841 --switches "map=gor_01 story=30 pacing=1 gxthreadstats=60"

    # identity
    D=tools/port3ds/determ_ab.py
    python3 $D --a "gxone=1 gxchunk=1" --b "gxone=1 gxchunk=1 nmap=1" --scenes gor_01,usu_00,battle
    python3 $D --a "gxone=1 gxchunk=1 gximmfl=1" --b "gxone=1 gxchunk=1 gximmfl=1 nanim=1" --scenes gor_01,pik_00,battle
    python3 $D --a "" --b "gxfifo=1" --scenes gor_01,pik_00
    python3 $D --a "" --b "gpustore=1" --scenes gor_01,battle
    python3 $D --a "" --b "gpuclean=1" --scenes gor_01,battle
    python3 $D --a "" --b "gpuplace=1" --scenes gor_01,battle
    python3 $D --a "" --b "peekinval=1" --scenes gor_01,battle
    python3 $D --a "" --b "pacing=1" --scenes gor_01,battle
    python3 $D --a "" --b "gpufinite=0" --scenes gor_01,battle

    # rough magnitude (Azahar-only)
    P=tools/port3ds/gx_perf_ab.py
    python3 $P --repeat 1 --scenes gor_01,usu_00 --a "gxone=1 gxchunk=1" --b "gxone=1 gxchunk=1 nmap=1"
    python3 $P --long 200 --repeat 1 --scenes gor_01 --a "gxone=1 gxchunk=1" --b "gxone=1 gxchunk=1 nmap=1"
    python3 $P --repeat 1 --scenes gor_01,pik_00 --a "gxone=1 gxchunk=1 gximmfl=1" --b "gxone=1 gxchunk=1 gximmfl=1 nanim=1"
    python3 $P --long 200 --repeat 1 --scenes gor_01 --a "gxone=1 gxchunk=1 gximmfl=1" --b "gxone=1 gxchunk=1 gximmfl=1 nanim=1"
    python3 $P --repeat 1 --scenes gor_01 --a "" --b "gxfifo=1"

Not run here (left for later or for the console): the nmap/nanim map sweeps, gw_diff, stereo_ab, the GPU-hang run,
the gpuplace K/vramtex determ variants and `gpuplacek`.

## Exit paths in Azahar (exitcheck, 2026-12-01)

Dev 3dsx, Debug mode on. Recipes (no new switch needed), all with `map=gor_01 determ gxthreadstats=60`:

- Exit to Home Screen: `padscript=wait*700,select*3,wait*30,down*3,wait*10,a*3,wait*10,a*3`
- Reboot Game: `padscript=wait*700,select*3,wait*30,a*3,wait*10,a*3`
- Crash exit: `nodevupdate crashtest=fatal crashframe=300 crashwait=5` (`segv` does not work: Azahar logs the unmapped write and continues; with devupdate on, a crash goes to recovery mode instead of the exit). Use `--until NEVERMATCH --timeout 50` so run_azahar does not stop the emulator at the match.

Azahar does not close or relaunch the title after the app ends; it stays open on a black screen. Reboot Game ends the process (OSResetSystem, then plat_quit(1)) but Azahar does not start the title again.

## Exit paths: order and tests (hangstall, 2026-12-01)

Owner requirement: the game always ends on the HOME Menu without a system restart, on every exit path, also with a
hung GPU. Console #964: after a GPU hang the crash-screen exit needed a system restart, and the next start hung at its
first frame (`hang_f0_r1`, three resets did not help) although the start-up probe answered.

Common last step of every path: `plat_gpu_exit_release` (port3ds/plat/gpu.c, once per process, bounded about 3 s):
render thread parked at its next GPU step (`s_dead`), vblank thread stopped (500 ms join), GX queue waited for
(600 ms); a queue that does not finish or an overdue fence counts as a hung GPU: `gpureset_core` (stop libctru's
queue, `GSPGPU_ResetGpuCore`), probe list (`gpureset_probe`, 200 ms), a second reset and probe if it did not answer;
then `gfxExit`, whose `gspExit` unregisters the interrupt queue and releases the GSP right. The GSP steps run on a
helper thread waited for at most 2.5 s. Log lines: `gpu: exit (<path>): GX queue ..., no reset | GPU reset`,
`gpu: exit reset: GSPGPU_ResetGpuCore ..., probe list answered|NOT answered`, `gpu: exit: GPU handed back in N ms`.

| Path | Entry | Order |
|---|---|---|
| Options menu: Exit to Home Screen | menu.c `leave` (options saved, card write waited up to 10 s) -> `plat_quit(0)` | plat_quit (below) |
| Options menu: Reboot Game | game `OSResetSystem` -> `plat_quit(1)` (chainloader to itself) | plat_quit |
| HOME button, Close | `aptMainLoop` false: APT ONEXIT hook (render thread held, a parked record dropped, waited up to 4 s) -> vi.c / options menu `plat_shutdown` -> `plat_quit(0)` | plat_quit |
| Sleep, then close; power button | sleep: ONSLEEP hold, ONWAKEUP release (no exit); the close or power-off then comes as the APT exit request above | plat_quit |
| devupdate relaunch / restart | `on_relaunch` -> game thread at its next frame (`plat_devupdate_frame`) -> `plat_quit(1)`; the library's relaunch deadline -> `crash_recovery_exit` -> crash exit; guard 15 s | plat_quit, else crash exit |
| gpuprobe / calib modes | START -> `plat_quit(0)` (no gpu_shutdown registered: the modes own gfx) | plat_quit; `plat_gpu_exit_release` still waits for the queue and resets a hung GPU |
| User error screen (no disc, ...) | `plat_user_error` -> `message_screen` (gpu_shutdown, console, START) -> `gfxExit` -> `exit(0)` | gpu_shutdown (hung: release) |
| Crash screen: fatal, data abort, svcBreak, watchdog / GPU hang | crash report -> SCREEN hooks (console lock, `gpu_abort`: GX queue unbound, render thread parks at its next GPU step; log sync) -> screen -> START or `crashwait` -> REPORT_END (audio) -> `crash_exit_process` | crash exit (below) |
| Recovery mode exit key | START in the crash wait, the watchdog's START poll, or the PC's request -> `crash_recovery_exit` -> `crash_exit_process` | crash exit |

plat_quit: `crash_wd_quiesce` -> console halt (the log writer stops drawing) -> gpu_shutdown [render thread idle (3 s);
clean: gxsubmit queue (2 s), vblank stop, `C3D_Fini` on a helper (4 s), `gfxExit`; hung or `C3D_Fini` stuck:
`gpu_abort` + `plat_gpu_exit_release`] -> vblank stop -> `plat_gpu_exit_release` (no-op after a clean shutdown) ->
core-1 limit restored -> devupdate stopped -> card queue flushed -> log stopped and closed -> chainloader (relaunch)
-> `exit(0)`: atexit (ndsp, soc), `aptExit` (APT closes the application; chainload) -> process end.

Crash exit (`crash_exit_process`, libs/ctr-devkit): guard 12 s -> save hold (1 s) -> watchdog deadline 6 s -> EXIT
hooks: `plat_gpu_exit_release` (first), core-1 limit, log close -> watchdog deadline 4.5 s -> `aptExit` ->
`svcExitProcess`. A hook or `aptExit` that does not return: the watchdog (Debug mode) or the guard ends the process.

Tests (Azahar, dev 3dsx builds #980 and #981 of branch hangstall; recipes as above, `map=gor_01 determ gxthreadstats=60`):

| Path | Recipe | Azahar result | Console |
|---|---|---|---|
| Exit to Home Screen | padscript above | log: `menu: exit to the HOME Menu`, `gpu: exit (plat_quit): GX queue idle, no reset`, `handed back in 0 ms`, `cpu limit: ...`; Azahar stays on a black screen. One of two runs Azahar itself ended with status 139 after the process ended (the base build stayed open in its one run; the Reboot Game run of the base build also ends Azahar, status 134: an Azahar exit fault) | exitcheck X1 |
| Reboot Game | padscript above | log: `OSResetSystem`, `gpu: exit (plat_quit): GX queue idle, no reset`, `handed back in 0 ms`; Azahar ended with status 134 (base build: the same) | X2 |
| HOME Close, sleep, power | not scriptable in Azahar | - | X3, X4, X5 |
| Crash screen (fatal) | `nodevupdate crashtest=fatal crashframe=300 crashwait=5`, `--expect-crash --until NEVERMATCH` | `[CRASH] exiting the process`, `gpu: exit (crash exit): GX queue idle, no reset`, `handed back in 50 ms` | X6 |
| Crash screen after a GPU hang | `map=gor_01 story=30 gpuhangtest=800 gpuhangrecover=0 nodevupdate crashwait=5`, `--expect-crash --until NEVERMATCH --long 120` | 3 resets (fence wait), `the GPU hung again after 3 resets`, watchdog crash screen, then `gpu: exit (crash exit): GX queue idle, fence overdue, GPU reset`, `exit reset: GSPGPU_ResetGpuCore 0, probe list answered (88 us)` (#980), `handed back in 133 ms` | X7 |
| Recovery exit key | needs START after the crash (padscript stops with the game thread) | not run | X8 |
| devupdate relaunch | - | not run | X9 |
| gpuprobe, calib | `gpuprobe` / `calib`, START | not run | X10, X11 |

Console manifest of these checks (manual actions, owner-gated): `tools/port3ds/console_session/exitcheck.json`.
