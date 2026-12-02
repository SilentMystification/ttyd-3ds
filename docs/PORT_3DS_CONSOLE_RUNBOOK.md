# 3DS port: console session runbook (New 3DS)

Written 2026-11-27 for the first console session after the unattended work. One ordered session gives the most data. Order: (a) probe + calib + baseline, (b) GPU-hang survival, (c) gor_01 hang bisect, (d) new defaults and A/B pairs, (e) updater screen, deterministic CIA, supervisor. The order is the one the owner agreed (owner-questions item 2). Details of each tool are in the docs named at each step; this file only orders them and gives the exact commands.

## Rules for the whole session

- **Every console push needs the owner's explicit go.** `push`, `restart`, `files put`, `queue start`, `supervisor ...` and the Select-menu actions all change the console. Ask once per step block, not once per command; no automatic push loops. Building on the PC needs no go.
- **No sleep or poll loops.** Use one blocking call: `run_hw.py --no-send --until "<regex>" --timeout N` follows the live log and returns when the pattern shows (or on timeout). For a probe mode that has no live log, one `devupdate.py log` after the stated time.
- **Unattended sessions need Debug mode on** (one-time setup below). Debug mode off (`retail=1`, `debug=0`, the Options setting off, a tagged release under "auto", or a `TTYD_RETAIL` build) has no update server and no supervisor heartbeat, and ignores the `devupdate` switch and the "Update server" option. Only the test escape `retailkeep=...,devupdate*` keeps the server in such a run, so every `push` or `restart` of a retail build or a `retail=1` run carries `devupdate*` in its `retailkeep=` list; without it the remote session ends at that launch. A HOME Menu start in Debug mode off has no server: recover with a HOME start of a build in Debug mode on (the stored setting "on" covers every build but `TTYD_RETAIL`), FBI (`tools/port3ds/fbi_install.py`), or `debug=1` in `sdmc:/3ds/ttyd/debug3ds.txt`.
- The console is at `192.168.8.221`. The ARP entry needs about 20 s to warm up: retry a refused first call. Keep it on the charger, lid open.
- Add `fastboot` to every manual `restart` (it presses A through the title cards; `hw_baseline.py` and `run_hw.py` add it themselves, plain `devupdate.py restart` does not).
- No game assets in a CIA: the disc image is at `sdmc:/3ds/ttyd/game.iso`.
- A crash or hang that stops the game: the updater's recovery mode still answers. `$D report --out build/devupdate-last/report.txt`, then `$D restart "<next switches>"`. A frozen console: hold POWER, start the dev CIA from the HOME Menu (a dev build starts the server by itself), then go on. The probe journal and the hang files survive on the SD card.
- Time estimates are wall time on the console including boot and warp (about 1.5-2 min per game run).

## Unattended session (one-time setup, then one command)

Everything in sections A to G, the R block (retail) and most of E is also written as a manifest that a program runs without the owner at the console. Sections A to G below stay as the manual reference: each step of the manifest has the id of its section (A2a, B2, D1, D3v1, R1, H4 ...), and the commands there are the ones the program runs.

Files, all under `tools/port3ds/console_session/`:

| File | Job |
|---|---|
| `smoke.json` | The short smoke list for unattended runs (section "Smoke list" below): D, P, gpuplace, efb608 in gor_01 and battle to frame 1201, and the five-run GPU-hang repro in pik_00 D. Same driver. |
| `manifest.json` | The session as data: every step, its switches, `until` pattern, timeout, expected and forbidden log lines, retries, gates, files to fetch. `session.py export-loop OUT.json` writes the static run steps as a plain `devupdate.py loop` manifest. |
| `session.py` | The driver. One `devupdate.py loop` entry per step (the supervisor pushes, launches, watches the heartbeat, fetches files), plus retries, the recovery policy, result checks, the hang bisect (binary search on `gpudrawcut`), gates (QTM rows only after `cb_qtm`/`ib_qtm` are OK), resume, and the call of the collector. |
| `collect.py` | Parses the fetched files and logs; writes `results/report.md`, `results.json`, `baseline.md` and `results/patches/*.patch` (GPU_RULES "New 3DS" column, 60FPS calib columns, "Console session" blocks for GX_PERF, TESTING, QTM, CTR_DEVKIT_PLAN). The docs are not changed; apply a patch with `git apply results/patches/<name>.patch` after reading it. |
| `azsv.py`, `fakegame.py`, `dryrun.py` | The dry run (below): a supervisor stand-in for Azahar, a host-only fake game, and the driver that runs the manifest against them. |

Commands (PC, no console contact until `run`):

```sh
python3 tools/port3ds/console_session/session.py prep                    # the builds the session needs (add --build to run them)
python3 tools/port3ds/console_session/session.py plan                    # every step, in order, with its switches
python3 tools/port3ds/console_session/session.py run --ip 192.168.8.221 --owner-go    # the session; refuses a non-loopback address without --owner-go
python3 tools/port3ds/console_session/session.py run --ip ... --owner-go --only A,B,C # a part: phases A B C D G E R Z or step ids
python3 tools/port3ds/console_session/session.py run --resume --out build/console-session/<folder> --ip ... --owner-go
python3 tools/port3ds/console_session/collect.py build/console-session/<folder>       # redo the report from a folder
```

**No hazard steps.** `gxthread=2 gxpipeline=1` (config C3) hung the console GPU (gor_01 frame 856, pik_00 frame 835).
The record path was deleted on 2026-12-01 (batch R2, docs/PORT_3DS_SWITCHES.md): no config, step or session flag for it
remains (`G9a`, `G9b` and `--with-hazard` went too).

### Smoke list (short unattended run)

`tools/port3ds/console_session/smoke.json`, about 25-30 min: `S0` pushes the release CIA; `SM` runs D, K,
gpuplace (`gpuplace=1`) and efb608 in gor_01 and battle, each to game frame 1201 (windows end at 1081, 1141, 1201) with
`vramstats=60`; `HR` is the GPU-hang repro: pik_00 with config D five times to frame 1201, no retry. A hang line
(`GPU hang`, `fence wait for seq`) or a crash fails the run; the `gpuhang/` files are fetched. The report
(`results/report.md`) has the table "Runs: hang lines, pace, VRAM": per run the hang lines, the last frame reached, the
pace means (shown, repeats, dropped per 60 vblanks; latency) and the last `VRAM free` figure; each run's full log is in
`steps/<id>/attempt1/latest.log`.

```sh
python3 tools/port3ds/console_session/session.py plan --manifest tools/port3ds/console_session/smoke.json
python3 tools/port3ds/console_session/session.py run --manifest tools/port3ds/console_session/smoke.json --ip 192.168.8.221 --owner-go
python3 tools/port3ds/console_session/session.py run --manifest tools/port3ds/console_session/smoke.json --ip 192.168.8.221 --owner-go --only S0,HR   # the hang repro alone
```

**Where the log comes from (2026-12-02).** The game no longer writes `latest.log` to the SD card in a normal Debug run: the log goes to a 128 KB RAM buffer and the live log socket (TCP 17492). `session.py` follows the live log (`--live-port 17492`, default; `--live-port 0` = polling only): one connection per run, the console pushes the lines; the RAM buffer is read over devupdate (`files get @/latest.log OFFSET`, which the game answers from RAM) to catch up after a reconnect and when the socket is down. `devupdate.py log` and `log --append` work as before. For a log on the card add the switch `logsd=1` (or the Debug option "Log to SD card"); then `latest.log` and `previous.log` are real files. Without `logsd` there is no previous-run log: after a crash read `devupdate.py log --crash` (crash.txt) and `log --crashlog` (crashlog.txt: the last 64 KB of the log before the crash, and the crash lines). A crash of a run is written to the card in both modes. The RAM buffer holds the last 128 KB only; a reader that falls behind gets a line `[log: N bytes lost]` where the bytes were.

The session folder is `build/console-session/<time>/`: `session.log`, `steps.json` (one record per step: status, attempts, why), `steps/<id>/attempt<N>/` (the loop's files, `latest.log`), `fetched/` (`gpuprobe.txt`, `calib.txt`, `calib_pmu.txt`, probe `.bin`, `gpuhang/*`) and `results/`. Run order in the manifest is phase A, B, C, D, G, E, R (retail: cell 3 last), Z (supervisor reboot, only with `--with-destructive`). Total about 5 h 30 min as in the table at the end.

### What the program does by itself

| Runbook part | Manifest step | Automated | Pass test the program applies |
|---|---|---|---|
| A1 install dev CIA | `A1` | push through the supervisor (retry, then devupdate with its `--stage` fallback), launch, first heartbeat | boot line of this push (`hwb=A1-n`) in `latest.log` |
| A2 gpuprobe 3 stages | `A2a` `A2b` `A2c` | probesafe run, QTM run, the rest; a died process is relaunched without `probefresh` (the journal resumes, up to 3 retries); the table and the `.bin` files are fetched | `GPUPROBE DONE` |
| A3 calib, calibpmu | `A3a` `A3b` | both passes, `calib.txt`, `calib_pmu.txt` | `CALIB DONE`; the collector warns when the read rows are flat or `branch_random` is not slower than `branch_sorted` |
| A4 baseline | `A4` (10 scenes) | restart per scene, windows parsed with `hw_baseline.parse` | 3 windows (frames 781, 841, 901) |
| B hang survival | `B2` `B3` `B3r` | the pretend hang, the give-up path, the report from recovery mode | `reset #1 done`, `citro3d state marked dirty ...`; `no more resets` and the crash path |
| C hang bisect | `C` | C1 repro, the two suspects (535, 207), else the binary search over 0..585 with `gpudrawcut`, then the confirmation with `gpudrawskip`; every run is a hang or no hang by the log; the table and the `gpuhang/` files are kept | culprit draw confirmed, or "no repro" / "not monotone" in the report |
| D1 A/B pairs | `D1` (S4 x 8 configs, D twice) | all runs, the pair table with the D-repeat noise | windows parsed |
| D1 verify, job round trip | `D1v` `D1j` | `gxchunk=2 gximmfl=2`, `jobprobe` | `differ 0 records over 0`, `mismatches 0 missed 0 stale 0` |
| D2 old/noqtm/recheap | `D2a` | baseline runs | windows parsed |
| D3 texdt | `D3v1..4` `D3e0` `D3e1` | verify in four scenes, load-cost pair | no `BAD n>0`, no `verify MISMATCH` |
| D4 heap | `D4a` `D4b` | pik_00 with `heaplog` | no crash; the `heap` lines are quoted in the report |
| D5 retail | `R1..R3d` | cells 1-3 for four scenes, then the release CIA is pushed back (`Z1`) | `bench 721-841:` line |
| G QTM | `G0` `G4` `G8` `G10` | baseline pairs; `G8` runs only when `ib_qtm` is OK in the fetched probe table, `G10` only when `cb_qtm` is OK | gates read `fetched/gpuprobe.txt` |
| E1 updater | `E1a` `E1b` | bad-CRC refusal, normal push | refusal text, `updated from` in the log |
| E2 deterministic CIA | `E2` `E2b` `E2c` | three pushes, only if `build/ttyd_det_a.cia` exists | boots each time |
| E3 supervisor H1-H4c | `H1` `H2` `H2p` `H4` `H4l` `H3` `H3p` `H4b` `H4bl` `H4c` | status, ping on a hang and on the crash screen, terminate, launch, the watchdog relaunch, supervisor push | `heartbeat=N`, `pm=0`, frame 61 of the next game |
| H5 reboot | `H5` | only with `--with-destructive`; waits 150 s for the supervisor | ping after the reboot |

Recovery policy (also in the manifest note and in `session.py --help`):

1. A step attempt fails when the loop reports `push failed`, `launch failed`, `no start`, `timeout`, `crash` or `ended`, or when a required line is missing or a forbidden line shows.
2. The program calls `supervisor terminate --gpureset 2` (PM terminate and the GPU reset before the relaunch), then the next attempt launches the game again. `retries` per step is in the manifest (probe steps 3, A1/A4push/calib 2, most others 1, E2 none). `retry_drop` removes switch words on a retry (`probefresh`).
3. After the last attempt the step is recorded FAIL with the reason, the console is terminated into a known state, and the session goes on with the next step. A GPU hang, a crash screen and a silent game never stop the session.
4. When the supervisor itself stops answering (loop exit 2), the program waits up to `--sv-wait` seconds (default 240), asks for a reboot once, and stops with exit 2 and a resume state only if it never comes back. `run --resume` then continues at the first step without a result.
5. `loop` itself does the in-step recovery (no heartbeat 60 s after the launch: terminate and launch once, then reboot).

### One-time owner setup (before the first unattended session)

1. **Builds on the PC** (`session.py prep`): the dev CIA, the release CIA, the retail CIA, the supervisor CIA; for E2 also the deterministic CIA. The game CIAs are built from the commit the numbers belong to.
2. **Console on a charger, lid open, Wi-Fi on** with a fixed address (router reservation for `192.168.8.221`). Turn the sleep timers off in the HOME Menu settings: nothing here wakes a sleeping console, and a closed lid changes the Wi-Fi state (CTR_DEVKIT_PLAN F9). The 3DS must not go to sleep for about 5 h 30 min.
3. **SD card files**: `sdmc:/3ds/ttyd/game.iso` (the disc image), `sdmc:/3ds/dspfirm.cdc`, and `sdmc:/3ds/ttyd/debug3ds.txt` containing `devupdate` (so a HOME start of the release CIA has the server). No game assets in any CIA.
4. **Luma3DS**: no option change is needed for the supervisor (it is a NAND title, CTR_DEVKIT_PLAN F1). The usual settings stay (game patching on if the owner already uses it). Check once that Rosalina's "Enable loading external FIRMs and modules" is not needed: it is not.
5. **Install the supervisor** (CTR_DEVKIT_PLAN "One-time console install"): push a dev or release CIA with the Select-menu row; `devupdate.py --ip $N3DS_IP files put build/3ds/supervisor/ctrdk-supervisor.cia`; on the console ZL+SELECT (the Options menu opens at the Debug tab), row "Luma module: not installed", A. The status row shows `install: ok 00000000` and the row `running`. From the PC: `devupdate.py --ip $N3DS_IP supervisor ping` must answer `pong supervisor ... state=running`. This is also test H1 and the first real proof that PM starts the module.
6. **Start state**: the game runs once from the HOME Menu with the server on (so the first `ping` and `loop` have something to talk to). After any console reboot or power cycle the supervisor is gone until the game starts again (it starts the supervisor in `main()`): start the game from the HOME Menu once.
7. Give the go: `session.py run --ip 192.168.8.221 --owner-go`. One go covers the whole manifest; the destructive reboot (H5) needs `--with-destructive`.

### Manual points that stay (the program cannot do or see these)

- **The pictures.** The manifest checks logs. B2 "no black or garbage after the reset", E1 "Updater screen: build line, 30-block bar, the refused push repaints the old screen, the top screen greyed during the pause" and E2 "one ttyd title in the HOME Menu" need a person's eyes. Those steps carry a `manual` text and the report lists them under "Still manual". `shots=300 shotmax=2` runs (D6, `--with-optional`) save screenshots that the owner compares afterwards.
- **A frozen console that the supervisor cannot free**: hold POWER, start the game from HOME (the supervisor starts with it). Then `run --resume`.
- **A console reboot by H5 (`--with-destructive`)** and H6 (uninstall through the Select menu, then `supervisor ping` must fail): last; H6 is menu-only.
- **Retail cell 3** (the `TTYD_RETAIL` CIA): a HOME start of a retail build has no server. The manifest passes `devupdate` and pushes the release CIA back (`Z1`); if the session dies in between, recover with FBI (`tools/port3ds/fbi_install.py`).
- **Retail `latest.log`**: whether retail mode writes a fresh `latest.log` is not checked on hardware; the collector marks a `bench` line that carries no tag of its run as "may be the previous run's".
- **Deterministic CIA (E2)** needs two PC builds without ccache before the session; the steps skip themselves when `build/ttyd_det_a.cia` is missing.
- **The `PROBE_RULES` / `TEX_ALIGN_PROBE` functions** in `gpu_cmd_diff.py` for each probe row that differs from Azahar and from "Expected", and the decisions each result feeds (`texdt` as default, `tex16`, QTM placements, owner-questions) stay with the planner: the report gives the numbers and the doc patches, not the decisions.
- **Anything the manifest marks FAIL** with a reason of "hang with no repro" or "not monotone" needs a person to read the table.

### The dry run (no console) and what it cannot show

`tools/port3ds/console_session/dryrun.py fake|azahar` runs the manifest (profile `dry`: short scenes, windows at frames 61 and 121, a cut-down list with the same step ids) against stand-ins, with `--ip 127.0.0.1` only:

- `fake`: `fakegame.py` (devupdate protocol, log and SD file formats of the real game, made-up numbers, a hang with a known culprit draw, faults injected into three launches) behind `azsv.py`. Host only, about 3-4 minutes. It proves the pipeline and the failure paths.
- `azahar`: one headless Azahar (`devupdate.py azahar-session start --supervise`, a slot of `AZAHAR_MAX`) with the real dev CIA behind `azsv.py`.

Cannot be simulated in Azahar (or by the fake): the supervisor sysmodule (PM start beside the game, `PMAPP_TerminateTitle`, the heartbeat service `ctrdk:sv`, `NS_RebootToTitle`: `azsv.py` answers the same protocol and `terminate`/`reboot` do nothing); a real GPU hang and `GSPGPU_ResetGpuCore` (Azahar's GPU does not hang; the reset is a logged no-op); the QTM cases and QTM placements (a 3dsx has none, and Azahar's reads of QTM are not the PICA's); any timing (all numbers on the hardware only); a process that dies in the probe (`rt_deleted` svcBreak ends the Azahar instance, so `A2c` runs in the fake only); the bisect finds no hang in Azahar (`no repro`), the search itself is proven against the fake's known culprit; the Select menu, the screens, the HOME Menu, Wi-Fi, sleep and the console's reboot.

## 0. Preparation on the PC (no console, no go needed)

```sh
export N3DS_IP=192.168.8.221
D="python3 libs/ctr-devkit/devupdate/devupdate.py --ip $N3DS_IP"
git checkout port3ds                        # the commit the numbers belong to; note `git rev-parse --short HEAD`
df -h .                                     # build/ dirs are 1-3 GB each
tools/port3ds/build.sh --dev                # build/3ds/game-dev/ttyd.cia   (probe, calib, hang tests: dev builds only)
tools/port3ds/build.sh                      # build/3ds/game/ttyd.cia        (release: LTO, timing)
tools/port3ds/build.sh --retail             # build/3ds/game-retail/ttyd.cia (TTYD_RETAIL, step D9)
tools/port3ds/build.sh libs/ctr-devkit/supervisor   # build/3ds/supervisor/ctrdk-supervisor.cia (step E3)
```

- Dev builds have LTO and `-O3` off: they are for the probe, calib, the hang tests and the updater/supervisor checks. **All timing (baseline, A/B, heap, retail) is taken with the release CIA.**
- The A/B configs are built into `tools/port3ds/hw_baseline.py` (`--configs list` prints the switches of each; names are case-insensitive; no edit needed): `D`, `K`, `I`, `g1`, `kg1`, `parD`, `allD`, `old`, `noqtm`, `recheap`, `vramtex`, `gpustore`, `gpuclean`, `gpuplace`, `gpuplacek`, `gpuall`, `efb608`, `P`, `KP`, the group configs `front0`, `vsh0`, `gxvsh0`, `trust0`, `copy0`, `gxcache0`, `fence0`, `lean1`, `sync1` (docs/PORT_3DS_SWITCHES.md). The old names `default`, `gxdirty`, `gxdirect` are aliases of `D`; `gpucore1`, `par`, `all` are aliases of `g1`, `parD`, `allD` (a note is printed).
- Config meaning: every config is D plus its switches. **D** = the old D path (`gxpath=d`; since stage 1, 2026-12-03, the default is the SP path: `gxone gxchunk gximmfl nmap nanim nspr gxfifo nmapfast npcmemo hitfast gxsubmit gxsplit` on, and tex16, vramtable, texqtm, gxsplitref, gxmacro, nmapcov=2, npaper are plain code; hw_baseline `SP` is the empty config, `B` is `gxsplit=0`; D keeps `gxdirty gxdirect gximmdirect gxsdl texasync texfast` on, `dlspread=0`). **K** = D + `gxone=1 gxchunk=1`. **I** = K + `gximmfl=1`. **g1** = D + `gpucore=1`; **kg1** = K + `gpucore=1`; **parD** = D + `jobw1=1 mapnameidx=1 mapdispjob=1`; **allD** = g1 + parD; **old** = the explicit switch set from before the default flip (D2). (C3, D + `gxthread=2 gxpipeline=1`, hung the console GPU; deleted with the record path, 2026-12-01.)
- Also on the PC before the session: `tools/port3ds/hw_baseline.py --dry-run` to see the exact commands, and `$D --help` for flags.
- Check on the console once: `sdmc:/3ds/ttyd/game.iso`, `sdmc:/3ds/dspfirm.cdc`.

### One-time setup: Debug mode on (owner, by hand, once per SD card)

The update server, the supervisor heartbeat, the log, the watchdog and the debug switches all belong to Debug mode (docs/PORT_3DS_TESTING.md, "Debug mode"). Development builds have it on by default ("auto"); set it to **on** so that a tagged release or a changed default cannot drop the console out of the remote session:

1. Start the game from the HOME Menu. Press SELECT (the Options menu), R to the **Debug** page, set **Debug mode** to `on`, B to close (the setting is saved to `sdmc:/3ds/ttyd/options.txt` as `debugmode=1`). The row shows `relaunch` when the change takes effect only at the next launch.
2. Leave the Options menu Debug tab (ZL+SELECT) "Dev server" at `on` (the default under Debug mode).
3. Optional fallback: `debug=1` as a word in `sdmc:/3ds/ttyd/debug3ds.txt` forces Debug mode on whatever `options.txt` says (a run's `restart` switches still come first). Do not put `devupdate` there: under Debug mode on the server starts by itself.
4. Check: `$D ping` answers; the boot log has `devupdate:` and `watchdog: 10 s, monitor thread started, guard thread started`.

To leave Debug mode for a measurement, use the run switches (`retail=1 retailkeep=...,devupdate*`), not the stored setting: the stored setting outlives the session.

## A. Probe, calibration, baseline (about 1 h 15 min)

### A1. Install the dev CIA (3 min)

```sh
$D push build/3ds/game-dev/ttyd.cia --switches "devupdate" --wait 120
```

Pass: the bottom screen shows the Updater screen (build line, status, 30-block bar), the game restarts, `$D log | tail` shows the new build number. Fail: `error N ...: stage=... rc=...` (the PC retries by itself with `--stage`; see CTR_DEVKIT_PLAN.md "devupdate protocol"). Record any error here: it is the updater check (E1) too.

### A2. `gpuprobe`: all groups, by danger (about 15-25 min)

Danger levels: 0 controls (`ctl_*`, `*_full`, `*_off0/16`, `*_a256`); 1 `cp_thru`; 2 hang likely (the scissor/viewport/draw/shader cases, all `cmdlist` `cb_*` call/jump cases, all `dt` `dt_tile_*`); 3 memory faults possible (`qtm` group `cb_qtm vb_qtm ib_qtm`, `tex_sz2048`, `vb_heap ib_heap tex_heap`, `rt_deleted`, which stays last and ends as FAULT). A HANG is reset by `GSPGPU_ResetGpuCore` and the run goes on; a FAULT (process died) is journaled and not run again.

```sh
# 1. controls .. danger 2, which includes the new groups cmdlist, thru, dt (about 1 min + 0.2 s per hang)
$D restart "gpuprobe probefresh probeselftest probesafe livelog"
python3 tools/port3ds/run_hw.py --no-send --until "GPUPROBE DONE" --timeout 600
# 2. the QTM cases (danger 3, new)
$D restart "gpuprobe probe=qtm livelog"
python3 tools/port3ds/run_hw.py --no-send --until "GPUPROBE DONE" --timeout 300
# 3. the rest of danger 3, resumes after a FAULT (no probefresh)
$D restart "gpuprobe livelog"
python3 tools/port3ds/run_hw.py --no-send --until "GPUPROBE DONE" --timeout 300
# 4. fetch
mkdir -p build/gpuprobe_hw
$D files get @/gpuprobe.txt -o build/gpuprobe_hw/gpuprobe.txt
$D files get @/gpuprobe.journal -o build/gpuprobe_hw/gpuprobe.journal
$D files ls @/gpuprobe                       # get every <case>.bin (and ctl_recover.bin, the cb_* .chunk files) into build/gpuprobe_hw/
python3 tools/port3ds/gpu_cmd_diff.py --probe-dir build/gpuprobe_hw
```

VRAM rule for the probe (console 2026-12-03, build 1143 data abort at 0x1F000000): the CIA maps VRAM read-only (`1f000000-1f5fffff:r`), so the probe never writes VRAM with the CPU. The sentinel fill of the render target block (run by every non-`rt_linear` scene, the first one crashed) is written to the linear staging buffer and copied into VRAM with `GX_TextureCopy`; the `cb_vram` chunk was already copied that way. CPU reads of VRAM (the readback in `classify`, the `cb_vram` compare) stay.

Correction (console 2026-12-03, build of 680274ab): the 64 KB `GX_TextureCopy` of the sentinel into VRAM never raised PPF (`cb_size8 ... no PPF in 200 ms`) and the GPU stayed dead. The sentinel fill of a VRAM render target block is now `GX_MemoryFill` (32 bit fill, PSC0 event, no staging buffer). If it does not finish, the case is HANG and the normal reset path (`gpu_recover`) runs. The small `cb_vram` chunk copy (under 4 KB) is unchanged. Not checked on the console. The `cp_thru` "no P3D" of the earlier run may be the same dead GPU, or a real CALL fault: check it again after this fix. QTM in probe mode: with `gpuprobe` the `texqtm` pool is not taken (`memplace.c`), so the free QTM is left for the `qtm` cases and the log line `gpuprobe mode: QTM for the probe at ...` replaces `no QTM for the probe`.

`probesafe` skips the danger-3 cases (`SKIP`, note "danger 3 skipped by request") and, since the fix in `libs/ctr-devkit/gpuprobe/gpuprobe.c` made with this runbook, does not write them to the journal (before it the journal held them as done, so steps 2 and 3 would have run nothing; a dev CIA built before that fix needs one `files put` of a journal without the `SKIP 0 danger 3` lines, or `probefresh` with `probe=qtm`). `livelog` works in probe mode (checked in the code: `boot.c` opens the log port from the `livelog` switch before the probe or calib mode is entered, and the probe mode logs through the same queue; the probe's `GPUPROBE DONE` line goes there). If a run does not end (freeze or no `GPUPROBE DONE`): hold POWER, start the dev CIA from HOME, `$D restart "gpuprobe"` (no `probefresh`: the journal marks the dead case FAULT and goes on). If step 1 shows the new `cb_*`, `dt_*`, `cp_thru` rows as skipped or missing, run `$D restart "gpuprobe probe=cmdlist,thru,dt"` (no `probefresh`).

What to look for, per row (result OK / WRONG / HANG / FAULT / ERR / SKIP):

| Group | Pass | Decides |
|---|---|---|
| `cp_thru` (log line `gpuprobe: cp_thru:`) | OK; words per us for single writes, bursts and 8 calls of a 1 K chunk | whether a frame list of 60-100 KB per frame is cheap; burst against single-write rate |
| `cmdlist`: `cb_jump0/1`, `cb_call1`, `cb_call500`, `cb_call_nest`, `cb_call_a8/a16/size8/size16`, `cb_vram`, `cb_irq` | OK. `cb_call500` must show exactly 500 red pixels. `cb_irq`: one P3D, no second one in 20 ms | CALL mode (step 5 of the native plan) and chunk placement; a WRONG or HANG on an alignment case gives a hardware rule |
| `dt`: `dt_tile_rgba8/rgb8/rgb565/rgba5551/rgba4` (log lines `gpuprobe: dt ...`) | OK with one flip setting for all 10 sizes (Azahar: all equal with `FLIP_VERT` 1, none with 0) | the `texdtflip` value and which sizes `texdt` may use |
| `qtm`: `cb_qtm`, `vb_qtm`, `ib_qtm` (note: flush result codes and `osConvertVirtToPhys`) | OK | whether the PICA fetches commands, vertices and indices from QTM: every QTM placement (`qtmgpu`, `gx_frame_list:qtm`, `gx_index:qtm`, step G) waits on it |
| everything else | compare with "Expected" and Azahar | each console result that differs from both becomes a rule |

Fill: **PORT_3DS_GPU_RULES.md** "New 3DS" column in both tables (cases, lines 60-172, and "Command processor, transfer engine and QTM cases", lines 186-207). Each row that differs from Azahar and from "Expected" becomes a function in `PROBE_RULES` (or a format in `TEX_ALIGN_PROBE`) in `tools/port3ds/gpu_cmd_diff.py`, tagged `[probe]`; keep the `gpu_cmd_diff.py --self-test` green. Copy `cp_thru` and `dt` log lines into the same doc.

Leave probe mode: the next `restart` with game switches.

### A3. `calib` and `calibpmu` (about 6 min)

```sh
$D restart "calib livelog"                    # 57 benchmarks, about 20-40 s on the console
python3 tools/port3ds/run_hw.py --no-send --until "CALIB DONE" --timeout 180
mkdir -p build/hw-calib
$D files get @/calib.txt -o build/hw-calib/calib.txt
$D restart "calib calibpmu livelog"           # second pass with the ARM11 counters
python3 tools/port3ds/run_hw.py --no-send --until "CALIB DONE" --timeout 240
$D files get @/calib_pmu.txt -o build/hw-calib/calib_pmu.txt
```

Pass: `CALIB DONE`; every row has a value. On the console the read and chase rows must **not** be flat (16 K / 256 K / 1 M / 16 M: L1, L2, streaming) and `branch_random_16K` must be slower than `branch_sorted_16K`; if they are flat, the timer or the cache is wrong. `CALIB pmu: not available` is a valid result (the SVC or backdoor is refused): note it and go on. `calibonly=text` runs only matching rows (for example `calibonly=exact`).

Fill: **PORT_3DS_60FPS.md** section 2a, table "New 3DS ns/op" and "MB/s" columns and the ratio (console ns / Azahar ns). The table has 47 rows; the **11 exact-math rows are not in it yet** (add them): `ldexpf_var`, `ldexpf_bits`, `fmod360_lib`, `fmod360_wrap`, `ticks2ms_div64`, `ticks2ms_mulhi`, `vdiv_f64`, `vsqrt_f64`, `vcmp_vmrs`, `texbufsize_old`, `texbufsize_new`. Read them as pairs: the second of each pair must be faster on the console (bit construction against `ldexpf`, the fast `fmod` path, multiply-high against the 64-bit divide, shifts against divides); `vdiv_f64` and `vsqrt_f64` show what the double paths cost (a decision for the f64 promotions and `sinf`/`cosf`: owner-questions 13). Put `calib_pmu.txt` cycles and miss counts per op beside it.

### A4. `hw_baseline`: ten scenes (about 20 min for one config)

Switch to the release CIA first. The `devupdate` switch keeps the server in this release build.

```sh
$D push build/3ds/game/ttyd.cia --switches "devupdate" --wait 120
tools/port3ds/hw_baseline.py --scenes gor_01,hei_01 --configs D      # 4 runs, check the table first
tools/port3ds/hw_baseline.py --configs D                             # the ten scenes: gor_01 gon_02 aaa_00 tik_01 hei_01 jin_00 battle eki_00 usu_00 pik_00
```

The tool restarts with the scene switches, `gxthreadstats=60 fastboot livelog hwb=<id>`, follows the live log and counts the first three windows that end at frame 781 or later (781, 841, 901; the warp is at about 595). Output `build/hw-baseline/baseline.md`, `results.json`, one log per run. The old stock configs (`default`, `gxdirty`, `gxdirect`) are now identical (those switches are default on; they are aliases of `D`), so run `--configs D` only: 10 runs, about 17-20 min. Pass: a row per scene with frame ms, core-0 busy ms, render ms (minus vblank wait). Compare with the Azahar columns in PORT_3DS_GX_PERF.md ("Timing" tables) and the Azahar-to-console ratio from A3. The headline question: how far from 16.7 ms is each scene (frame ms is a whole number of vblanks: 16.7, 33.3, 50, 66.7).

Fill: copy `baseline.md` into **PORT_3DS_GX_PERF.md** next to the Azahar numbers (section "Gate results of steps 0-2", and the "Defaults on" section), and the ratios into **PORT_3DS_60FPS.md** section 2c.

## B. GPU-hang survival (about 15 min, release CIA)

The merged code (`ResetGpuCore`, synthetic P3D interrupt, citro3d restore hook, start-up probe, crash guard thread) is proven in Azahar only; the real PICA is the question. See PORT_3DS_TESTING.md "GPU hang survival".

```sh
# B1. start-up check: look at the boot log of any run above
$D log | grep -E "gpu: start-up check"        # expect: "the GPU answered in N us"
# B2. pretend hang on a healthy GPU: the render thread stops before frame 700, a reset is requested
$D restart "fastboot map=gor_01 story=30 gxthreadstats=60 gpuhangtest=700 gpuhangrecover=1 wdog=30 livelog"
python3 tools/port3ds/run_hw.py --no-send --until "gxthread \d frame 901:" --timeout 300
# B3. give-up path: 4 hangs in a row
$D restart "fastboot map=gor_01 story=30 gpuhangtest=700 gpuhangrecover=1 gpuhangtimes=4 wdog=15 livelog"
python3 tools/port3ds/run_hw.py --no-send --until "no more resets|CRASH" --timeout 200
$D report --out build/devupdate-last/report_giveup.txt     # recovery mode answers; then B4
```

Pass B1: `GPU answered in N us` (on a hang left by an earlier process the log says `resetting it` and then `start-up reset (rc ...) worked`). Pass B2: `gpu: GPU hang (...): reset #1 done`, `citro3d state marked dirty after GPU reset #1`, frame counter and picture continue (look at the top screen: no black, no garbage, no second hang line). Fail: black or garbled picture after the reset, a second `fence wait` loop, or a crash: note `rc` values. Pass B3: after the third reset in 10 s the log says `no more resets`, the watchdog's crash screen appears, recovery mode answers (`report`, `restart` work). The real-hang test is the first bisect run (C1), which also needs survival on.

Fill: **PORT_3DS_TESTING.md** "GPU hang survival" (add a "Console, <date>" paragraph with the three results and the `rc` values) and owner-questions 4d.

## C. The gor_01 hang bisect (about 20-35 min, release CIA)

The hang: after a gor_01 warp the log repeats `gpu: fence wait for seq N ...` (PORT_3DS_TESTING.md "GPU hang (PICA stuck)"). Draws are numbered from 0 in the dumped record (`gpu_cmd_diff.py` prints the same index). `gpudrawcut=K` makes only draws 0..K-1; `gpudrawskip=A-B` leaves out draws A..B (inclusive). Both apply only to the records of game frame `gpudump=N`. **First check the frame number in an earlier hang's file name** (`$D files ls @/gpuhang`, `hang_f<N>_r<seq>.bin`). Frame 887 comes only from owner-questions 4b: no repo doc records the repro frame (PORT_3DS_TESTING.md "GPU hang (PICA stuck)" gives the log pattern, no frame), so treat 887 as unconfirmed; if `gpuhang/` is empty, C1 below is also the check: with `gpudump=887` and no hang, the run still dumps frame 887, and a hang later shows its own frame in the `hang_f<N>` name (then set `gpudump=N`). The base switches are fixed (batching off, so the draw order matches the dump): `gxcache=0`, which turns the display-list cache and its batches off. Before batch R1 (docs/PORT_3DS_SWITCHES.md) this was `gxbatch=0 gxstatecache=0`; those switches have no off value now (the TEV memo does not change the draws), and `gxcache=0` also leaves the cache out, so draw counts differ from a cache-on dump. `gxone/gxchunk` stay off (they turn themselves off with `gpudrawcut`).

```sh
BASE="fastboot map=gor_01 story=30 gxcache=0 gxthreadstats=60 gpudump=887 livelog"
run() {   # usage: run "<extra switches>"   result = HANG if the log has a hang line before frame 901, else OK
  $D restart "$BASE $1" && python3 tools/port3ds/run_hw.py --no-send --until "gxthread \d frame 901:|no more resets|CRASH" --timeout 240
  grep -c -E "GPU hang|fence wait for seq" build/hw-last/log.txt
}
```

The run helper prints the number of hang lines (0 = no hang). With survival on, a hang costs 2-3 s and `reset #N done`; after 3 resets in 10 s the game gives up and the crash path runs: count that as a hang, and `$D restart` from recovery mode.

1. **C1, repro (real hang, 2 min):** `run ""`. Expect hang lines and `reset #1 done`. This is also the **real-PICA recovery test** (B): does the picture come back after the reset, or does the hang repeat? If it does not hang, the repro needs the other switches of the original hang (ask the owner); do not bisect.
2. **C2, suspects first (about 6 min):** `run "gpudrawskip=535"`, then `run "gpudrawskip=207"`. Draw 535 reads the last vertex of the 441-vertex arena (0 bytes margin: hardware read-ahead?); draw 207 has 2 bytes margin. If a skip removes the hang, confirm with `run "gpudrawcut=535"` (draws 0..534: no hang) and `run "gpudrawcut=536"` (draws 0..535: hang). Done.
3. **C3, binary search, if no suspect (up to 10 runs, about 20 min):** K in 0..585, `run "gpudrawcut=K"`. Hang at K means the culprit is in draws 0..K-1. Start K=293; hang: next K = 146, else 439; and so on. The smallest K that hangs: the culprit is draw K-1. Confirm with `gpudrawskip=<K-1>` on the full record (no hang) and `gpudrawcut` K-1 and K. If the answer is not monotone (cut 200 hangs, cut 100 and 300 do not), the cause depends on timing or two draws: report the table.
4. **Collect:** `$D files get @/gpuhang/hang_f887_r<seq>.bin -o build/hw-hang/hang.bin` (and the `.txt`); then a run with `gpudump=887` and no cut gives the Azahar-comparable `dump_f887_r*.bin` (get it too): `python3 tools/port3ds/gpu_cmd_diff.py build/hw-hang/hang.bin build/hw-hang/dump.bin -n 20`. In Azahar, the same `gpudrawcut=K` list from `tools/port3ds/gpu_cmd_diff.py --full` shows the register state at draw K-1.

Fill: **PORT_3DS_TESTING.md** "GPU hang" section (the culprit draw, its vertex/index range and margins, the table of K against result) and owner-questions 4b. Keep the log of every run (`build/hw-last/log.txt` is overwritten: copy it to `build/hw-hang/c<N>_K.log`).

## D. New defaults, A/B pairs, retail, heap (about 2 h 15 min, release CIA)

Release CIA is on the console from A4 (push it again if the dev CIA was started in between). All pairs use `hw_baseline.py` with the configs built into the tool. Scenes: `gor_01,pik_00,usu_00,battle` (core 2 is the limit in gor_01 and pik_00; usu_00 is light; battle is the regression case). Windows end at 781, 841, 901; Azahar windows were 722-841: same steady state. Run-to-run spread of one config was 0.3-0.5 ms in Azahar; on the console the first pair of identical runs gives the noise: **repeat the `D` config once at the start** (run the command twice; each run has its own id). Take the same table row for each config; a difference below the noise is "none".

### D1. One pass over all configs (28 runs, about 50 min)

```sh
S=gor_01,pik_00,usu_00,battle
tools/port3ds/hw_baseline.py --scenes $S --configs D,K,I,g1,kg1,parD,allD
```

(Three further configs, 12 runs, about 20 min, in D2.) Read each pair as `B - A` in frame, core-0 busy, translator, render (ms), and whether the frame stays at the same vblank count:

| Pair | A | B | Question and Azahar result | Fill |
|---|---|---|---|---|
| 1 | - | - | (was `D` against `C3`: done, C3 hangs the console GPU; owner-questions 15 answered "do not flip `gxthread=2`") | - |
| 2 | `D` | `K` (`gxone=1 gxchunk=1`) | Azahar: no gain (K core 0 35.7 vs C3 game 22.5): does one `GX_ProcessCommandList` per run and the frame list written on core 0 pay on the real command processor; item list below | PORT_3DS_GX_PERF.md "Gate results of step 3" timing table (add a console row) |
| 3 | `K` | `I` (`+ gximmfl=1`) | Azahar: core 0 -0.2..-1.1 ms, frame unchanged | "Gate results of steps 3 and 4" table |
| 4 | `D` | `g1` (`gpucore=1`) | render thread on core 1 (Azahar: render 7.4 -> 10.9, suspect because core 1 shares the log thread and GSP completions go to core 0 only); look at core-1 load (sd, log, wdog threads): the budget is about 80 % | PORT_3DS_GAMEPAR.md "Timing" table; owner-questions 6 |
| 5 | `K` | `kg1` | same for K | same table |
| 6 | `D` | `parD` (`jobw1=1 mapnameidx=1 mapdispjob=1`) | Azahar: about 0 (name index -0.25..-0.4 ms, mapDisp net 0); job worker 1 on core 1 round trip (`jobprobe=1 jobstats=60 gamecnt=120` in one extra run: mean us per wake) | PORT_3DS_GAMEPAR.md "Timing" table and job round trip line |
| 7 | `g1` | `allD` | the three together with the render thread on core 1 | same table |

Pairs 2 and 3 console-test items (GX_PERF.md, steps 3 and 4; Azahar proves none): (1) the frame list is written on core 0 and flushed by `C3D_FrameEnd(0)` on the render thread's core: a stale word shows as a wrong state or a GPU hang (gpudump does not contain these runs); (2) GSP and P3D interrupt cost of a handful of lists per frame; (3) the framebuffer flush at the end of every run with draws; (4) `gximmfl`: the index arena's physical base taken once per record: `gximmfl=2` compares exactly that. Run the verify modes (`gxchunk=2`, `gximmfl=2`) in gor_01 once on the console: `restart "fastboot map=gor_01 story=30 gxone=1 gxchunk=2 gximmfl=2 gxthreadstats=60 livelog"` until `gxthread 0 frame 901:`; pass: `differ 0 records over 0`, `mismatches 0 missed 0 stale 0`, no `verify` warning, no hang.

### D2. New defaults against the old (about 20 min)

```sh
tools/port3ds/hw_baseline.py --scenes gor_01,pik_00,usu_00,battle --configs old,noqtm,recheap     # 12 runs
```

(The 10-scene C3 pass is gone: C3 hangs the console GPU.)

`old` = `gxdirect gxrecfuse gxreclgroup texasync texfast` off and `tex16=1` (`dlspread` is 0 in both; `gxdirty gximmdirect gxsdl` were in it, they have no off path since batch R1): against `D` it shows what the new defaults and exact textures (`tex16=0`, +40-50 % texture memory) cost or gain on the console. Check for `tex16=0` memory trouble: no `out of memory` or heap line near zero in the logs (the pik_00 heap check is D4). `noqtm` and `recheap` are QTM questions 2 and 3 (step G); take them here to save a pass. Fill: PORT_3DS_GX_PERF.md "Defaults on, exact textures"; PORT_3DS_QTM.md section 9 (rows 2 and 3).

### D3. `texdt` (about 20 min)

```sh
# verify: expect "texdt: made .. verify queued .. ok .. BAD 0" (all sizes), no "texdt: verify MISMATCH"
$D restart "fastboot map=gor_01 story=30 texdt=2 texstats=60 gxthreadstats=60 livelog"
python3 tools/port3ds/run_hw.py --no-send --until "texdt: made" --timeout 300
#   repeat with map=pik_00, map=usu_00, map=gon_02 battle=1 btlauto=perfect (BAD must stay 0 in all)
# engine on: map-load frame cost, texdt=0 against texdt=1 (texasync stays 1)
$D restart "fastboot map=gor_01 story=30 texdt=0 texframe=1 loadprof gxthreadstats=60 livelog"   # about 90 s, then the same with texdt=1
python3 tools/port3ds/hw_baseline.py --scenes gor_01,pik_00 --configs D     # steady state does not change; shown for completeness
```

Pass: `BAD 0`. If every size is BAD: run once with `texdtflip=0` (the flip convention; the `dt_tile_*` probe from A2 shows the right one). The warp is at about frame 595: compare the `[LOADPROF]` line, the worst frame time after the warp and the `texframe` conv/create columns for `texdt=0` against `texdt=1`. Azahar: about -10 ms per big map-load frame, barely used with texasync (`reserve_half`). Also `texdt=1` once in each of the four scenes with a shot compared by eye, or `determ` (`texdt=0` against `texdt=1` must be identical; `determ` shots go to `shots/`, `$D files get @/shots/...`). Fill: PORT_3DS_GX_PERF.md "`texdt`" measurement plan item 4 (add "Console results"); decides whether `texdt` becomes default.

### D4. Heap check, pik_00 D (about 4 min)

```sh
$D restart "fastboot map=pik_00 story=30 heaplog=60 gxthreadstats=60 livelog"
python3 tools/port3ds/run_hw.py --no-send --until "gxthread \d frame 901:|CRASH" --timeout 300
grep -E "heap until map change|heap:" build/hw-last/log.txt | tail -20
```

The lines are `heap until map change from <map>: peak arena ... at least N KiB free` (each map change) and the periodic `heap:` lines. Pass: no crash, no allocation failure, and least free heap well above the old 384 KiB (Azahar 3dsx: 11.3 MB with heap 83 100 KiB, linear peak 28.2 of 32 MB, 4.5 MB free). A CIA on the console has its own heap size: compare the *free* number and note the total. Also run once with `texdt=1` to see if the 512 KB staging arena costs the linear margin. Fill: PORT_3DS_GX_PERF.md "Heap margin", "Results: least free heap" table.

### D5. Retail (about 15 min)

Three cells per scene (gor_01, pik_00, usu_00, battle), each with `bench=721,841` (mean us per game frame, game busy, render over 120 frames; the line `bench 721-841:` goes to `latest.log`). Retail mode (Debug mode off) reads only the switches in `retailkeep=`: `bench` and `devupdate*` (the server, its port and token) must be in it.

```sh
KEEP="retailkeep=map,story,party,battle,btlauto,fastboot,gx*,tex*,bench,devupdate*"
SC="map=gor_01 story=30"                                  # then pik_00, usu_00, "map=gon_02 story=30 battle=1 btlauto=perfect"
# cell 1: base, release CIA, retail=0
$D restart "fastboot $SC bench=721,841 livelog"
python3 tools/port3ds/run_hw.py --no-send --until "bench 721-841:" --timeout 300
# cell 2: same CIA, runtime retail=1 (log off: read latest.log afterwards)
$D restart "fastboot $SC retail=1 $KEEP bench=721,841 devupdate"
$D files get @/latest.log -o build/hw-retail/gor_01_retail1.log ; grep "bench 721-841:" build/hw-retail/gor_01_retail1.log
# cell 3: the TTYD_RETAIL build with the same switches
$D push build/3ds/game-retail/ttyd.cia --switches "fastboot $SC $KEEP bench=721,841 devupdate" --wait 120
$D files get @/latest.log -o build/hw-retail/gor_01_rbuild.log
```

Do cell 3 last in the whole session block (retail has no server on a HOME start); to leave it, `$D push build/3ds/game/ttyd.cia --switches "retailkeep=devupdate*" --wait 120` while it is still running (the release CIA then boots in the stored Debug mode, on after the one-time setup). If the log is empty, wait for the `bench` frame (about 90 s after the restart) and fetch again. Pass: frame time equal or better; game busy within 0.7 ms (Azahar: no fps gain, 0.0 to 0.65 ms busy; what retail buys is memory and the removed periodic hitches: the 0.45 ms `mallinfo` walks every 500 ms and 30 s). Note the hitches: in cell 1 `slow frame` lines in the log show them; in retail look at feel and, if wanted, `pmu` is off. Fill: **PORT_3DS_TESTING.md** "Debug mode" results table (add a "console" block) and the retail line in owner-questions.

### D6. Efb608, vramtex (optional, only with time; about 10 min)

`efb608` stays off until a console test: `restart "fastboot map=gor_01 story=30 efb608 gxthreadstats=60 shots=300 shotmax=2"`, then `files get @/shots/*.ppm` and compare with a run without it (QTM.md test items: sampling the 608-row target through the 1024-row view stays in VRAM bounds). `vramtex`: config `vramtex` of `hw_baseline.py` (QTM.md tests 5-7, step G).

## E. Updater screen, deterministic CIA install, supervisor (about 1 h 15 min)

### E1. Updater screen (10 min; also covers A1)

Use a dev or release CIA, any push, and watch the bottom screen.

```sh
$D push build/3ds/game/ttyd.cia --switches "devupdate fastboot map=gor_01 story=30" --wait 120    # normal: all phases
$D push build/3ds/game/ttyd.cia --bad-crc --no-relaunch --wait 60                                # refused: the error shows 3 s, then the old screen returns
$D restart "fastboot map=gor_01 story=30 devupdate"                                              # restart without a push: the screen shows relaunching
```

Pass: the screen shows `Updater`, `build <running> -> <incoming>`, the status line (receiving N of M KiB and KiB/s, checking CRC, installing, relaunching), the 30-block bar and the log below, still scrolling; after the refused push the earlier screen is repainted exactly and the game goes on; the top screen is greyed (the pause); the relaunched log has `updated from #N <hash>`. Fail: stuck bar, torn bottom screen, a greyed top screen that stays, `pause: the game thread is not at a frame boundary` with a hung GPU should still allow the push. Also push once from inside the Options menu and once during a map load (not at a frame boundary): the update must still complete (2 s bound). Fill: PORT_3DS_TESTING.md "ctr-devkit: crash and devupdate" (Updater screen paragraph: add "Console, <date>").

### E2. Deterministic CIA install (10 min; PC build first)

On the PC (no ccache: a warm ccache build is not identical):

```sh
tools/port3ds/build.sh --dev . -DTTYD_CIA_DETERMINISTIC=ON
cp build/3ds/game-dev/ttyd.cia build/ttyd_det_a.cia && rm build/3ds/game-dev/ttyd.cia
tools/port3ds/build.sh --dev . -DTTYD_CIA_DETERMINISTIC=ON
cmp build/3ds/game-dev/ttyd.cia build/ttyd_det_a.cia && echo identical
```

On the console (the option is stated "console install untested"; makerom signatures never verify, AM accepts the CIA with signature checks patched out):

```sh
$D push build/ttyd_det_a.cia --switches "devupdate fastboot" --wait 120       # install: AM must accept
$D push build/ttyd_det_a.cia --switches "devupdate fastboot" --wait 120       # the same CIA again: AM must accept the reinstall (same ticket and content ID)
$D push build/3ds/game/ttyd.cia --switches "devupdate" --wait 120             # a normal CIA over it
```

Pass: all three installs finish, the game boots each time, HOME Menu shows one ttyd title (no duplicate), `cmp` printed `identical`. Fail: an `am-commit` or `am-write` error, a duplicate title, a boot failure: report the `error` text and keep the option OFF (it is off by default). Reset the build cache afterwards: `tools/port3ds/build.sh --dev . -DTTYD_CIA_DETERMINISTIC=OFF`. Fill: the option text in `port3ds/cmake/TtydCia.cmake` ("console install untested") and CTR_DEVKIT_PLAN.md.

### E3. Supervisor install and tests H1-H6 (45 min; the owner at the console; may need a reboot)

One-time install (CTR_DEVKIT_PLAN.md "One-time console install"). The release CIA from A4 or the dev CIA, both have the Select menu with Debug mode on. Defaults stay as built (owner answered 2026-11-27): on demand only (no boot ExHeader override), `ndm_hold` off, watchdog off until the PC arms it, the CIA is a separate SD file.

```sh
$D files put build/3ds/supervisor/ctrdk-supervisor.cia            # -> sdmc:/3ds/ttyd/queue/ctrdk-supervisor.cia
# on the console: ZL+SELECT (Options menu, Debug tab), row "Luma module: not installed", press A
#   expect: the row shows "running ok 00000000"; the log has "menu: supervisor install: ok 00000000"
$D supervisor ping                                                 # expect: pong supervisor ... state=running
```

Then the test plan (each a pass/fail with the `rc` from the reply):

| Test | Command | Pass |
|---|---|---|
| H1 | `$D supervisor ping` and `$D supervisor status` while the game runs | answers; `heartbeat` and `frame` rise once per second |
| H2 | ping at the HOME Menu, after the game is closed, and while hung: `$D restart "fastboot map=gor_01 story=30 gpuhangtest=600 wdog=60"` | answers; `state=` right in each |
| H3 | `$D restart "crashtest=segv crashwait=60"` | the supervisor still answers on the crash screen |
| H4 | after `gpuhangtest=600` (as H2): `$D supervisor terminate`, then `$D supervisor launch "fastboot map=gor_01 story=30"` | terminate `pm=0`; each GPU-reset step (`ResetGpuCore`, `AcquireRight`, ...) has a known `rc`; the next game reaches frame 1 |
| H4b | `$D supervisor watch 20` then `gpuhangtest=600`: the watchdog relaunches by itself (at most `max_relaunches`=2) | relaunch without a PC command; then `$D supervisor watch 0` |
| H4c | `$D supervisor push build/3ds/game/ttyd.cia` | terminate, install, CRC, launch all pass; the game comes back |
| H5 | `$D supervisor reboot` (the console restarts; last, it costs 1-2 min) | `NS_RebootToTitle` returns in the game; the supervisor answers within 90 s |
| H6 | Options menu Debug tab row "Luma module", A (shows `not installed`); `$D supervisor ping` must fail; reboot clean | uninstall works |

Optionally `$D loop manifest.json` with two entries (one `until` pattern, one timeout) to see the unattended runner end with `results.tsv`. Fill: CTR_DEVKIT_PLAN.md "Test plan" (results next to H1-H6) and "Only the console can show" (F13, F15, F16 outcomes); owner-questions 3 and 4.

## G. QTM placement tests (after A2: `cb_qtm`, `vb_qtm`, `ib_qtm` pass; about 30 min, CIA only: a 3dsx has no QTM)

Skip every row whose probe failed. The method and test numbers are PORT_3DS_QTM.md section 9 (one switch per run, same scene and window). Use the same `hw_baseline.py` windows as D, scenes `gor_01,battle,aaa_00`; the first pair of identical runs (D1) is the noise. Keep a result only if it is outside the noise in at least two scenes.

| QTM.md test | Config / switches | Needs | Read |
|---|---|---|---|
| 2 is QTM worth it | `noqtm` (config `noqtm`, run in D2) | - | busy, render against default |
| 3 the record alone | `place=gx_record:heap` (config `recheap`, D2) | - | as 2 |
| 4 the log alone | `place=log:heap` | - | expected: no difference |
| 5, 6 textures in VRAM | `vramtex=1 vramstats=60`; then `vramtexreserve=256`, `vramtexmax=512` | - | render, the `vramstats` line (bound KB from VRAM against linear, pressure 0), picture |
| 7 copy targets under the tier | `vramtex=1 fx=indirect` and the START menu in gor_01 | - | no `gpu: no VRAM` line after the first; `target pressure` count |
| 8 index arenas in QTM | `qtmgpu place=gx_index:qtm` | `ib_qtm` OK | the picture first (`shots=300 shotmax=2`), then busy and render |
| 9 the GX ring in QTM | (deleted with the record path, batch R2, 2026-12-01) | - | - |
| native frame list | `gxone=1 gxchunk=1 qtmgpu place=gx_frame_list:qtm` against `K` | `cb_qtm` OK (GSP's address check of a QTM list) | picture, hang lines, busy |
| native chunks/immediate ring | placements of PORT_3DS_GX_NATIVE.md section 4b rows 1-3 (frame list, immediate ring, class blocks) | `cb_qtm`, `vb_qtm` | as above; priority rows 1-2 |

Also the CPU side: from A3, QTM rows (`memcpy_qtm_*`, `memset_qtm_*`) against heap and linear tell whether QTM is faster or slower for the CPU. Fill: PORT_3DS_QTM.md section 9 (a result column) and section 7 budget; PORT_3DS_GX_NATIVE.md section 4b (the `Depends on` column).

## Session timetable and cut lines

| Block | Min | Needs the owner at the console |
|---|---|---|
| 0 PC preparation (builds, `CONFIGS`) | 30 | no |
| A1-A4 dev CIA, probe, calib, baseline | 75 | go; restart after a freeze |
| B hang survival | 15 | go |
| C hang bisect | 20-35 | go |
| D1-D2 A/B pairs and old/new | 70 | go |
| D3-D6 texdt, heap, retail, efb608 | 50 | go |
| G QTM | 30 | go, only after A2 |
| E updater, deterministic CIA, supervisor | 65 | yes (menu, reboot, power) |

About 5 h 30 min in all. With 2 h: PC prep, A1-A3, A4 (`default`), B, C1-C2, D1 with `D,K,g1` only. With 3 h: add C3, the rest of D1, D4, E1. Put E3 and the retail build (D5 cell 3) last: the supervisor reboot and a retail build both end in states that need a person.

## Result tables to fill (index)

| Result | File and section |
|---|---|
| gpuprobe rows, new group rows | PORT_3DS_GPU_RULES.md "New 3DS" columns; `gpu_cmd_diff.py` `PROBE_RULES` |
| calib, exact-math rows, calibpmu | PORT_3DS_60FPS.md 2a table (add the 11 exact-math rows), ratios |
| hw_baseline, c3, K, I | PORT_3DS_GX_PERF.md gate tables (steps 0-2, 3, 4), "Defaults on"; PORT_3DS_60FPS.md 2c |
| gpucore, jobw1, mapnameidx, mapdispjob | PORT_3DS_GAMEPAR.md "Timing" and job round trip |
| hang survival, hang bisect | PORT_3DS_TESTING.md "GPU hang survival" and "GPU hang"; owner-questions 4b, 4d |
| texdt | PORT_3DS_GX_PERF.md "`texdt`" measurement plan |
| heap | PORT_3DS_GX_PERF.md "Heap margin" |
| retail | PORT_3DS_TESTING.md "Debug mode" results |
| QTM | PORT_3DS_QTM.md section 9, 7; PORT_3DS_GX_NATIVE.md 4b |
| updater, deterministic CIA, supervisor | PORT_3DS_TESTING.md "ctr-devkit"; `TtydCia.cmake`; CTR_DEVKIT_PLAN.md "Test plan" |

After the session: restore the normal game (`$D restart ""`, or push the release CIA with `devupdate` in `debug3ds.txt` removed if the owner wants a clean console), copy `build/gpuprobe_hw`, `build/hw-calib`, `build/hw-baseline`, `build/hw-hang`, `build/hw-retail` to a safe place (they are in `build/`, which is not committed) and commit the filled tables.
