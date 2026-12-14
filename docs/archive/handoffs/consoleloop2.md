# HANDOFF: unattended console session tooling (branch wip/consoleloop2)

Base: `wip/consoleloop` (WIP commit d5e956c1). No console or emulator was contacted; code only.

## What is automated (tools/port3ds/console_session/, runbook "Unattended session")
- `manifest.json`: every runbook step as data (dev CIA push; gpuprobe probesafe/qtm/rest; calib + calibpmu with exact-math rows; hw_baseline D/C3/K/I/gpucore1/par/all/old/noqtm/recheap; the gor_01 bisect; A/B pairs with a D repeat; texdt=2 verify and load cost; heaplog; retail cells; Debug-off cells; QTM G rows gated on cb_qtm/ib_qtm probe results; updater, deterministic CIA, supervisor H1-H4c), with timeouts, `until`/`expect`/`fail_on` lines, retries, `retry_drop` and gates.
- `session.py`: driver. One `devupdate.py loop` entry per step; recovery = `supervisor terminate --gpureset 2` then relaunch, FAIL after the last attempt and continue; silent supervisor = wait, one reboot request, exit 2 with `--resume` state. The bisect is an automatic search (full record, suspects 535 then 207 with `gpudrawskip`, else binary search on `gpudrawcut` over 0..586, confirm with skip).
- `collect.py`: parses fetched files and logs; writes `results/report.md`, `results.json`, `baseline.md` and `patches/*.patch` (GPU_RULES New 3DS column, 60FPS calib, GX_PERF, TESTING, QTM, CTR_DEVKIT_PLAN). Docs are not modified (tested).
- New this run: `session.py commands` (dry-run: prints every devupdate command, retries, recovery and gates; sends nothing); `test_console_session.py` (27 offline tests: manifest coverage and sanity, plan filters, retry/recovery, expected crash, supervisor loss, baseline windows, gates, remote-address refusal, bisect against a made-up GPU with culprits 535/207/300/no repro, parsers, collector report/patches, docs untouched); collector probe parser tolerates a missing note; manifest dry override of R1/R2 `expect`.
- One-time owner setup list: runbook "One-time owner setup" (7 items).

## Verification
- `python3 -I tools/port3ds/console_session/test_console_session.py`: 27 tests OK.
- `dryrun.py fake` (host only, about 5 min): first run all checks ok except R1/R2 (dry `expect` not shortened); fixed. Rerun: dryrun fake PASS (every check ok, 31 steps PASS, the drill step X1 fails by design, all five patches pass `git apply --check`).

## Remaining manual points
Pictures (B2 reset, updater screen, one HOME title), frozen console (hold POWER, start game, `run --resume`), H5 reboot and H6 uninstall (`--with-destructive`/menu), retail `latest.log` freshness, deterministic CIA needs two PC builds, and all decisions (PROBE_RULES edits, defaults). Not provable without hardware: supervisor sysmodule, real GPU hang/reset, QTM, timing.

## Azahar dry run (run later on the owner's machine, needs a free Azahar slot and a dev CIA built from port3ds)
```
tools/port3ds/build.sh --dev
python3 tools/port3ds/console_session/dryrun.py azahar --cia dev=build/3ds/game-dev/ttyd.cia
```
Expect "bisect: no repro", A2c skipped (fake only); the rest should be ok. Then inspect the printed folder's `results/report.md`.

## Console run (owner's go required)
`python3 tools/port3ds/console_session/session.py commands` to review, then `session.py run --ip 192.168.8.221 --owner-go`.
