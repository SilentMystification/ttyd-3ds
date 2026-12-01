# Next console session

One command runs every pending console test, ordered by value and safety, each step bounded. Manifest:
`tools/port3ds/console_session/next.json` (format of `session.py`; step definitions reused from `manifest.json`,
`smoke.json`, `ab_20261201.json`, `picacost.json`, `hangloc.json`). Estimated console time: **about 3 h 15 min**
(193 min; the per-step table is below). Nothing here was run: it was built without console access.

## What the owner does

1. On the PC: build the dev CIA from the `port3ds` tip that holds every switch below (`tools/port3ds/build.sh --dev`
   gives `build/3ds/game-dev/ttyd.cia`). Check the switches exist in `docs/PORT_3DS_SWITCHES.md`.
2. Console: power on, charger connected, Wi-Fi on (address 192.168.8.221), sleep timers off (the session needs
   about 3 h 30 min awake). The supervisor must be installed (one-time setup: `docs/PORT_3DS_CONSOLE_RUNBOOK.md`,
   "One-time owner setup").
3. Start TTYD from the HOME Menu once, with the dev server on (or start `ftpd` if only FTP is needed). Install by FBI
   (`tools/port3ds/fbi_install.py`) only if the dev server does not answer. After a console reboot the supervisor is
   gone until the game starts once.
4. Check the plan (touches nothing):

   ```
   python3 tools/port3ds/console_session/session.py plan --manifest tools/port3ds/console_session/next.json --with-destructive
   ```

5. The one command:

   ```
   python3 tools/port3ds/console_session/session.py run --manifest tools/port3ds/console_session/next.json \
     --ip 192.168.8.221 --owner-go --with-destructive
   ```

   `--with-destructive` adds the last step (X5, supervisor reboot). Leave it off to keep the console running at the end.
   Output goes to `build/console-session/<time>/`; `results/report.md` and `results/baseline.md` are written at the end.
   A part: `--only B0,PC` (step ids, groups such as `HS`, or phases S X A P H G N Z; the new steps GS GP NF HF BE can run alone: `--only H0,GS`). A stopped session continues with
   `run --resume --out build/console-session/<folder> ...`.

### Without the supervisor (`--no-supervisor`)

The supervisor is not installed (port 5051 does not answer). Start TTYD from the HOME Menu once (dev server on, port
5050). Then:

```
python3 tools/port3ds/console_session/session.py plan --manifest tools/port3ds/console_session/next.json --no-supervisor
python3 tools/port3ds/console_session/session.py run --manifest tools/port3ds/console_session/next.json \
  --ip 192.168.8.221 --owner-go --no-supervisor
```

- Installs use `devupdate push` (H0); every other run uses `devupdate restart "<switches>"`, then `devupdate log` until the
  `until` pattern (FTP takes over by itself when 5050 is gone). Files (crash.txt, gpuhang/*, collect paths) come over
  `devupdate files get`.
- Steps that call the supervisor are skipped with status `SKIPPED(no supervisor)` and listed at the end: X1, X2, X3, X4,
  X4p, X5 (supervisor status, terminate, relaunch, crash-screen check, ping, reboot). `plan --no-supervisor` shows them.
- Hang: when `latest.log` does not grow for `--stall-s` (90 s) or the dev server stops answering, the run ends as `hang`.
  The session waits up to `--hang-wait` (60 s) for the game's own recovery (recovery mode keeps the dev server up), pulls
  logs and dumps, and goes on with the next attempt or step. Without a terminate, the next `restart` relaunches the game.
- If neither the dev server nor FTP answers for `--unreach-s` (180 s), the session stops with "the console needs a power
  cycle" and a resume state. After the power cycle, start TTYD and run the same command with
  `--resume --out build/console-session/<folder>` (keep `--no-supervisor`).
- Time: about 3 h 5 min (185 min; the six supervisor steps are not in it).

Safety rules in the manifest: every step after H0 is gated on H0 (the dev CIA installed; no H0, no run on an old build);
the hang and never-run steps (HS GS GP PRO VTB NM NP NF HF BE) have `retries` 0; no step carries `gxthread=2` (C3 hangs the GPU; `gxsubmit=1` is allowed: it needs K, every config that has it also has `gxone=1 gxchunk=1`); a failed step ends
with `supervisor terminate --gpureset 2`; if the supervisor goes silent the session waits, asks for one reboot, then
stops with a resume state. The reboot (X5) is last on purpose: if it fails, nothing after it is lost.

## Steps, in order

Time: per run about 110 s (boot, warp, game frame 1201, fetch); hang runs 150 s (dump fetch, GPU reset). Every baseline
run ends at game frame 1201 (settle 1081, three 60-frame windows) or its 300 s timeout.

| Step | What | Runs | Est. | Decides |
|---|---|---|---|---|
| H0 | Install the dev CIA (Debug mode on: the `work/wait/gpu` columns exist only there) | 1 | 2 min | all |
| X1 X2 X3 | Supervisor status while the game runs; `supervisor terminate` (PM terminate + GPU reset: the process-end path with the pace hook running); launch again, must reach frame 61 | 3 | 2 min | exit/terminate sanity |
| B0 | Baseline D in gor_01, pik_00, battle, aaa_00 | 4 | 7 min | item 0.5: the true map numbers; replaces the boot-screen rows (`console_pulls/20261130_baseline`, ledger rows `pacing`, `gxchunk`, `gxthread`). Also the linear-memory stats: every Debug-mode log has `linstat` lines (free and largest linear block, top call sites) |
| K1 | PICA cost probe (`gpuprobe=cost`, `gpuprobe_cost.txt`: ns per pixel for target size x colour x depth x mode, ns per vertex) | 1 | 3 min | item 0.4: items 3, 6, 7 (VRAM, EFB size, present by transfer) |
| PC | Pacing: D, P, KP in gor_01 and battle | 6 | 11 min | `pacing` row (winner 1: delete `s_pacing`, keep `pace_before_present`; winner 0: delete the wait) |
| GC | gpuclean: D, gpustore, gpuclean in gor_01 and battle | 6 | 11 min | `gpuclean`, `gpustore` rows (item 4), and `gxflushrender` |
| HS | GPU-hang A/B: pik_00 five runs each of D and `vstrideold=1`, `gpuhangloc=32 gpudump=820`, retries 0 | 10 | 25 min | `vstrideold` row (D = short4 position, stride = sum; `vstrideold=1` = old short3). A hang is the result; `hangloc:` lines and `gpuhang/hang_f*_loc.txt` name the chunk; also the `gpuhangloc` row |
| GS | gxsubmit: K vs KS and I vs IS in gor_01, pik_00, battle (KS = K + `gxsubmit=1`, IS = I + `gxsubmit=1`; step GS of `ab_20261201.json` with `retries` 0). Never run on the console | 12 | 22 min | `gxsubmit` row, item 2.4: winner when `pace` lines show dropped 0, no `GPU hang`, and lower work/gpu ms in the same scene; also the `gxsubmit=N, 300 frames:` stats line (native share of records) |
| GP | gxsubmit with `pacing=1`: KPS (`gxone=1 gxchunk=1 pacing=1 gxsubmit=1`) in gor_01 and battle, read against KP of PC. Never run | 2 | 4 min | does native submit and the pacing wait work together (`pace` dropped 0, frame ms against KP) |
| PRO | Prologue scene (aaa_00 new game), D, `gxthreadstats=30 copystats=30 vramstats=30`, to game frame 6061 | 1 | 5 min | the fog counter and the copy-target numbers in the scenes with the flicker and the garble (#797); see the limit below |
| EB | efbpack: D, E1, E2, VT, EV2 in gor_01 and battle | 10 | 18 min | `efbpack` row (winner 2 or 1: packed layout becomes plain code; 0: delete it), `efb608` row (delete with efbpack), item 3.1 |
| VTB | vramtable: D, E2, vramtable with `vramstats=60 texstats=60`, retries 0 | 6 | 12 min | `vramtable` row (the table against E2) |
| NS | nspr: D and `nspr=1` in the pause menu (scene `pause_hw`, defined in the manifest: pause at game frame 900, after the console warp) and in battle | 4 | 7 min | `nspr` row |
| SC | sincosfast microbench: `calib calibonly=sincosf calibpmu`, rows `sincosf_newlib_pair` against `sincosf_port_pair` | 1 | 3 min | `sincosfast` row, first half (rule: `docs/PORT_3DS_SINCOS.md`) |
| SA | sincosfast A/B: D and `sincosfast=1` in gor_01 and battle | 4 | 7 min | `sincosfast` row, second half (only meaningful if SC wins) |
| NM | nmap: K and K+`nmap=1` in gor_01 and pik_00. Never run on the console; retries 0 | 4 | 8 min | `nmap` row, item 5 |
| NP | npcmemo: N and N+`npcmemo=1` in gor_01, pik_00, battle (N = `gxone=1 gxchunk=1 gximmfl=1 nmap=1 nanim=1 nspr=1 gxfifo=1`; never run on the console; retries 0) | 6 | 12 min | `npcmemo` row; also first console numbers of `nanim` and `nspr` in the N chain |
| NF | nmapfast: N vs N+`nmapfast=1` in gor_01 and pik_00 (N holds `nmap=1`). Never run; retries 0 | 4 | 8 min | `nmapfast` row: work ms of the native map part (uniform block, chunk-draw scale rows) |
| HF | hitfast: N vs N+`hitfast=1` with Mario walking in gor_01w and pik_00w (scenes `gor_01w`, `pik_00w` in the manifest: `padscript=wait*820,cr*50,cl*50` four times, so every window walks; the padscript of `docs/PORT_3DS_60FPS_PATH.md`, "Mario and partner hot spots", starts at 790, here 820 is after the console warp at 770-802). Never run; retries 0 | 4 | 8 min | `hitfast` row: work ms (rays: 50 to 30 us a ray in gor_01 on Azahar) |
| BE | Best config: N vs `best` = N + `nmapfast=1 npcmemo=1 hitfast=1 gxsubmit=1` (gximmfl is in N) in gor_01, pik_00, battle (static scenes: hitfast has no walking here). Never run; retries 0 | 6 | 12 min | the sum of the four switches: work, gpu and frame ms; decides whether all four winners go in together (run it only if NF, HF, NP and GS did not hang or crash) |
| X4 X4p | Crash screen (`crashtest=segv crashwait=60`); the supervisor must still answer | 2 | 2 min | crash-screen path |
| X5 | `supervisor reboot`; the supervisor must answer within 150 s | 1 | 3 min | reboot path |

Left out of `ab_20261201.json` to keep the session short: its HV step (`vshk120`, `gxvsh0`, 15 runs). Run
`session.py run --manifest tools/port3ds/console_session/ab_20261201.json --only H0,HV ...` if HS still hangs. HS uses
the same hang switches and the `vstrideold` pair as the first hang question.

Decision per row after the session (the lifecycle in `docs/AGENT_RULES.md`: winner stays as plain code, loser and its
`=2` verify are deleted, the removal row in `docs/PORT_3DS_SWITCHES.md` is filled): `pacing`, `gpuclean`, `gpustore`,
`vstrideold`, `efbpack`, `efb608`, `vramtable`, `nspr`, `sincosfast`, `nmap`, `npcmemo`, `gxsubmit`, `nmapfast`, `hitfast`. `gpuhangloc` is removed after
the hang is located. Item 8 (`gpucore=1`): every `pace` line also carries the retrace wake latency (vblank thread's tick
against the tick the sleeping thread runs again), for the game thread and the render thread's vblank wait: `wake g A/M/L
r A/M/L` (average us, max us, wakes later than 1 ms in the window; g = game thread, r = render thread). `baseline.md` shows them as the wake columns. Move the vblank
thread to core 1 only if the game wake average is over 0.2 ms or `late` is not 0 in B0/PC; otherwise `gpucore=1` has no
latency to win. The first-pass rule for a pair: the winner has the lower frame ms and work ms in the two scenes
with the same or lower GPU ms, and no `GPU hang` or `[CRASH]` line; the D repeat inside each group shows the noise.

## gxsubmit, nmapfast, hitfast

The ledger rows exist in `docs/PORT_3DS_SWITCHES.md` (all merged into `port3ds`). Steps GS and GP (gxsubmit; GS comes from
`ab_20261201.json`), NF (nmapfast), HF (hitfast) and BE (the best config) are in the table above. Order: GS and GP follow
HS (hang first), before PRO; NF, HF and BE follow NP, before the crash screen. Configs added in `next.json`: `KPS`, `Nfast`,
`Nhit`, `best`; scenes `gor_01w`, `pik_00w`. If any of these steps shows a hang or a crash, stop BE and use the single
steps' numbers. Winner per row: lifecycle in `docs/AGENT_RULES.md`.

## Limits to know

- **Prologue:** a switch string is limited to 752 bytes (`devupdate.py` `MAX_ARGS`) and `padscript` has no repeat, so the
  scripted A presses (every 100 frames from frame 1450) run out at about game frame 6050. PRO therefore covers the
  page curl (3880-4120) and the logo and ocean (4300-5100), not the ship scene (6400-8300). For the ship scene press A
  by hand after the script ends, or add a `padfile` to the loop entries (not done).
- **Exit and reboot code:** the branches `exitfix` and `rebootsvc` are not in the repository, so the manifest drives only
  what the supervisor offers (terminate, launch, crash screen, reboot). Exit to HOME and "Reboot Game" need a hand test
  (below).
- `pause_hw` pauses at game frame 900 (the console warp is at 770-802); the window ends at 1081, 1141, 1201 show the
  pause menu. If the log shows no `warp:` line before frame 900 the scene is wrong.
- All times are from earlier sessions (boot and warp 40-60 s, windows 30-45 s, hang dump fetch extra); a slow Wi-Fi link
  stretches them. The worst case with every timeout and retry used is far longer; use `--only` to cut a session short.

## Manual checks (eyes on the console)

Do these while the session runs or after it. The game is in the dev build, so the options menu is the Select menu
(ZL+SELECT).

1. **Texture garble in the prologue world map** (PRO, game frames about 3880-4120, page curl and world map): the owner saw
   garbled textures there on #797. Note the frame (the `copystats` and `vramstats` lines in `latest.log` carry the frame
   numbers). Compare with the `vramtable` run if garble shows (copy targets in VRAM against linear).
2. **Fog flicker behind the logo and in the ship scene** (PRO, 4300-5100, and by hand for 6400-8300): flicker on and off
   with the fog counter in the `gxthreadstats=30` lines; note which window.
3. **Exit to HOME:** HOME button, close the game. It must return to HOME without a crash screen (the #797 bug: a data
   abort in `gspIsPresentPending` on the vblank thread after GSP closed). Do it from the options menu (Exit) and from a
   running map.
4. **Reboot Game** (options menu): the game must restart by itself, no crash, no hung console.
5. **Crash-screen exit:** during X4 (60 s on the crash screen) press the exit key; it must return to HOME and the
   supervisor must answer again (X4p).
6. **Options menu look:** two rows per option, cyan selection, an uptime row, the region on the build row.
7. **Stereo with `efbpack=2`** (D24 depth sampling): after the session, `stereoforce=1` or the slider up in a map on the
   efbpack winner; look for wrong depth in the warp.
8. **Pause menu with `nspr=1`:** the sprites in the pause menu must look the same as in D (the run shots are not taken;
   open the pause menu once by hand with `nspr=1`).

## Results go to

`build/console-session/<time>/results/report.md` (steps, hang lines, pace, VRAM), `baseline.md` (frame, work, wait, gpu
ms per scene and config), `fetched/gpuprobe_cost.txt`, `fetched/calib.txt`, `fetched/gpuhang/`. Fill the ledger rows
named above; update `docs/PORT_3DS_60FPS_PATH.md` items 0.5, 1.3, 2.1, 3.1, 4.1 with the numbers.
