# ctr-devkit in this repository

The ctr-devkit (crash handler, network updater, supervisor, perf counters, GPU probe) is its own MIT repository, https://github.com/SilentMystification/ctr-devkit. Here it is a git submodule at `libs/ctr-devkit` (the same path as before the split). Its design is in `docs/archive/CTR_DEVKIT_PLAN.md`; its manual is `libs/ctr-devkit/README.md`.

## Setup

- New clone: `git clone --recurse-submodules <url>`, or in an existing clone `git submodule update --init`.
- **Agent worktrees** start with `libs/ctr-devkit` empty. Run this in the worktree before the first build:

  ```sh
  git submodule update --init libs/ctr-devkit
  ```

  `tools/port3ds/build.sh` stops with this command if the folder is empty. A worktree of a branch with a different kit commit needs the same command again after `git checkout`.
- Docker mounts: `build.sh` mounts the whole repository at `/work`, so the submodule needs no extra mount.

## Changing the kit

Edit and commit inside `libs/ctr-devkit` (its own repository, branch `main`), push there, then commit the new submodule pointer here (`git add libs/ctr-devkit`). The kit must stay free of TTYD names: app-specific values go into `ctrdk-devupdate.json` here.

## Project defaults (`ctrdk-devupdate.json`)

`devupdate.py` has no TTYD defaults any more. The file `ctrdk-devupdate.json` in the repository root gives it the values the port used before the split, for every caller (tools run it as a subprocess or import it):

| Key | Value here | Kit default |
|---|---|---|
| `ftp_game_dir` | `/3ds/ttyd` | `/3ds/devupdate` |
| `ftp_dir` | `/3ds/ttyd/queue` | `<ftp_game_dir>/queue` |
| `switch_file` | `3ds/ttyd/debug3ds.txt` | `3ds/devupdate/switches.txt` |
| `slot_name` | `ttyd-azahar` | `ctrdk-azahar` |
| `slot_hook_dir` | `tools/port3ds` (its `run_azahar.py` owns the Azahar slots) | none |

Environment (`CTRDK_FTP_GAME_DIR`, `CTRDK_FTP_DIR`, `CTRDK_SWITCH_FILE`, `CTRDK_SLOT_NAME`, `CTRDK_SLOT_HOOK_DIR`, `CTRDK_CONFIG`, `CTRDK_ROOT`) beats the file; a command-line flag beats both. The `build/loop` and `build/devupdate-last` folders stay in this repository's `build/` because the kit sits in `libs/`.

## How the port uses the kit

(Moved from the kit's README, "TTYD integration notes".)

`port3ds/plat/crash.c` and `port3ds/plat/devupdate.c` are the TTYD glue. The switch `devupdate` starts the server. A crash then goes to recovery mode instead of waiting for START.

**Saves are never touched by an update:** before a relaunch, TTYD only waits for a card write in progress to finish. It never deletes, truncates, reformats or recreates save files, and the CIA install leaves `sdmc:/3ds/ttyd/` untouched (`card/` and everything else).

Other TTYD facts that the kit README used to state:

- Title IDs: the port uses `0xFD886` (US; `0xFD88A` JP, `0xFD88B` PAL) and its probe `0xFD887`; the kit examples use `0xFD888` (crash), `0xFD889` (devupdate), qtmbench `0xFD88C`, core3test `0xFD88D`.
- The game serves its RAM log as the virtual file `@/latest.log` while the log is not written to the card, and answers bytes it no longer holds as one note line `[log: N bytes lost]`.
- Supervisor kill switches: `sdmc:/3ds/ctrdk/nosupervisor` and `sdmc:/3ds/ttyd/nosupervisor`.
- Azahar tests of the updater: `tools/port3ds/devupdate_azahar.py`. Azahar slots: `tools/port3ds/run_azahar.py` (via `slot_hook_dir`).
- Builds: `tools/port3ds/build.sh libs/ctr-devkit` (examples, output `build/3ds/ctr-devkit/examples/*/`), `libs/ctr-devkit/supervisor`, `libs/ctr-devkit/qtmbench`, `libs/ctr-devkit/core3test`.
- Design documents that the kit's source comments name (`docs/archive/CTR_DEVKIT_PLAN.md`, `docs/archive/ARM9_COPROCESSOR_DESIGN.md`, `docs/archive/CORE3_TESTS.md`, `docs/archive/PORT_3DS_EXIT_ROOTCAUSE.md`) are in this repository's `docs/`; they are not in the kit repository.
