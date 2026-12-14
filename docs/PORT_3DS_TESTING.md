# 3DS port: building, running and testing

How to build the 3DS port and run it, the GameCube original and the paper-cut PC port, from scripts. Every command here is meant to be run exactly as written from the repository root, by a person or an agent, and returns a non-zero exit code on failure.

The plan is in [PORT_3DS_PLAN.md](PORT_3DS_PLAN.md).

## One-time setup

| What | How |
|---|---|
| Disc image | Copy your G8ME01 disc image to `iso/game.iso` (ignored by git). For the JP and PAL builds add G8MJ01 and G8MP01 images to `iso/` too (`iso/G8MJ01.iso`, `iso/G8MP01.iso`). Discs are found by header (`tools/port3ds/discfind.py`), so any file name in `iso/` works, and `run_azahar.py --disc-version G8MJ01` links the right one into its profile |
| Docker | Docker Engine on Linux, Docker Desktop on Windows. The build image is built automatically on first use |
| Azahar | Linux: Flatpak `org.azahar_emu.Azahar`. The runner uses its own profile and never changes your Azahar settings |
| Dolphin | `dolphin-emu-nogui` on `PATH` (Debian/Ubuntu package `dolphin-emu`) |
| GameCube decomp build | `python3 configure.py --version G8ME01 && ninja`, with `orig/G8ME01/game.iso` a symlink to `../../iso/game.iso`. Must end with `30 files OK`. Gives `build/G8ME01/MarioSt.elf`, whose symbols the Dolphin runner uses |
| paper-cut (reference) | Clone `https://github.com/LLCOOLT/paper-cut` next to this repo and build it as shown in `tools/port3ds/run_papercut.py --help` |

## Building

```sh
tools/port3ds/build.sh probe          # Linux: port3ds/probe -> build/3ds/probe/ttyd_probe.{3dsx,cia}
```

```powershell
powershell -NoProfile -File tools\port3ds\build.ps1 -Project probe   # Windows, same outputs
```

Both scripts build in the image from `tools/port3ds/docker/Dockerfile`:

- devkitARM pinned by digest (GCC 16.1.0, libctru 2.7.0, citro3d 1.7.1);
- makerom 0.19.0 and ctrtool 1.3.0, built from pinned source;
- bannertool 1.2.0.

The image tag is the first 12 hex digits of the Dockerfile's SHA-256, so editing the Dockerfile rebuilds the image.

Build options (`build.sh`):

- `--dev` (or `TTYD_DEV=1`): a separate directory `build/3ds/<name>-dev` configured with `-DTTYD_LTO=OFF -DTTYD_GX_O3=OFF`. The release directory keeps LTO. Later `-D` options still win. Dev builds do not archive the ELF.
- `-DTTYD_DISC_ART=ON` (LOCAL ONLY, default OFF): the CIA/3dsx icon is the Mario medallion of the chapter card (`e/us/effect_sys.tpl` image 0) and the banner is the English title logo (`mariost.tpl` image 21), both from the owner's US disc. `tools/port3ds/make_disc_art.py` makes them on the host into `<build dir>/disc_art/` (the container cannot see the disc); dev builds keep the DEV band. `-DTTYD_DISC_ART_SRC=<iso or dir>` picks the disc (default: `iso/`). Never use it for release or shared builds: those hold no game assets. Nothing it makes is committed (`build/` is ignored). The banner sound stays the generated chime.
- `TTYD_CCACHE=1`: compile jobs go through ccache, with one cache shared by all checkouts in `${XDG_CACHE_HOME:-~/.cache}/ttyd3ds/ccache`. Off by default: a warm-cache build was not byte-identical to a no-ccache build of the same commit (loadable image differs; two no-ccache builds were identical).
- `BUILD_JOBS` unset: host threads minus 2 when no other build holds a slot, 6 otherwise. The container runs at low priority (`nice`, `--cpu-shares 256`).
- Each phase prints its wall time to stderr. The split comes from ninja's log.

Measured on a 16-thread host with other builds running (times in seconds, docker phase only unless noted; "lock wait" is excluded):

| Build | Time |
|---|---|
| Release, no-change rebuild | ~3 (total with slot wait 33) |
| Release, touch `port3ds/plat/menu.c` | 164 (compile 1, LTO link ~71 incl. post-build, CIA packaging ~80) |
| Release, touch `src/main.c` | 191 (compile 0.2, link ~71, CIA packaging ~118) |
| Release, cold full build | 214 |
| Dev (`--dev`), cold full build | 232 |
| Dev, touch `port3ds/plat/menu.c` | 135 (link 4.4) |
| Dev, touch `src/main.c` | 72 |
| Fresh worktree, full build, no ccache | 401 |
| Fresh worktree, full build, ccache cold | 422 |
| Fresh worktree, full build, ccache warm | 225 |

`makerom` (CIA packaging) is the largest cost after compilation. LTO at `-flto=auto` already uses every core: ninja has no jobserver, so GCC's auto count is the host thread count, and the flags are unchanged.

Compiler options for the game (both on by default since the declaration mismatches were fixed; PORT_3DS_60FPS.md, "Step 1 results"): `tools/port3ds/build.sh . -DTTYD_LTO=ON` (link-time optimisation of the DOL code, MusyX and the port; the static RELs stay plain) and `-DTTYD_GX_O3=ON` (`-O3` on `port3ds/game/gx/*.c`). They stay in the build directory's cache: pass `=OFF` for the plain -O2 build.

On Windows the sources are copied into the Docker volume `ttyd3ds-work` with rsync and built there, because bind mounts are slow. `iso/`, `orig/`, `build/` and `.git/` are not copied.

Dev CIA title version: the HOME Menu caches a title's SMDH (icon, name) and, inferred from the observed behaviour (3dbrew does not document it; not proven), refreshes it only when the title version changes. A dev CIA (every non-`TTYD_RETAIL` build) therefore takes its version from the build number n of the "build #n" string, read from `generated/port3ds_build.h` at build time (`port3ds/cmake/MakeromDev.cmake`): major = `(n >> 4) & 63`, minor 0, micro = `n & 15` (the unpatched makerom 0.19.0 zeroes the minor; the encoding stays so that the version never falls below an already installed dev CIA), passed as `-ver`; the version follows `n % 1024` and wraps every 1024 builds (the title version then falls from 63.0.15 to 0.0.0; whether AM accepts that downgrade is untested, and if it refuses, the HOME icon stays from before until the next install that AM accepts). The same build number gives the same version: AM refuses a repeat install of one build ("already installed", handled by devupdate). Release CIAs keep the `-major/-minor/-micro` arguments from `port3ds/VERSION` (0.1.0 comes out as 0.1.0). makerom 0.19.0 (the latest release) has a bug: `user_settings.c` includes `version.h`, whose macro `VER_MINOR` (19, makerom's own minor version) hides the enum index `VER_MINOR` (1) of `titleVersion[]`, so `-minor` and `-ver` wrote `titleVersion[19]` and the minor was always 0 (ctrtool: `-minor 3` gave x.0.y; `-ver 16` gave 0.0.0). `tools/port3ds/docker/Dockerfile` patches the three `titleVersion[VER_MINOR]` uses to `titleVersion[1]` before it builds makerom (new image tag, one image rebuild).

Check a CIA's ExHeader (memory mode, clock, L2, core 2, QTM mapping):

```sh
docker run --rm -v "$PWD:/work" ttyd3ds-build:<tag> sh -c \
  'cd /tmp && ctrtool --contents=c /work/build/3ds/probe/ttyd_probe.cia' | grep -E 'Mapping|New3DS|L2|Core 2'
```

## Test procedures

Owner rules (binding):

1. Walk every map to make sure nothing breaks.
2. Enter every battle. Mario and the enemy do their attacks; each unique enemy does each of its unique attacks where possible.
3. To test a function or a fix, enter the specific maps that use it.
4. Walk and move on a map in a predetermined way, so that runs repeat.
5. Most tests: a few seconds on one map. Complex scenes and battles get a little more time. Do not run the whole map walk for most tests; it is for milestones.
6. Test every change in Azahar first (the quick loop). Test on the console when Azahar shows it is correct.

One tool runs all profiles: `tools/port3ds/ttest.py` (default build: the dev 3dsx, `tools/port3ds/build.sh --dev --no-cia`). Each profile writes `build/ttest/<profile>/results.json`, one folder per run with `game_log.txt`, `run.txt` and `shots/*.png`, and prints a table (ok, crash, hang, timeout, fail). The exit status is not 0 when a run is not ok.

| When | Profile | Time in Azahar |
|---|---|---|
| Any change, before a commit | `ttest.py smoke`: `gor_01` with the `loop` path, `nok_00`, `tik_01`, one battle (a Goomba, 1 turn) | 3-6 min (depends on the machine's load) |
| A fix or a function on known maps | `ttest.py map <id> [--path walk] [--frames N]`: direct boot, 120 frames after the warp, shots every 60 frames | 30-90 s |
| A change in the battle code or in an enemy | `ttest.py battles --enemies kuriboo,togenoko`: the battle of each enemy, every move forced in turn | 2-10 min per area |
| A change that touches all areas (GX, loading, memory) | `ttest.py maps --areas [--resume]`: one map of each area (gx_perf_ab.AREAS), load and the map's default path | about 1 min per map |
| Milestones only | `ttest.py maps --all` (map_sweep.py), `ttest.py battles --all` | hours |
| The console, after Azahar | the same profile with `--console FILE`: a session manifest, run with `session.py run --manifest FILE --ip $N3DS_IP --owner-go --no-supervisor` (owner-gated) | |

- **Paths** (`ttest.py path --list`, `--show <map>`): `tools/port3ds/paths/<map>.json`, else `_default.json`. A path is a `padscript` (circle pad `cl cr cu cd`, `a` jump, `b` hammer, `wait`) that starts at the warp (`warprel`); a run with a path also gets `determ`, so two runs give the same game state. The AREAS maps have files with `walk` (default: a loop right, up, left, down, then a jump and a hammer swing, 270 frames), `loop`, `jump` and `hammer`. Write a map's own route into its file when the default loop runs into a wall or an event.
- **Battles**: `battles --list` prints each enemy kind of the battle tables (`rels/*/src/**/battle_database_*.c`), the moves its unit script uses (`PTR(&weapon_...)` in `rels/*/src/unit/unit_*.c`) and the first battle setup and group that has it (`<setup>.<group>`; area order of `HOSTS` in ttest.py; the host map is a map of the area with an NPC). One run per area: `battle=<setup>.<group>,...` with `btlauto=perfect btlforce=1 btlturns=N` (N: the most moves of an enemy kind of the area, 2 to 6) and `btlmoves` that alternate Mario's jump and hammer and the partner's first and second move (`sr`: the control stick right, which turns the command wheel from Jump to Hammer; `sd`: the stick down, the next move of a list; `w`: one step without a key while a menu opens; the D-pad does not move the battle menus). Coverage per kind: the `btlmove:` lines, named from the ELF. 121 enemy kinds are in the tables of 20 areas; 61 unit kinds are in no table (spawned by other units, partner-side units, test units, areas without a decompiled table: usu, kpa, hom) and are covered only when a battle spawns them.
- **What btlforce cannot force**: a choice the AI makes from state (an HP threshold, an ally alive or dead, a status, a charge), and a move after the first draw of an action (`btlforcedraws=N` forces more). With HP pinned, HP-threshold moves (heals, phase changes of bosses) do not come.
- **Verdicts**: `crash` is a `[CRASH]` line or an Azahar hardware-fault line; `hang` is 30 s without log growth (`--stall`); `fail` is a run that ended without its expected lines (no warp line, fewer battle ends than battles, a setup that did not start).

`console_session/dryrun.py azahar --cia dev=build/3ds/game-dev/ttyd.cia [--no-supervisor]` now starts its own `azahar-session --supervise` (profile `build/azahar-dryrun`, the disc linked in) when no `--port` is given, and stops it at the end. Drill of 2026-12-01 (`--no-supervisor`): A1-D1 and R1 PASS against the real dev CIA; R2 (`retail=1 ... devupdate`) found the game unreachable (no start, no answer), so the session stopped as for a dead console and wrote no report. Cause: the manifest variable `KEEP` lacked `bench` and `devupdate*`, so retail mode (Debug mode off) started no update server, as designed. Fixed in `manifest.json` (`KEEP` now ends `...,tex*,bench,devupdate*`, as in the runbook cell block). Retail mode with `devupdate*` in `retailkeep` answers; without it the session rightly sees a dead console.

## Running in Azahar

```sh
tools/port3ds/run_azahar.py --build build/3ds/probe/ttyd_probe.cia \
    --switches autoexit --log 3ds/ttyd/probe.txt --until "PROBE DONE" --timeout 60
```

- **Profile.** Uses an isolated profile in `build/azahar-profile/` (config, NAND and SD card) with New 3DS mode on, no frame limit and no vsync.
  - Flatpak forces its own `XDG_*` variables, so the runner re-exports them inside the sandbox.
  - Builds must be under your home directory, because the Flatpak cannot see `/tmp`.
- **3dsx or CIA.** A `.3dsx` is booted directly. A `.cia` is installed with `azahar -i` and its installed `.app` is booted, so the CIA's ExHeader applies (QTM mapping, 804 MHz, core 2). A 3dsx gets no QTM mapping in Azahar.
- **Switches.** `--switches` is written to `sdmc:/3ds/ttyd/debug3ds.txt`.
- **When it stops.** It tails the game log (`--log`, relative to the SD card root). It stops on:
  - `--until` (pass);
  - a `[CRASH]` line;
  - `--stall` seconds without log growth;
  - `--timeout`;
  - Azahar exiting.
- **Results.** Azahar is always stopped afterwards. Logs are copied to `build/azahar-last/`. Azahar log lines that would fault on hardware (unmapped access, aborts, `svcBreak`) fail the run unless `--allow-hw-faults` is given.
- **Headless.** Azahar runs on a private Xvfb display (started and stopped by the run, software GL), so no window appears; `--show` uses the real display. `--profile DIR` and `--last DIR` let a second instance run beside another; the runner stops only the Azahar it started, and at most `AZAHAR_MAX` (default 3) instances run on the machine at once (slot files in `$XDG_RUNTIME_DIR/ttyd-azahar/`).
- **Debugger.** `--gdb` turns on Azahar's GDB stub (port 24689). The guest then waits for a debugger; use `tools/port3ds/gdbrsp.py` or `arm-none-eabi-gdb`.

### The game in Azahar

The game reads the disc image from the emulated SD card; it finds it by header, so any file name works (`tools/port3ds/discfind.py --list` shows what it would pick in `iso/`; `tools/port3ds/test_discfmt.c` is the host test of the format and pick logic). `run_azahar.py`, `gallery.py`, `systems_test.py` and `devupdate_azahar.py` link a matching disc into the profile when it has none. To do it by hand, link it there once (a hard link: no second copy of 1.4 GB, and visible inside the Flatpak):

```sh
mkdir -p build/azahar-profile/data/azahar-emu/sdmc/3ds/ttyd
ln -f iso/game.iso build/azahar-profile/data/azahar-emu/sdmc/3ds/ttyd/game.iso   # optional: run_azahar.py links the disc for --disc-version itself when the profile has none
tools/port3ds/build.sh
tools/port3ds/run_azahar.py --build build/3ds/game/ttyd.cia --log 3ds/ttyd/latest.log \
    --switches "map=gor_01 shots=100 shotmax=40" \
    --until "shot shots/04000" --timeout 500 --stall 0
```

Switches the game reads (space-separated words in `--switches`):

| Switch | Effect |
|---|---|
| `map=<map>[,<bero>]` | Starts a new game on that map as soon as the title sequence starts. Direct boot: the story screen, the three logos and the title's white fade are skipped (`port_logoSkip` in `src/sequence/seq_logo.c`, under `TARGET_PORT`; the sound groups still load, the video-mode prompt is still answered by `fastboot`), so the warp is at game frame about 50-60 in Azahar (it was 140-250 with the sound groups loading one DVD-thread read per frame, and 595 before the direct boot; on the console 530-920 in the 2026-12-01 session, the same sound-group wait: `vi.c` `logo_sound_settle` now gives the DVD thread the time; the log lines `boot: logo state N at game frame F, T ms` show where the boot spends its frames) and the log line `warp: <map> ... (switch) at game frame N` gives it. Under `determ` the warp waits for frame 400, so A/B runs of different switches warp on the same frame. `warpingame` keeps the full boot. After the warp the game state matches the old path (GSW, RNG, party, inventory); the map finishes loading about 1 frame earlier. Tools count frames from the warp line, not from the boot (see `warprel`). `story=N` sets the story so far (GSW 0, default 0); `party=N` the partner (default 1, Goombella; 0 none) |
| `warprel` | With `map=`: `padscript` starts at the warp (its frames count from there; before 2026-12-01 the script's wait steps still counted down from the boot, so a script could end before the warp, for example under `determ`) and `shots=N`/`shotfrom=N` number shots by game frames after the warp (`shots/00185.ppm` is 185 frames after it). Needs a warp: no shots and no script without one. Used by `gx_perf_ab.py`, `determ_ab.py` and the console scenes; their `--abs` option keeps the old absolute numbers |
| `seed=N` | Seeds the game's RNG with N at boot and again at the `map=` warp and each `battle=` start, so a run starts the map from the same RNG state whatever the boot's frame count (on the console the warp frame varies from run to run). Logs `seed: N (boot and warp)`. `determ` implies `seed=1`. A/B runs always use a fixed seed: the run tools (`run_azahar.py`, `run_hw.py`, `hw_baseline.py`, console session steps) add `seed=1` when the switches name no `seed=` |
| `storyjump=<id>[.n]` | Starts a new game at a story point of the game's own story table (`src/event.c`, the rows the E3 scenario select uses): `<id>` is the row's text id (`STG1_16`; `.n` picks the n-th row with that id, from 0: `STG9_00.2`), or `<stage>.<row>`. As the scenario select does: the story flags cleared, GSW 0 set to the previous row's id (so the row's own scene plays next), every set-up function up to the row run (key items, flags), the row's partner and follower. Unlike the select it keeps the items the set-ups give. Without `map=` it warps to the row's map and entrance. Both builds (`port3ds/game/test_mode.c`). Replaces `story=`/`party=` |
| `fastboot` | Presses A every 6 game frames (held 2) through the boot sequences before the title (the warning screen, the logos), and stops for good once the title sequence starts or a `map=`/`sweep=` warp begins. `run_azahar.py`, `run_hw.py` and `map_sweep.py` add it by default; pass `nofastboot` (`--nofastboot` for `map_sweep.py`) to leave it out |
| `crashtest=<kind>` | Tests the crash handler (`crashwait=N` seconds on the crash screen, default 300; `crashframe=N` game frame of the test, default 60; `wdog=N` hang limit in seconds). Kinds, run on the game thread at that frame: `segv` (write to address 0), `fatal` (`plat_fatal`), `break` (`svcBreak(USERBREAK_PANIC)`), `hang` (endless loop, the watchdog fires after `wdog`). At boot: `self` (the handler called with made-up registers), `null` (write to `crashaddr`, default 4), `undef`, `boot-fatal`. Azahar never raises a fault for an unmapped access, so `segv` only logs `UnmappedAccess` there; use `self` for the exception path |
| `padscript=<steps>` | Scripted input: comma-separated `KEYS*frames` steps (`a*3`, `wait*40`, `start*3`, `a+b*2`). Frames are game frames (one per VIWaitForRetrace). Keys: `a b x y l r zl zr start select up down left right`; `cl cr cu cd` push the circle pad (the game's control stick) fully left, right, up or down. TTYD's menus and dialogs move with the stick, not the D-pad, so use `cu`/`cd` there. Up to 2048 steps |
| `padrec=<path>` | Records the pad state the game reads, once per game frame (the point where `padscript` advances), into a TPAD file at `<path>` (relative to `sdmc:/3ds/ttyd/`, or `sdmc:/...`). Flushed every 600 frames, when the `padscript` ends and at exit. Format and use under "Recorded inputs" |
| `padfile=<path>` | Plays a TPAD file back, one record per game frame, replacing live input, `fastboot` and `padscript`. After the last frame the input is neutral and `[PAD] padfile end at frame N` is logged. Works under `determ`. The GC debug DOL takes `padfile=/name.tpad` from the disc folder |
| `shots=N` | Saves every Nth frame's EFB (608x480, as the game drew it) to `sdmc:/3ds/ttyd/shots/NNNNN.ppm` and logs that frame's draw counts. `shotmax=N` limits the number (default 200). In Azahar about one shot in seven comes out all black although its frame drew normally (the log line shows the frame's draws); take shots a few frames apart rather than relying on one |
| `gxdump=N` | Logs every draw of frame N: primitive, texture, first vertex in clip space, its matrix, TEV and blend state, and the code that began it (resolve with `addr2line -e build/3ds/game/ttyd.elf`). Runs of draws with the same matrix and texture are one line. EFB copies are logged too |
| `gxdumpcopy=N,K[,S]` | From game frame N, dumps (as `gxdump`) K frames, every S-th (default 1) of those that follow a frame with an EFB copy (`GXCopyTex`) and saves each one's picture as `shots/dumpFFFFF.ppm` (F is the game frame). Use it for effects that depend on a copy target when the frame number is not repeatable between runs. Draw lines end in `draw <n>` and copy lines in `after <n> draws`, so a draw that samples a copy target can be placed in the frame. If a shot is still pending the picture is skipped, but the dump is logged |
| `npctrace=<name>` | While the NPC with that name (`*` = any; `hex:<bytes>` = the name's bytes in hex, for the Japanese names, which the first-entry line gives) moves under `evt_npc_move_position`, logs one `npctrace` line per frame: position before, target, `dist`, `step`, `moveDir`, `moveSpeed`, `moveDt`, the offset handed to `npcMoveSide`, position after and `wallHit`. Logs Mario's position once at the start and each NPC name once when it first enters the function. At most 600 lines |
| `sweep=N` | Visits each map listed in `sdmc:/3ds/ttyd/sweep.txt` (`<map> [<story>]` per line), N game frames each, saving `sweep/<map>.ppm` and logging `sweep: <map> ok`. Used by `tools/port3ds/map_sweep.py` |
| `evtdump=N` | Logs the running event scripts at frame N, with the messages their windows show |
| `vramfail=1` | Test only: copy targets (`GXCopyTex`) never get VRAM, so they take the linear-memory path: the copy is rendered into the shared VRAM scratch target in strips and each strip is copied (`GX_TextureCopy`) into the texture. The picture must equal the VRAM path's (checked: START menu in `gor_01` and `fx=indirect`, 0 differing bytes). The log says `gpu: no VRAM for a WxH copy target, format F (KB): free ..., largest block ...` once per target |
| `gputest` | Draws the orientation pattern at boot: red top left, green top right, blue bottom left of a grey screen |
| `loglevel=3` | Debug lines in the log (each converted disc file, primitives closed without `GXEnd`) |
| `noqtm` | Keeps the per-frame buffers in FCRAM even when QTM is mapped. QTM's application part (the first 2 MB) is used by default |
| `place=<name>:<tier>[,<name>:<tier>...]` | Forces a memory placement's tier (`qtm`, `linear` or `heap`) for A/B runs. Write spaces in names as `_` (`gx_record:linear`). Unknown names or tiers are logged as `[MEM] place=... ignored` and skipped; the GPU/DSP rules still apply |
| `qtmgpu` | Allows `GPU_READ`/`GPU_WRITE` placements in QTM. Off by default: GPU access to QTM is unverified on hardware. `DSP` placements never go in QTM |
| Placement names | `gx_record` (QTM), `log` (heap since 2026-12-02), `gx_index` (linear; the GPU reads it, so QTM needs `qtmgpu` and room: `place=gx_record:heap,gx_index:qtm qtmgpu`; `gx_state` and `audio_state` are gone), `gx_ring` (heap; exists with `gxthread=1/2/3`; fits QTM only with a small `gxthreadkb`, for example `gxthread=2 gxthreadkb=256 place=gx_ring:qtm`). The boot log's `[MEM] placed` lines and, with `memmap`, the `[MEMMAP] place_<name>` lines show where each one is. Plan and A/B method: [PORT_3DS_QTM.md](archive/PORT_3DS_QTM.md) |
| `vramtex=1` | VRAM texture tier (`port3ds/plat/vramtex.c`), default off: the hottest textures get a copy in VRAM (GPU `TextureCopy`, at most `vramtexrate` KB and 4 textures per frame) and the GPU samples that copy; the linear copy is kept. A failed VRAM allocation of a copy target evicts everything and pauses the tier for 600 frames. `vramtexreserve=KB` (default 512) is left free for copy targets, `vramtexmax=KB` (default 256, at most 1024) is the largest texture taken, `vramtexkb=KB` caps the tier. Off with `vramfail=1`. The picture must not change: compare `determ` shots with and without it |
| `gpufinite=0` | Temporary (GPU hang A/B, remove after the console test): turns off the guard that keeps values the PICA cannot take from the GPU (default on): CPU-path triangles with a NaN, infinite or >= 2^64 clip coordinate are not sent; shader-path clip rows with such a value become zero rows, other NaN uniforms and light values become 0. Logs `gx: CPU-path triangle with a non-finite clip position` / `gpu: ... made safe` once when it acts. Azahar determ: identical in gor_01 and pik_00 |
| `vramstats=N` | Every N render records, two `vramstats` lines, with the tier on or off: textures bound per frame from linear memory and from VRAM with their KB (an upper bound of what the GPU reads from each), binds, live textures, promotions, evictions, free VRAM; then KB by PICA format (bound per frame / live) and citro3d's command buffer use |
| `texstats=N` | Every N frames, logs texture hashes, bytes hashed, lookups, hash mismatches and uploads per frame. The first change of each texture is logged with its address, size, format, memory region and the caller of the last `GXInitTexObj*` for that address. The line also shows `trusted` (first uses per frame that skipped the hash), `grants` (trust grants in the interval) and `stale` (see `texverify`) |
| `textrust=0/1` | 1 (default): a cached texture whose image and TLUT spans lie in covered memory of the content-stable registry (`port3ds/plat/memstable.c`), unchanged since the hash that validated it, skips the per-frame hash (`gx_tex.c`; PORT_3DS_GX_PERF.md, "Texture trust"). 0: hash every texture on its first use each frame (A/B) |
| `texverify=1` | Test of `textrust`: hashes every texture anyway and compares with the trust decision. A trusted texture whose bytes changed is logged as `texverify: trust skipped a change` and counted as `stale` in the `texstats` line (and is converted again, as without trust). Must stay 0 over a sweep: `texverify=1 texstats=60` on `gor_01`, a `gon_02` battle, `usu_00`, `pik_00`, `aaa_00`, the pause menu, and `gallery.py fx --items 0-20 --no-dolphin --extra "texverify=1 texstats=300"`; `trusted` shows how many decisions the hash checked |
| `texfilter=<game\|linear\|mip\|nearest>` | Forces the texture filter mode (the `texfilter` option, which it overrides): `game` GX's filters as set (the port ignores GX mip levels), `linear` bilinear min and mag, `mip` bilinear plus a mip chain (GX's own levels where the texture has them, else a box filter at upload; trilinear), `nearest` point sampling. Never applied to `GXCopyTex` targets, textures a TEV stage reads as an indirect offset map, or textures with a side of 4 or less; one-bit-alpha cut-outs get no chain. A mode change drops every converted texture |
| `texlodbias=<float>` | Added to the level-of-detail bias of every sampler in `linear`, `mip` and `nearest` modes (positive blurs, negative sharpens; default 0). `game` mode ignores it (no chains there) |
| `texcensus=N` | Every N frames logs what the game asks for: distinct uploaded textures and sampler setups by GX min filter, mag filter and mip flag, GX formats, how many are copy targets, indirect maps or tiny, and the `texmem:` line (textures live, KB, KB of them mip levels). `texstats=N` also logs `texmem:` every N frames |
| `jobs=0` | Every `plat_job` runs inline: the A/B baseline for the core-2 job queue |
| `sdstats=N` | Every N seconds, an `sdstats` line: SD operations by kind (write, append, writeat, remove, rename, mkdir, read, disc) and the core that asked, queue depth now and at most, bytes written and read, and the **direct SD calls**: from core 1, and from cores 0/2 after the game loop began (must be 0; a warning gives the first caller's address and core). See [PORT_3DS_MULTICORE.md](archive/PORT_3DS_MULTICORE.md) |
| `jobstats=N` | A `[JOBS]` counter line every N frames while the counters change |
| `jobcore=C`, `jobprio=P` | Job worker core and priority (defaults 2 and 0x30, below the render thread) |
| `jobcheck=1` | Each split conversion runs with jobs and again inline from the same bytes, and the two are compared (`[JOBCHECK]` lines); the workers also assert the submitter's FPSCR |
| `jobw1=1`, `jobcore1=C`, `jobprio1=P`, `jobspin=US`, `jobtakeover=US` | Job worker 1 on core 1 (default 0x2F) for frame batches; idle spin before sleeping (30); batch takeover delay (300). See [PORT_3DS_GAMEPAR.md](archive/PORT_3DS_GAMEPAR.md) |
| `gamecnt=N`, `jobprobe=1` | `[GAMECNT]` counters of the game's hot loops every N frames; job wake-up round trips (PORT_3DS_GAMEPAR.md) |
| `mapnameidx=1/2` | Hash index for mapGetMapObj, hitNameToPtr, lightNameToPtr; 2 also runs the walk and counts mismatches (`[NAMEIDX]`) |
| `mapdispjob=1/2`, `mapdispgrain=N` | mapDisp's per-object outcomes in parallel; 2 also runs the loop and compares (`[MAPDISPJOB]`) |
| `sortjob=1/2` | qqsort of n >= 256 in two parallel halves; 2 also compares with the serial sort (`[SORTJOB]`) |
| `loadstats` | A `[LOADCONV]` line per load-time conversion, and a summary per load: per-kind time, DVD reads and wait |
| `convhash` | Adds an FNV-1a hash of each converted file to the `loadstats` lines |
| `arqspin` | ARQ waits poll with a yield (the old behaviour) instead of sleeping until the next ARQ callback |
| `loadprof` | Map-change and battle-start load profile: from the request (`SEQ_MAP_CHANGE`/`SEQ_BATTLE`) to the first field frame, one `[LOADPROF]` line (frames, wall, game-thread busy, retrace waits, DVD reads with caller wait, SD time and baton wake, ARAM transfers, conversion), the file-system calls and over-read, frames by reads finished in them, a DVD histogram by size, and then the game thread's busy time per frame over the first 90 frames of the new map. Turns on the `[LOADCONV]` lines too. See [PORT_3DS_JOBS.md](archive/PORT_3DS_JOBS.md), "Load profile" |
| `aramfast=1` | ARAM DMA callbacks come 20 us after the post whatever the size, instead of after the 80 MB/s transfer time |
| `discra=KB` | Disc read-ahead on the file thread: a read of at most 64 KB that starts where the previous read ended reads KB kilobytes from there in one SD call, and the next reads that fall inside come from memory. Measured as a loss (over-read, no time saved); off by default |
| `discbatch=1` | Requests queued behind the one the file thread is reading that continue it on disc and in memory are read in the same SD call; each still completes in order with its own result. The queue is almost always one deep, so it merges nothing in the measured loads |
| `dvdsettle` (default 1) | While a map change or a battle start loads (outside `determ`), a frame does not end until the DVD manager's queued reads have finished (at most 250 ms). A load then takes the frames the game's own logic needs (what `determ` and Dolphin show) instead of about one frame per read: `gor_01` 79 to 63 frames, `gor_00` 78 to 52 in Azahar. On by default; `dvdsettle=0` turns it off (`determ` never uses it). To be judged on hardware |
| `padlog` | Logs `padlog: 3ds=<held hex> gc=<GameCube button bits>` whenever the GameCube button state changes, to verify remaps |
| `lang=<en\|de\|fr\|es\|it\|nl>` | PAL: the game language. The default comes from the 3DS system language; any other language falls back to English |
| `hz=50` | PAL: preselects 50 Hz at the 50/60 Hz prompt (default 60 Hz) |
| `gxtrust=0/1` | 1 (default): display-list cache entries in unchanged, covered memory hit without hashing; 0 hashes every hit. `gxcache=2` still hashes and decodes trusted hits and counts `stale` / `mismatched` |
| `gxscribble=N` | Test only: at frame N, flips a byte of a cached list's array with no report. Verify mode must count it; normal mode keeps drawing the old vertices |
| `gxstatever=0/1` | 0 (default). 1: matrix loads don't bump the state version (its unchanged-state skip of `build_state` went with `gxdirty=0` in batch R1). No time saved yet |
| `gxfogcache=0/1` | 1 (default): the fog table is recomputed only when the fog parameters change, and sent with an id instead of a hash |
| `gxunlit=0/1` | 1 (default): unlit colour channels skip `channel_color` and the eye-space normal |
| `gxmerge=0/1` | 1 (default): consecutive draws with nothing recorded between them share one draw command. `gxstats` shows `gpu draws N (of M calls)` |
| `gxvsh=0/1` | 1 (default): the vertex-shader path. Display-list cache entries get PICA streams, immediate-mode draws and decoded lists go through a per-frame ring, and a pass group fully eligible for `gxvshk` frames is transformed on the GPU. 0: every vertex is transformed on the CPU (A/B, and the hardware fallback). Acceptance: `tools/port3ds/vsh_accept.py` |
| `gxvshk=N` | Hysteresis: eligible frames in a row before a group moves to the shader (default 30) |
| `gxvshdecal=0/1` | 1 (default): a decal-like draw on the CPU path links the earlier shader-capable groups in its viewport, so they take one path. 0 only counts the links; it breaks the offload rules |
| `gxvshimm=0/1` | 1 (default): immediate-mode draws and decoded lists may take the shader path; 0 keeps them on the CPU |
| `gxvsh_check=N` | Logs every pass group of frame N (path, eligibility, streak, reasons, decal links) |
| `zfixk=K` | Temporary (z-fight A/B, remove after the console test; `console_session/zfight.json`): 1..40, default 1 = the game's own map-decal depth bias. The map's decal groups (`MAPOBJ_FLAG_DEPTH_BIAS`, `mapdrv.c`) get their bias from a change of the projection z scale (about 6e-7 of NDC depth per joint index at near 1 / far 32768, 10 LSB of the GC 24-bit Z); K multiplies it so it stays above what the PICA depth path resolves. Not reproducible in Azahar (shaders run in 32-bit float there) |
| `zmode=1`, `zbd=N`, `zlog2=N` | Temporary (character z-fight A/B, remove after the console test; `console_session/charz.json`): zmode=1 draws the n-th shape of each pose n * N * 1e-8 of depth nearer (zbd default 3; `animZBiasBegin` in `animdrv.c`, projection p5 += n * delta) so coplanar layers tie to the later one as on the GC; `zlog2=N` logs the first N pose groups (eye position, depth in f32 and f24, camera matrix; `tools/port3ds/zfight_emu.py` emulates the f24 vertex stage from it). Azahar: zbd=3 identical, zbd=8 differs in 54 of 291840 pixels |
| `gxvshs16=0/1`, `gxvshkb=N` | s16 stream attributes where exact (default 1); stream memory in KB (default 6144) |
| `gxdepthshot` | Each shot also saves the depth buffer (`shots/NNNNN.dep`). Debug only |
| `gxclearrgb=RRGGBB` | Test only: the frame clear colour (the seam test uses `FF00FF`) |
| `shotfrom=N` | The first presented frame a shot may be taken on; with `shots=1 shotmax=K`, K consecutive frames |
| `determ` | Deterministic test mode: game time advances exactly one retrace per frame (1/60 s, or 1/50 s on PAL) from a fixed date. The retrace callbacks run once per frame on the game thread, each frame waits for queued DVD reads, sound interrupts follow the frame, and the output is silent. Two runs with the same switches and padscript give identical `gwdump` streams. Details in [PORT_3DS_TEST_INFRA.md](PORT_3DS_TEST_INFRA.md) |
| `gwdump=N` | A `gwdump` record every N frames: sequence, map, story flags (GSW), event values, Mario's position, the RNG state, battle state, clocks, pad, and a `GlobalWork` hash. Limit the range with `gwdumpfrom=`/`gwdumpto=`. Compare runs, or the port against Dolphin, with `tools/port3ds/gw_diff.py` |
| `fx=<name\|index>[,...]` | Spawns effects through `evt_eff` (`n64:` through `evt_eff64`) after the map is up. Options: `fxwait`, `fxgap`, `fxargs` |
| `battle=<id\|name>` | Starts the given entry of the current area's battle setup table after the map is up (`battlewait=N`). `<id>.<g>` (for example `8.2`) takes group g of the setup's group list instead of the game's weighted draw |
| `fonttest=sjis` | Draws fixed Shift-JIS strings (katakana, full-width digits, hiragana, half-width, kanji) over every frame in any region build, through the port's SJIS ROM font: `OSInitFont`, `OSGetFontTexture` and one GX quad per glyph (port3ds/game/test_font.c). Logs `fonttest: SJIS font loaded ...`. The glyphs are drawn at run time from the console's system font (the 3DS shared font, `port3ds/plat/sysfont.c`) into the IPL layout (cell order from `tools/port3ds/gen_sjis_map.py`); `OSLoadFont` logs `os_font: SJIS ROM font from the system font: N glyphs drawn, M not in the system font`. No font file is built or shipped. Where no system font is mapped (an emulator without one) the cells stay empty and the log says `sysfont: the system font is not available`. The JP build uses the same font for its system messages |
| `btlauto=perfect\|fail` | Runs battles unattended. `btlmoves=` gives the menu keys per turn (keys `a b x y l r z start up down left right`, `su sd sl sr` the control stick, which the battle menus read, `w` no key; at most 255 characters) and `btlstep=` the frames between presses. `perfect` forces every action command to succeed and `fail` presses nothing during them |
| `btlforce=1` | Test tool (Debug mode; not an A/B switch), with `btlauto`: every enemy move, not only the likely ones. The first `btlforcedraws=N` (default 1) random draws of each enemy action (`evt_sub_random`, `btlevtcmd_GetRandomValue`, `btlevtcmd_DrawLots`; hooks under `TARGET_PORT` in `src/`) are replaced by a sweep counted per enemy kind: the k-th action of a kind draws 0, the top value, then 1/2, 1/4, 3/4, 1/8 ... of the range (`DrawLots`: its k-th lot of non-zero weight). The generator advances as without the switch. Enemies get at least 99 HP and are refilled while they do not act; Mario's side is refilled every frame; at the first command menu of battle turn `btlturns=N` + 1 (default 6) the battle is ended. Log: `btlforce: enemy action ...`, `btlforce: unit U draw V of R (game G, sweep k)`. A choice the AI makes from state (HP, an ally alive, a status) is not forced. With `btlauto` alone (no `btlforce`), the game still logs `btlmove: unit U <kind> alliance A weapon <address>` once per move (`btlevtcmd_WeaponAftereffect`, `btlevtcmd_PayWeaponCost`); `ttest.py battles` names the weapon from the ELF |
| `shotat=F,...` / `fxshots=O,...` / `btlshots=O,...` | Gallery shots of game frame F (or O frames after each `fx=` spawn or `battle=` start): the port saves the EFB as `gallery/fFFFFF.ppm`, the debug DOL stops at `tst_shot_point` for `run_dolphin.py --shots` |
| `fx=0-80,n64:0-102` | `fx=` also takes index ranges, up to 128 effects per boot |
| `battle=0-5,7` | Several battles per boot, one after another, HP and FP refilled before each |
| `btllist` | Logs each map's NPC count and, once per area, its battle setup table (use with `sweep=`) |
| `stopframe=N` | GameCube debug DOL only: stops at game frame N, for `run_dolphin.py --break gcdbg_stop` |
| `ndspvoices=1` | Plays MusyX's dry DSP-ADPCM voices on NDSP channels 1–23, timed to the software mix on channel 0. Streams, PCM, voices with an aux send, and starts beyond the free channels stay in software, and a voice that later gets an aux send moves back. Loops that start inside an ADPCM frame are re-aligned at load. Default off. See [PORT_3DS_AUDIO.md](archive/PORT_3DS_AUDIO.md) |
| `ndspstats=N` | Every N seconds, `[NDSPV]` lines: voice-frames in software, on NDSP and with aux, overflows, starts, cache hits, re-aligned loops, late events, and the share of time in the mixer. Also channel 0 flushes, `flush ticks`, and with streams on: starts, refills, underruns, waits and dropped events |
| `ndspcachekb=N` | Size of the NDSP voices' sample cache in linear memory, in KB (default 4096) |
| `ndspstreams=1` | With `ndspvoices=1`, music streams play on NDSP channels: the ARAM ring (DSP-ADPCM or PCM16) is mirrored into linear memory and played as a chain of short wave buffers, refilled in step with channel 0. Default off. See PORT_3DS_AUDIO.md, "NDSP streams" |
| `audiostats=1` | The `audio: peak N of 32767 ..., U underruns, fill busy X%` line every 10 s. By default it is logged only for a 10 s window that had underruns, and `U` is that window's count. Tools that read this line (none parse its values today) need it on |
| `audiobatch=N` | Channel 0's 10 ms buffers are refilled once N are free and flushed in one call over the whole ring. N=1 (default) flushes each; N=2 halves the flushes and adds up to 10 ms latency |
| `stereoforce=<0..1>` | Simulates the 3D slider (Azahar has none headless). With the `stereo3d` option on and a value above 0, presented frames are drawn in stereo by depth reprojection (render once, warp per eye; [PORT_3DS_GPU_OFFLOAD.md](archive/PORT_3DS_GPU_OFFLOAD.md), "Stereo 3D"). With shots, each shot also saves the left and right screen targets as `shots/N.L.ppm` and `N.R.ppm` (400x240). 0 is identical to mono |
| `stereosep=<px>` | Total parallax at infinity at the full slider, in top-screen pixels (default 6, max 20) |
| `stereoconv=<1..99>` | Convergence: that percentile of the depth grid (default 50, the median) |
| `stereogrid=<W>x<H>` | Depth grid and warp mesh size (default 40x24, up to 80x48) |
| `stereostats=N` | Every N frames, a `stereostats` line: stereo and mono render-thread and GPU time, mesh time, 2D tail size and its depth writes, convergence; and a `stereostats per eye` line: render-thread us for the split (snapshot and left warp), the left tail, the right warp, the right tail, and the tail's record commands by kind |
| `stereolog=N` | Logs the draw order of stereo frames N and N+300 (S/s scene draw on the CPU/shader path, L/l screen-layer draw, C copy, X clear) and where the 2D tail starts |
| `scrshot` | Mono shots also save the top screen target as `shots/N.M.ppm` (400x240), for comparing against stereo eye shots |
| `gxthreadstats=N` | Every N frames, `gxthread` lines: frame, game busy, fence and idle times, the render thread and its core-2 share; and the render thread's last frame: its time, the part of it spent in `C3D_FrameBegin`'s vblank wait, records replayed (segments) and `plat_gpu_sync` calls since boot; with gxsplit the `gxthread   split frame` line; fences by cause. The line name is kept from the record path (deleted in batch R2): `gxthread 0 frame N:`. Cheap, unlike `gxstats` |
| `mapcost=1` | Debug mode, with `gxthreadstats=N`: the map draw lap timers (`gx_mapcost.c`, about 1.4 us per lap inside every map part) and their `mapcost` log lines. Off: one load and branch per lap. Contaminates `busy`; never use for perf A/B. |
| `gametime=1` | Debug mode, with `gxthreadstats=N` (period; 60 if absent): the game-time census (`gametime.c`: marks, `GT2` callee scopes, ray census in mario/party/hitdrv) and the `[GAMETIME]` lines; `gametime2=1` adds the per-event-command timer. Contaminates `busy`. |
| `c3dcensus=1` | Debug mode, with `gxthreadstats=N` and `gxdirect`: prints the `c3dcensus` line of the render thread counters (the counters are plain increments on the render thread; only the line is switched). |
| `fogcount=1` | Debug mode, with `gxthreadstats=N`: the fog fallback counters of the `gxthread   fog:` line (a load and branch per fog set otherwise). |
| `gxthreadstats=N` alone | Only the cheap per-frame lines (`gxthread`, `pace`, `gxdirect`, `gxone`, ...): safe for `busy`/`frame` A/B numbers. The four switches above carry the expensive timers. |
| `pmu=N` | Every N frames, one `pmu frame ...` line: the ARM11 performance counters per frame for the game thread (frame to frame, plus the SCU's external reads/writes `scu_rd`/`scu_wr`), the GX translator's busy spans, the `GXCopyDisp` translation (`present`) and the render thread's replay, each with its core: cycles (K), two events and spans per frame. `pmuev=rotate` (default) takes the next event pair each line (`drmiss imiss`, `stall_dep stall_ibuf`, `brmiss ext`, `stall_lsu dwmiss`, `tlbmiss devict`, `inst branch`); `pmuev=drmiss,ext` fixes a pair. Through `libs/ctr-devkit/perf` (`svcControlPerformanceCounter`, else `svcBackdoor` under Luma). Azahar has no PMU: the log says `pmu: not available` once. Sits beside `gxthreadstats=N` (same bracket points) |
| `gpufence=0/1` | 1 (default): before the game thread refills a render record's vertex and index arenas, it waits until the GPU has finished that record (the render thread publishes it once its next `C3D_FrameBegin` has drained the GPU queue), and `plat_gpu_sync` waits for the GPU, not only the render thread. 0: the old hand-over (render thread idle only) |
| `gpusyncall=1` | Every render record (segments and mid-frame syncs too) waits for a vblank, the behaviour before Step 1; default 0: only a frame's first record |
| `gxflushrender=0/1` | 1 (default): the record's stream ranges are flushed from the CPU cache by the render thread before it replays them; 0: by the recording thread at submit |
| `gxstatedelta=0/1` | 1 (default): state changes are recorded as the changed words; 0: every state in full |
| `gxurow=0/1` | 1 (default): the render thread skips shader uniform rows equal to the value it set last in the record; 0: every row is set every time |
| `gxbatch=2` | Verify of the prebuilt batches of cached display lists (`gx_dlcache.c`; PORT_3DS_GX_PERF.md, "Core-2 round 2"), which are always on since batch R1 (0727eecb, docs/PORT_3DS_SWITCHES.md) where the cache allows them (not with `gxcache=2`, `gxthread=3`, `gxscribble` or while the bounding box is armed). 2: every member is also checked the per-list way, hashes included (`verify failures` in the `gxbatch frame N:` line, which `gxthreadstats=N` prints). Kept until gxlobj and nmap are decided (their gates use it). No other value is read; `gxbatchkb` is gone (512 KB of indices, constant) |
| `gxstatecache=2` | Compiled TEV setups are always kept and reused since batch R1 (0727eecb). 2: every reused setup is compiled again and compared (`verify mismatches` in the `gxthread   statecache:` lines). Kept until gxlobj and nmap are decided (their gates use it). No other value is read |
| `gxstatededup=0/1` | 1 makes a state call whose words are already in force return before it changes anything. Measured as a loss (+11 to +14% core-0 busy); kept for measuring only |
| `gxonehop=0/1/2` | Stage 5 (`plat/gpu.c`, PORT_3DS_GX_PERF.md "Stage 5"). 0 (default): off. 1: the game thread writes the shader path's PICA words itself (the kept blocks, uniform rows, cull, draw packets, fog LUT) into a word arena per record; the render thread copies the runs and does only citro3d's part (flushes, the `lit` and light-count uniforms, captures of new keys, stereo marks, clears, copies, CPU-path draws). Implies `gxdirect=1` and turns `gxthread` off. 2: renders as `gxdirect=1` and builds the words of mode 1 next to it; after each mono record they are compared word for word with the words the replay wrote (`gxonehop verify` warnings). `gxonehopkb=N`: the arena size per record (default 512). With `gxthreadstats=N`: two `gxonehop frame N:` lines (draws, merges, blocks copied per class, captures, flushes, uniform ops, marks, word runs; render-side runs, words, captures; verify records, mismatches, records not compared) |
| `gxdirect=0/1/2` | Render thread (`plat/gpu.c`). 0: shader-path draws go through citro3d (`C3D_FVUnifSet`, `C3D_UpdateUniforms`, `C3D_DrawElements`, the state setters). 1 (default since 2026-11-27): the replay writes their PICA words itself: kept register blocks per state class (TEV, textures, pixel pipeline) and per (stream, layout), captured once from citro3d and then copied; uniform rows as `GPUREG_VSH_FLOATUNIFORM` writes; the draw as `C3D_DrawElements`' packet. 2: as 1, and every block, uniform run and draw is also built through citro3d and compared (`gxdirect verify` warnings). With `gxthreadstats=N` or `gxstats=N`: a `gxdirect frame N:` line (blocks copied and captured per class, citro3d flushes, uniform runs, verify checks and mismatches) |
| `texfast=0/1/2` | 1 (default since 2026-11-27): 256-slot lookup cache in front of the texture cache scan (PORT_3DS_60FPS.md "texfast"). 2: every fast hit is also checked the slow way (mismatches in the log). 0: off |
| `texasync=0/1` | 1 (default since 2026-11-27): texture decode and format conversion of display-list textures run on the job worker (PORT_3DS_60FPS.md "Texture work off the game thread"). Needs `textrust=1` (default); with `textrust=0` it is off. 0: all on the game thread |
| `dlspread=N` | Display-list cache, at most N new entries built per frame, the other lists draw uncached and build later (map-load hitch). Default 0 (off, no limit; `gx_dlcache.c` reads `dlspread` with default 0). Commit e18bc6d5 made it 1500; merge d6f023e2 (2026-11-27) set it back to 0 ("cost 0.4-0.9 s per map load, no gain measured"). Needs `gxcache=1` (default) |
| `tex16=0/1` | Texture format choice (`gx_tex.c`, `pick_format_ex`). 0 (default since 2026-11-27): exact. A grey texture is LA8; an opaque one is RGB565 when every colour fits it exactly (R/B 5 bits, G 6 bits; a value fits when its n-bit code gives it back through GX's widening `code*255/(2^n-1)` or the PICA's bit replication) and RGB8 otherwise; a one-bit-alpha one is RGBA5551 when every colour fits 5 bits and RGBA8 otherwise (with `texcompact`, RGBA4 where every channel is a multiple of 17). A cut-out stored as RGBA8 keeps no mip chain, as before. 1: the old choice, RGB565 / RGBA5551 whatever the colours (low bits lost). With `texstats=N`, a `texexact:` line every 120 frames: uploads, and the textures and level-0 KB that changed format |
| `gxsync` | No render thread: records are replayed on the game thread |
| `yieldsleep[=us]` | When `OSYieldThread` finds no other ready OS thread, sleeps `us` µs (default 100) instead of returning at once. This stops the DVD manager's `proc_main` spinning on core 0. Default off until measured on hardware |
| `yieldstats=N` | Every N seconds, a `[THREADS]` line: each OS thread's share of baton-holding time, idle yields, and time slept by `yieldsleep` |
| `shotbottom=N` | Saves the bottom screen as `shots/bNNNNN.ppm` (320x240, at most 60) every N ticks. A tick is a game frame, or a ~16 ms menu poll while the Options menu is open, so it also catches the open menu (the log line says `menu=1` or `menu=0`). Layout: rows 1-2 HUD, rows 3-30 log; a menu open covers all 30 rows, the log goes to a 28-row buffer only, and the close repaints HUD and log from the buffers, changed lines only (`plat/menu.c`) |
| `crashshot=PREFIX` | Test aid: once the crash screen is drawn, both frame buffers are written as `PREFIX_top.ppm` and `PREFIX_bottom.ppm` (for example `crashshot=shots/crash`). It reads the buffers the CPU drew, so it shows what the console would show |
| `gpudump=N` | Writes the PICA command lists of every record of game frame N to `sdmc:/3ds/ttyd/gpuhang/dump_f<N>_r<seq>.bin` (raw little-endian u32 words, `_p<k>` for a second list of the same record; every list the GPU runs for the record, flat and in execution order: citro3d splits and the chunk runs of layout K, then the head list, with chunks a list calls spliced in after the call; the `.txt` has `lists=`, `binwords=` and one `piece<i>=` line per list, which `gpu_cmd_diff.py` uses to name the list of a finding; the `.mem` covers the regions all of them read) and a `.txt` with the record number, the command buffer, vertex and index arena ranges (virtual and physical). Same files as the GPU hang dump, so the same frame can be compared with `tools/port3ds/gpu_cmd_diff.py` (below) |
| `gpuhangtest=N` | Test aid: the render thread stops before `C3D_FrameBegin` of game frame N and never goes on, the console's GPU hang state: the fence timeout dump, the watchdog report with the crash screen and the recovery can be tried in Azahar (`wdog=N` sets the watchdog limit) |
| `devupdate` / `nodevupdate` | The update server (see `devupdate.c`): `devupdate` forces it on, `nodevupdate` off in a development build. The Select menu's "Update server" row sets the option `devupdate` in `options.txt` (on: the server starts at boot, even in a release build; off: a dev build does not start it); it takes effect at the next launch. Order: relaunched by devupdate, switch `devupdate`, option on, then (dev build, no `nodevupdate`, option not off) |
| Select menu "Relaunch" | `plat_relaunch`: logs `relaunch requested, args "<switches>"`, saves options, sets the next launch's switches and ends with `plat_quit(1)`. Azahar has no APT chainloader: the log line is the check, and `sdmc:/3ds/ctrdk-emulate-relaunch` makes the library write the args to `sdmc:/3ds/ctrdk-launch-args.txt` for the harness |

**Default GX switch set (2026-11-27; the `gxthread` record path was deleted in batch R2, 2026-12-01).** On: `gxdirect=1 texasync=1 texfast=1` (each `name=0` turns it off); `gxdirty`, `gximmdirect` and `gxsdl` were in this set, they are plain code since batch R1 (0727eecb) and read no switch; `dlspread` is 0 (off) since merge d6f023e2. `gxonehop` (0), `efb608` (off) and `gpucore` are unchanged. Dependencies:

| Switch | Needs | Now |
|---|---|---|
| `gxdirect` | nothing; it is the render thread's replay | active; alone about neutral (frame times equal to the default in the 2026-11-26 gates), with the dirty classes (gxdirty, plain code since R1) the C1 gain |
| `gxonehop` | forces `gxdirect=1` | n/a |
| `texasync` | `textrust=1`; not with a mip chain mode (`texfilter`) for that texture | active |
| `texfast` | nothing | active |
| `dlspread` | `gxcache=1` | off by default (0); when set, limits builds at a map load |
| `tex16` | nothing; `texcompact` adds the 4-bit and L8 formats | active (exact is the default) |
| `debug` / `devmenu` | `debug=1` / `debug=0` force Debug mode on / off for this launch (see "Debug mode"; `retail=1` is `debug=0`). The developer menu (ZL+SELECT) is open while Debug mode is on: the Options "Debug mode" row (page Debug, `debugmode=1` in `options.txt`; 0 auto, 2 off, as choice indexes), or auto in a development build (`plat_is_dev_build()`, the `-dev` version test). The old switch `devmenu` has no effect any more (Debug mode on already opens the menu; Debug mode off ignores switches). So a HOME Menu start of a tagged release opens it after setting Debug mode on. SELECT alone opens the player Options menu, so a `padscript` that pressed `select` for the old developer menu now opens Options. While the Options menu is open, `padscript` steps advance once per ~16 ms menu poll, not per game frame. Example: `wait*900,select*3,wait*5,right*2,wait*5,select*3` |
| `devupdate` | Starts the ctr-devkit updater at boot (TCP 5050, `devupdateport=N`, `devupdatetoken=TEXT`), and a crash then goes to recovery mode instead of waiting for START. Part of Debug mode: on by default while Debug mode is on unless `nodevupdate` is given or the Select-menu "Update server" option is off (then this switch turns it on); with Debug mode off never (only `retailkeep=devupdate*` keeps it). See "ctr-devkit: crash and devupdate" below |
| `nodevupdate` | Turns the updater off in a development build (no effect when `devupdate` is given) |

Sound needs `sdmc:/3ds/dspfirm.cdc` (dumped from a console with DSP1), in the profile's SD card as on the console. Without it the game runs silently with the same sound timing. `--lle-audio` makes Azahar run that firmware itself (its LLE DSP) instead of its own model of it, which is slower but closer to the console. `wavdump=N` saves the first N seconds of the game's mix as `sdmc:/3ds/ttyd/audio.wav`, and the log has the output's peak level every 10 s with `audiostats=1` (otherwise only for 10 s windows with underruns). The log also has one `map: <from> -> <to> (entrance <bero>)` line per map change.

### Map sweep

```sh
tools/port3ds/map_sweep.py --story 30 --frames 120        # every map on the disc
tools/port3ds/map_sweep.py --area tik --story 30          # one area
tools/port3ds/map_sweep.py --maps gor_01,hei_00
```

A battle that a map starts counts as a pass (`ok (battle on entry)`): the game raises `BATTLE_SEQ_END`, the flag `battleMain` sets itself, so `seq_battleMain` exits through `battle_exit` to the field and the sweep goes on (victory screens skipped).
It writes the map list to the SD card, runs the game with `sweep=N`, and reads the log. A run that ends early (a crash, a stall, a battle a map starts on entry) is followed by one that resumes after the map being visited. Results are in `build/map-sweep/`: `results.json` (each map `ok`, `timeout`, `stopped`, `crash`, `stall` or `not in map table`: the storybook's `stg` maps, which the map change cannot enter), `shots/<map>.png`, and for a crash or stall the whole game log in `logs/<map>.txt`. Maps are entered without an entrance, so Mario starts where the map's default position puts him (often below the ground, from where the game's fall recovery lifts him).

### Story sweep

```sh
tools/port3ds/story_sweep.py                          # every point of tools/port3ds/story_points.json
tools/port3ds/story_sweep.py --only ch1_,ending_      # names starting with these
tools/port3ds/story_sweep.py --report                 # re-classify and rebuild table.md and index.html
tools/port3ds/story_sweep.py --points tools/port3ds/story_points_visual.json   # the 9 points of the known visual differences, to the frame of each (about 15 min)
```

A full input replay of the story does not exist, so the story is checked at checkpoints.

- **Points.** `tools/port3ds/story_points.json` holds 76 rows of the game's own story table (`src/event.c`, `stageN_evt`, the rows the E3 scenario select applies): 4 to 9 per chapter, covering the chapter cards, key cutscenes, boss arenas (with `btlauto=perfect`), every Peach and Bowser interlude chosen, three of Bowser's side-scrolling stages (`kpa_02`, `kpa_03`, `kpa_05`), the epilogue and the credits. Each names its `storyjump` id, the map and entrance, the GSW 0 value the jump sets (`story`) and the partner. `padscript: "mash"` presses A every 30 frames from frame 640, through dialogue. By default a point runs 1100 game frames (the warp is at frame 604), with shots at 700, 850, 1000 and 1080. The chapter cards and the ending run 1600 frames. A point's `frames` and `shots` override these. Keep runs short (the owner's rule); `--only` picks points.
- **Runs.** Both builds get the same switches: `storyjump=<id> determ gwdump=20 shotat=<frames> padscript=...`. The port runs in Azahar (`run_azahar.py`, slot-locked; own profile `build/story-azahar/`) and the debug DOL in Dolphin (`run_dolphin.py --gcdebug --shots`, own profile, port 55677), one of each at a time, side by side. If the Dolphin shot run fails, Dolphin runs again without shots (the Null backend), so the state is still compared.
- **Comparison.** The `gwdump` records are compared as `gw_diff.py` does (all fields but the raw `gw` hash), and each shot pair (port EFB and GameCube XFB, both 608x480 at the same game frame) as `gallery.py` does (mean of the largest channel's absolute difference, 0-255).
- **Results** (`build/story-sweep/`: `results.json`, `table.md`, `index.html` with the pairs and amplified differences, `logs/<point>/`), worst first:
  - `port-crash`;
  - `hang` (the port stopped before the last frame);
  - `gc-failed` (the Dolphin run failed);
  - `state-diverged` (first frame and fields; `rng/event only` when only `rng`, `evtgw` or `gwv` differ, the sound-timing difference of backlog lane F 5);
  - `image-diff` (a shot before the divergence over `--image-threshold`, default 12);
  - `ok`.
  Edge filtering and the XFB's YUV 4:2:2 round trip alone give a mean of about 4 to 10 in busy scenes.

#### Story sweep results (2026-11-23)

The run used 1800 frames per point (2400 for the chapter cards and the ending), about 5 hours for the 76 points. Under the owner's short-run rule the defaults in `story_points.json` are now 1100 frames (1600 for the chapter cards and the ending). Shots are in `build/story-sweep/{port,gc,diff}/<point>/fNNNNN.png`.

| Result | Points |
|---|---|
| Port crash or hang | **none** |
| State equal for the whole run (`ok` 32, `image-diff` 8) | 40 |
| Diverged, first field `rng` only | 22 |
| Diverged, Mario's position by one float ULP only (`ch2_stg2_00`, `ch2_stg2_25_02`, `ch5_stg5_00`, `ch5_stg5_42`) | 4 |
| Diverged at frame 680 to 720, Mario's height and `rng` | 8 |
| Diverged, `gsw` hash (`ch3_stg3_00`, frame 1600, Glitzville chapter card) | 1 |
| Dolphin failed (`ch5_stg5_10`) | 1 |

The epilogue, the credits (`end_00`) and every Peach and Bowser interlude and Bowser stage in the list run through with state equal or diverging only in `rng`.

Divergences:

- **`rng` only.** The random-number state differs first, at different frames. These are most likely the sound-timing difference of backlog lane F 5 (Dolphin skips silent voices, so sound-driven events and their `rand` calls come at other frames). This was not confirmed per point.
- **One ULP.** The PowerPC rounds Mario's position one bit differently from the ARM build (fused multiply-add), for example `4139b208` against `4139b207`. This is expected between the two CPUs.
- **Frames 680 to 720.** These are the `mash` points whose map starts with Mario free to move (`ch6_stg6_39`, `ch6_stg6_48`, `ch7_stg7_26`, `ch8_stg8_01`, `ch8_stg8_15`, `ch8_stg8_15_1`, `ch5_stg5_42`, `ending_stg9_00_12`). The A press at frame 700 makes Mario jump on the GameCube; on the port he jumps one press later. The two runs are equal at frame 700, input included. Fixed: `marioChkJabara` (`src/motion/mot_jabara.c`) read the turn count `a` after `marioGetRub` returned -1 (stick at rest) without setting it. With the Ultra Boots, ARM stack garbage made the A press a Spring Jump instead of a jump; on the GameCube the slot holds a value below 1. `port3ds/CMakeLists.txt` now builds that file with `-ftrivial-auto-var-init=zero`. The 8 points match through frames 690 to 780 (`ch5_stg5_42` apart from Mario's z by one ULP).

Real visual differences (port against GameCube, state equal at the shot):

1. **Map fog is missing or much weaker on the port.** The GameCube darkens and tints distant geometry (and, more weakly, near geometry) toward the map's fog colour; the port draws it unfogged. Seen in `tik_01`, `tik_02`, `tik_05` (scores 22 to 25), `gon_06`, `gon_11` (Hooktail's walls stay bright grey against a dark blue room), `las_26` (Gloomtail), `las_29`, `tik_00` and more mildly elsewhere. It is the same with `gxvsh=0`, so it is not the vertex-shader path. The map code (`mapdrv.c`, `fog_table` from the converted `map.dat`) is shared; the converter swaps `fog_table` with `MapFileFog`. Suspects: the PICA fog LUT's depth mapping (`fog_lut` in `gx_draw.c`, window depth 0..1) against the depth the port writes. Pairs: `prologue_stg0_13_1/f01100`, `ch1_stg1_16/f01100`, `ch8_stg8_04/f01100`, `ch8_stg8_end/f01100`.
2. **The chapter card's "CHAPTER" letters are dark grey on the port.** On the GameCube they are rainbow-coloured with a white outline. All chapter cards are affected (`sys_01`, score about 17). It is the same with `gxvsh=0`. Pair: `ch1_stg1_00/f01300`.
3. **Glitz Pit big screen (`tou_03`).** The screen above the ring shows the scene (an EFB copy) on the GameCube; on the port it is black apart from a partial strip. Pairs: `ch3_stg3_06/f00900`, `f01400`.
4. **Glitz Pit audience (`tou_03`).** The audience sprites are smaller, and in other places, than on the GameCube, while the state (RNG included) is equal through frame 1800. Pair: `ch3_stg3_06/f00900`. Needs a closer look.
5. **Pirate's Grotto water (`dou_00`).** The water is darker and opaque on the port. On the GameCube it is lighter and translucent, and the submerged barrel shows through it. Pair: `ch5_stg5_19_01/f01100`.
6. **Area-name banner.** It appears a few frames earlier on the port (its mosaic is on screen at frame 720 in `nok_00`; the GameCube has no banner yet). Pair: `ch1_stg1_01a/f00720`.
7. **`tik_00` in the epilogue (`ending_stg9_00_12`).** The GameCube frame is softly blurred and fogged; the port's is sharp and bright. The state diverged at frame 680 (a frames 680 to 720 point), so check this again.

Dolphin (tool) issues found by the sweep:

- **Debug DOL stack overflow (fixed).** A long `padscript` overran the 512-byte line of the debug DOL's `tst_log` when the switches were echoed at boot. The game crashed (invalid reads in `OSDumpContext`) and Dolphin died with SIGILL (`prologue_stg0_00`, the first run). The echo is now cut to 400 characters (`gcdebug.c`). The rerun passes.
- **Dolphin's Vulkan backend crashes (SIGSEGV)** between frames 1400 and 1720 in `ch3_stg3_06` (`tou_03`) and `ch5_stg5_10` (`muj_20`): 3 times out of 3 and 2 out of 2. The same `tou_03` run with the Null backend (no shots) runs through, and its state equals the port's through frame 1800. `story_sweep.py` now repeats a failed shot run without shots, so the state is still compared.

### Prologue scene (`prologue`)

The new-game prologue on aaa_00 (room-to-map crossfade and page curl at about game frames 3880-4120, logo and ocean
about 4300-5100, ship about 6400-8300). It is a named scene in `tools/port3ds/gx_perf_ab.py` (`SCENES["prologue"]`, so
`determ_ab.py`, `gx_perf_ab.py` and scripts that import `SCENES` accept it). The switches are
`map=aaa_00,prologue padscript=wait*1450,a*3,wait*57,...`: A from frame 1450, 3 frames of A every 60.
A run takes about 170 s to frame 4300 (use `--long`; one Azahar at a time).

```
# vramtable=1 against 0 over the copy-target scene: a shot every 8 frames, 3880..4256
python3 tools/port3ds/determ_ab.py --build build/3ds/game-dev/ttyd.3dsx --stall 0 \
  --a "vramtable=0 vramstats=30 copystats=30" --b "vramtable=1 vramstats=30 copystats=30" \
  --scenes prologue --first 3880 --count 48 --stride 8 --long 450
# counters (fog fallback line, copy-target slot lines): frames to 8400 cover the logo, ocean and ship scenes
python3 tools/port3ds/run_azahar.py --build build/3ds/game-dev/ttyd.3dsx --log 3ds/ttyd/latest.log --frames 8400 \
  --long 1200 --stall 0 --switches "<SCENES['prologue']> gxthreadstats=30 fogcount=1 vramtable=1 vramstats=30"
```

`determ_ab.py --stride N` takes a shot every N frames (`shots=N`); `--first` should be a multiple of N.
The `gxthread   fog:` line (Debug mode, `gxthreadstats=N fogcount=1`) gives per frame the draws with a valid GX fog:
how many used the ramp stage and how many fell back to the PICA fog (3 texture units, no free TEV stage, `gxfogramp=0`).

### Scene list and live changes (one boot, many measurements)

A console run costs about 40 s, most of it the boot (relaunch, logos, the direct-boot warp). Two tools remove the boot from the loop.

**Scene list.** Switch `scenes=<scene>;<scene>;...` with `scenedwell=F` (game frames per scene after it is up; default 300, least 60). A scene is `<map>[,<bero>]`, `battle` (setup 1 on `gon_02`, as the hw_baseline scene `battle`) or `battle:<map>:<setup>`. The first scene is the switch warp (it replaces `map=`; `story=` and `party=` apply as for `map=`). After the dwell the game warps to the next scene with the same call as the debug menu (`seqSetSeq(SEQ_MAP_CHANGE)`); a battle is ended first with `BATTLE_SEQ_END`, as the map sweep does. Add `btlauto=perfect` when a scene is a battle (the session tool does). The log has `scene K/N: <scene> at game frame F` (warp started), `scene K/N: up at game frame F` (the map is in SEQ_GAME, or the battle is set up; the dwell counts from here) and `scenes: done at game frame F`. A scene that is not up after 900 frames logs a warning and the list goes on. `port3ds/game/test_scenes.c`; each later warp calls `tst_seed_apply` (the `seed=` switch), as the first warp does. Not tested: the same map twice in a row (the "up" test would pass at once).

**Live changes.** `devupdate.py set key=value [key=value ...]` (ctr-devkit protocol command 8) changes a switch while the game runs. The update server thread asks the game's allow-list (`port3ds/game/test_live.c`) and queues the change; the game applies it at its next frame boundary and logs `live: <key>=<value> at game frame F`. A key that is not on the list is refused with `live: <key> not live-safe` in the log and `error 30 ...` on the PC; so is a value out of range or a missing precondition. Debug mode off: no update server, so nothing can be set. Cost when unused: one load per frame.

| Key | Values | Why it is live-safe | Precondition |
|---|---|---|---|
| `hitfast` | 0, 1 | collision rays test the box pointer per entry (`entry->boxes != NULL`); boxes of the loaded map stay as they are, so a live 1 gives the sphere reject at once and the triangle boxes for maps loaded after the change | none |
| `npcmemo` | 0, 1 | the setter memo is tested per call; its table is emptied at every change, so no entry from before is used; `=2` (verify) is not live | none |
| `nmapfast` | 0, 1 | the kept uniform block is a full copy of the published one in both modes and the delta upload falls back to the full one when the id chain does not match; per draw test | `nmap=1` running, no `gxsplit=1` (the words side would read it on another thread) |
| `gxsplitpub` | 0..4096 | one 32-bit word read by the decode thread once per event | `gxsplit=1` running |

Refused on purpose (read once at boot, they pick memory, threads or a code path): `gxsplit`, `gxone`, `gxchunk`, `nmap`, `nmapcov` (decides which meshes are native parts when a map is built), `resmode`, `efbpack`, `vramtable`, `gxckheld` (chunk state carried between frames), `texfast` (a fast-lookup cache that is not rebuilt), `gxsubmit`. To add a switch: write its setter beside its cached value, add a row to `k_live` in `test_live.c`, and add it here.

**Checked in Azahar (2026-12-02, dev build #1038).** `scenes=gor_01;pik_00;battle scenedwell=300 btlauto=perfect`: one boot reached all three scenes (`up` at game frames 280, 623, 1041) and `scenes: done`; the parser gave 4, 5 and 3 windows per scene. Live A/B (`session.py` step `liveab`, `npcmemo` 0/1/0/1, config B, `determ seed=7`, session started with `devupdate.py azahar-session start --supervise`, step run with `--no-supervisor`): `live:` lines at game frames 777, 911 and 1110, four phases of 2 windows; the determ shots 185-187 (before the first change) equal a plain `map=gor_01` run with `npcmemo=0` byte for byte. `set gxsplit=1` and `set hitfast=5` are refused (`error 30`). Azahar's speed is about 20 game frames a second, so its ms are ratios only.

**session.py step types.** Both run over the game's own dev server (restart, log, set) and need no supervisor; with `--no-supervisor` nothing changes.

```json
{"id": "SC1", "type": "scenes", "scenes": "gor_01;pik_00;battle", "config": "D", "dwell": 300, "settle": 60, "min_windows": 2}
{"id": "LV1", "type": "liveab", "scene": "gor_01", "config": "B", "key": "npcmemo", "a": 0, "b": 1, "windows": 3, "cycles": 2}
```

`scenes`: one launch; `hw_baseline.parse_scenes` splits the 60-frame `gxthread` windows per scene (a window counts when it starts `settle` frames after the "up" line); the step records `scenes.json` and `scenes.md` beside the log and passes when every scene has `min_windows` windows. `liveab`: one launch in the scene with `key=A`; every `windows` windows the tool sends `set key=B`, then `set key=A`, ... (`2 * cycles` phases); `hw_baseline.parse_live` splits the windows per phase by the `live:` lines (the first window after a change is cut, because it started before the change; the first phase skips `settle`, default 120 frames, after the scene is up); `liveab.md` has a row per phase and the mean of the A phases against the B phases. Boot to boot noise (a different warp frame, a different heap) is gone because both values run in the same process. Both step types are for measuring a change that can be switched live; a switch that cannot (see the refused list) still needs one launch per value. A live A/B is not a replacement for the boot run of the final decision on a switch whose effect depends on loads (`hitfast` boxes).

### Crashes, svcBreak and hangs

Exceptions, `plat_fatal`, the watchdog (`wdog=N`, default 10 s without a frame) and every `svcBreak` (the game links with `--wrap=svcBreak`, so libctru and citro3d panics count) go through one report path in `port3ds/plat/crash.c`.
It writes `[CRASH]` lines to the log, `crash.txt` (appended, kept across boots) and the live log: registers, the stack scan, and for a hang the registers and top stack words of every port thread (SVC `0x3B`; Azahar returns an empty context, which the log says).
Then it shows a crash screen on both screens, drawn by the CPU into the libctru frame buffers (it never calls `C3D_Fini` or `gfxExit` and uses no GX command: a hung GPU cannot stop it; the log line `[CRASH] crash screen drawn` comes after the draw and swap returned) (top: what happened, thread, PC/LR, FAR/FSR, map, frame, build, whether `crash.txt` was written; bottom: the call chain, two addresses per line) until START or 5 minutes, then releases the DSP and ends the process. The watchdog thread ends the process if the report takes over 5 s before the screen is up.

`tools/port3ds/build.sh` archives each game ELF as `build/elfs/<build number>_<hash>.elf`. Resolve a report with it:

```sh
tools/port3ds/crash_report.py build/azahar-last/game_log.txt      # or a crash.txt, or --ftp <console ip>
tools/port3ds/run_azahar.py --build build/3ds/game/ttyd.cia --switches "crashtest=break crashwait=3" \
    --until "exiting the process" --expect-crash --timeout 90 --stall 60
```

### Finding a hang

```sh
tools/port3ds/hang_probe.py --switches "map=jin_09 story=30 wdog=400" --after "OSLink jin" --wait 6 --samples 4 \
    --peek 0090e208:2
```

Runs the game under Azahar's GDB stub, stops it `--wait` seconds after the log matches `--after`, and prints each thread's PC, LR and registers with their functions, the game thread's stack (code addresses found on it), and any `--peek ADDR:SIZE` memory, for each of `--samples` stops 0.5 s apart. `wdog=N` (switch) raises the watchdog's 10 s limit so the probe has time. When a hang shows the game thread not moving at all, look at `build/azahar-last/azahar_log.txt` for `UnmappedAccess` lines first: Azahar lets reads of unmapped memory return zero, where the console would crash.

### GPU hang (PICA stuck): dump, crash screen, recovery

After a map warp the console's GPU can hang: the log repeats `gpu: fence wait for seq N: done seq N-1, busy 1, ... render phase 1 (rec N+1)` (the render thread waits in `C3D_FrameBegin` for a command list the GPU never finishes).

- **Dump.** On the first 2 s timeout of the fence wait (`plat/gpu.c`) `plat/gpudump.c` writes, to `sdmc:/3ds/ttyd/gpuhang/`, `hang_f<game frame>_r<seq>.bin` (the raw words citro3d wrote for the record the GPU has not finished, `done seq + 1`; the command buffer still holds that list because the render thread has not reached its next `C3D_FrameBegin`) and `.txt` (record, frame, word count, command buffer address, vertex and index arena ranges in virtual and physical addresses, the linear and VRAM ranges, the render phase line). The log gets `gpudump: hang record ...`. Get them over devupdate (`files_ro_dir` is the data folder, also in recovery mode):
  `devupdate.py --ip $N3DS_IP files ls @/gpuhang`, `... files get @/gpuhang/hang_f59_r60.bin -o hang.bin` (and the `.txt`).
- **Same frame in Azahar.** `gpudump=N` writes the same files for every record of game frame N (`dump_f<N>_r<seq>.bin`). The game frame number is the one in the hang log line (`game frame` of the dump file name). Warp the same way (`map=` ...) and compare:
  `tools/port3ds/gpu_cmd_diff.py hang.bin dump_f59_r60.bin` decodes both (register id and name, byte mask, values, consecutive writes), lists writes that look invalid (unknown register, mask 0, nonzero padding, truncated command, register span past the file, address outside linear memory and VRAM, misaligned buffer address, attribute buffer outside memory) and prints the first differences (`-n N` how many). Address register values are masked in the comparison (the console and Azahar allocate differently; `--addr` compares them). `--full` prints every command; one file alone just decodes it.
- **Azahar test.** `gpuhangtest=N` stops the render thread before the record of game frame N: the fence timeout dump, the watchdog (`wdog=N`), the crash screen and recovery all run (`crashshot=shots/crash` saves the screens).
- **Crash path.** Nothing in the crash report, the screen or recovery waits for the GPU or the render thread: no `C3D_Fini`, no `gfxExit`, no `gspWaitForVBlank`. A relaunch while the GPU is hung (`devupdate.py restart`) skips the GPU wait of the pause and of `gpu_shutdown`; if the game thread is stuck behind the GPU the updater's 8 s deadline ends the process through `crash_recovery_exit` (EXIT hooks, then the chainload).

### GPU hang survival

- **Reset in the game (`plat/gpu.c`, `libs/ctr-devkit/gpureset/`).** A fence wait (`gpu_fence_wait`) or a wait for the render thread (`wait_idle`, after 2.5 s) that times out, after `gpudump` wrote its dump, calls `gpu_reset_try`: 100 ms check that nothing moves, then `gpureset_core` (stop libctru's GX queue, `GSPGPU_ResetGpuCore`, one synthetic `gxCmdQueueInterrupt(P3D)` that ends the queue the dead GPU never finishes) and one `PLOG_W` `gpu: GPU hang (...): reset #N done`. The render thread then runs `gpu_reset_apply`: citro3d's own APT hook with `APTHOOK_ONRESTORE` marks the whole context dirty (program, shader code, buffers, targets, textures, state), and the record in hand is replayed. `C3D_Fini`/`C3D_Init` are not used: Fini destroys all render targets. At most 3 resets within 10 s; the next hang gives up for good (`no more resets`), the waits go on and the watchdog's crash path (recovery) takes over.
- **Start-up check.** `plat_gpu_init` calls `gpureset_startup` after `gfxInitDefault`, before `C3D_Init`: a minimal command list, P3D interrupt with a 500 ms limit. Log `gpu: start-up check: the GPU answered in N us`; on a hang left by an earlier process `... resetting it`, then `start-up reset (rc ...) worked` or `did not bring the GPU back`.
- **Azahar tests.** `gpuhangtest=N gpuhangrecover=1` makes the render thread stop before `C3D_FrameBegin` of frame N until a reset is requested (`gpuhangtimes=K`: K records in a row, K above 3 shows the give-up). Azahar has no `ResetGpuCore` (the call is logged as unimplemented and returns 0), and its GPU never really hangs, so the console-only parts are listed in the report: whether `ResetGpuCore` plus the synthetic interrupt frees a real PICA hang, and whether the start-up probe sees a hang left by the earlier process.
- **Crash path order** (`libs/ctr-devkit/crash/crash.c`): report lines (written without a per-line `fsync`: a long report took over 5 s on the card, which is the likeliest cause of `the crash handler did not finish in time`), one sync, SCREEN hooks, recovery service, then the screen on a helper thread waited for 2.5 s. The deadline line now names the stage. A guard thread (`crash_guard_arm`) ends the process with `svcExitProcess` if a checkpoint (crash report 15 s, exit 8 s, relaunch 15 s) is not reached.

### Fault matrix: waits in the crash, recovery, relaunch, exit, pause and update paths

| Where | Wait | Bound before | Now |
|---|---|---|---|
| crash report lines | `fsync` per line to `crash.txt` and `latest.log` (SD) | none, 5 s deadline missed | one `fsync` at the checkpoints; 5 s deadline names the stage |
| crash screen | `gfxFlushBuffers`, `gfxSwapBuffers` (GSP requests) | inside the 5 s deadline | helper thread, 2.5 s, then skipped |
| recovery start | after the screen | behind the screen draw | before the screen |
| crash deadline exit | `crash_exit_process` hooks (log close, `s_wd_hold` up to 1 s, `aptExit`) | none | guard thread ends the process 2.5 s later (8 s after any exit start) |
| crash report as a whole | all of the above | 5 s only before the screen | guard 15 s |
| watchdog deadline line | `emit_line` (SD) | none | debugger line first, then guard |
| GPU fence wait | `LightEvent_WaitTimeout` loop | none (logged every 2 s) | reset, give up after 3 in 10 s, then watchdog |
| `wait_idle` (render thread) | `LightEvent_WaitTimeout` loop | none (one log) | reset after 2.5 s (not while suspended or parked) |
| `gpu_shutdown` | `C3D_Fini` queue wait | 3 s then abort | unchanged |
| pause screen grey | `gspWaitForVBlank` x2 | none | 40 ms sleep |
| `plat_thread_join` | `threadJoin(U64_MAX)` | none | 10 s then the thread is left |
| updater pause (`plat_devupdate_frame`) | `LightEvent_Wait(&s_resume)` | none | 240 s, then the game goes on |
| updater `on_begin` | wait for a frame boundary | 2 s | unchanged |
| updater `on_ready` | wait for a save | 10 s | unchanged |
| relaunch | server thread deadline 8 s (library) | needs the server thread | plus guard 15 s from `on_relaunch` |
| recovery relaunch/exit | `crash_recovery_exit` then `aptExit` | 4.5 s watchdog | plus guard 8 s |
| GSP transfers in citro3d (`C3D_SyncDisplayTransfer`, `gspWaitForPPF`, shots) | no limit in libctru | none | not bounded; a hang there is a hung GPU: the watchdog and the crash path end it |

## Debug mode

One master setting for every debug and background facility (owner rule 2026-11-28: the unattended test and update functions are part of Debug mode; with Debug mode off none of them runs in the background or holds memory). **Retail mode is Debug mode off**: the same thing under its old name. Two levels:

1. **Runtime (every build).** Decided at boot (`plat/switches.c`), first match wins:
   - switch `debug=0` / `debug=1` (a bare `debug` is 1); the old switch `retail=1` / `retail=0` is an alias (a bare `retail` is `retail=1`, Debug mode off);
   - else the stored setting: the player **Options** menu (SELECT), page **Debug**, row **Debug mode**: `auto` (default: on in a development build, the `-dev` version test, off in a tagged release), `on`, `off`; `options.txt` key `debugmode` (0 auto, 1 on, 2 off). The developer Select menu (ZL+SELECT), Debug tab, row "Debug mode" toggles the same setting (stores on or off). The old key `retail=1` (earlier Select-menu "Retail mode") still reads as off under `auto`; the next change of the setting clears it.
   - The Options menu is game UI, not a debug facility: its Debug mode row stays reachable with Debug mode off, so Debug mode can always be turned back on. The developer Select menu opens only while Debug mode is on (it replaces the old `devmenu` switch).
   - **Turning it off in a menu:** at once: logging stops (the `options: saving` line is the last one), every later switch lookup is filtered, the HUD drops to fps, the memory log stops, the Select menu cannot be opened again. At the next launch: the threads and buffers that already exist (log writer and queue, update server, supervisor heartbeat, watchdog, guard thread) and a stats switch's counters (callers cache their switch value at first use). The rows show `(after relaunch)` (Select menu) or `relaunch` (Options) until then; the Select menu's General tab "Relaunch" does it.
   - **Turning it on in a menu:** at once when this launch booted with Debug mode on; else at the next launch (no log file, queue or writer exists yet). A `debug=`/`retail=` switch overrides the setting: the rows then say `(switch)`.
2. **Build `TTYD_RETAIL`** (`tools/port3ds/build.sh --retail`, CMake `-DTTYD_RETAIL=ON`, default OFF; output `build/3ds/game-retail/`, ELF archived as `<build>_retail.elf`): the compiled-out variant of Debug mode off. Debug mode is always off (the rows say `(retail build)` / `build`; the `debug`/`retail` switches have no effect), and the port's logging and timers are compiled out: `PLOG_*` become nothing (arguments type-checked, never evaluated), `plat_vlog` (OSReport, `tst_log`) returns at once, `gx_perf_on`, `gx_ph_on`, `s_tf_on` and the PMU hooks are constants 0 (the `gxstats`, `gxphase`, `texframe`, `pmu` code is gone: `.text` 51 KB smaller; the GX setters stay inlined: `GXSetVtxDesc` 4544 to 4496 bytes, `GXSetChanCtrl` 7572 to 7488). Only `ttyd_port_game` and `ttyd_port_plat` get the define: `src/` and the GameCube matching build are unchanged.

What Debug mode off turns off, and what stays (Debug mode on is the development behaviour: everything below runs as before, the update server and supervisor heartbeat included, which the unattended console sessions need: docs/PORT_3DS_CONSOLE_RUNBOOK.md, "One-time setup"):

| Off | How |
|---|---|
| Every debug switch (`gxstats`, `gxthreadstats`, `texstats`, `texcensus`, `sdstats`, `pmu`, `gxphase`, verify modes `gxcache=2`/`gxbatch=2`/..., `gxdump`, `gpudump`, `gpudrawcut`, `gpuhangtest`, `gwdump`, `determ`, `padscript`, `padrec`, `shots`, `crashtest`, `heartbeat`, `framemark`, `bench`, `bgreport`, `gpuprobe`, `calib`, `livelog`, `devupdate`, `devupdateport`, `devupdatetoken`, warps, tuning switches, ...) | `plat_switch_has/value/int` (`plat/switches.c`) read every switch as absent, so the caller's default applies. One rule in one place, no log line. Exceptions: `debug`, `retail`, `retailkeep`, and the names in `retailkeep=a,b,c` (`x*` is a prefix): the explicit escape for tests that measure Debug mode off |
| Log: `latest.log`, the 264 KB line queue, the writer thread (core 1), the live log socket (1 MB soc buffer), the bottom-screen log lines | `plat_log_init`/`plat_log_start_writer` (`plat/log.c`): `latest.log` is moved to `previous.log` and no new one is opened; `plat_vlog` returns at its first compare. `retailkeep=log` keeps the log (for identity checks; not in a `TTYD_RETAIL` build) |
| Update server (thread on core 1, 512 KB soc buffer, 500 ms poll) | `plat_devupdate_enabled` (`plat/devupdate.c`): off, whatever the `devupdate` switch, the "Update server" option or a devupdate relaunch say. Only `retailkeep=devupdate*` keeps it (console measurements of Debug mode off) |
| Supervisor heartbeat (thread, 1 Hz IPC) and the boot-time ensure | `supervisor_wanted` (`plat/boot.c`): only with the update server on |
| Watchdog thread (core 1, 1 s) and guard thread (core 1, 250 ms) | `plat_crash_init` (`plat/crash.c`) does not call `crash_start`. Choice (owner rule "nothing in the background"): the fault path still catches every crash (below); lost are the hang detection (a game thread stuck for `wdog` seconds ends in a report instead of a frozen picture) and the time limits on a crash report and on the crash exit's chainload |
| Memory log every 1800 frames (`mallinfo`, a heap walk of about 0.45 ms on the game thread) | `vi.c` |
| HUD "full": `mallinfo` and `linearSpaceFree` every 500 ms on the game thread, the VRAM probe, the timing rows | shown as "fps" |
| The developer Select menu | `dev_menu_enabled` (`plat/menu.c`) |

| Stays | Why |
|---|---|
| Crash handler: the exception handler on every thread, `plat_fatal`, `svcBreak` wrap, `crash.txt`, the crash screen (waits for START, 300 s), stack fill at thread register (once per thread) | crash safety at no cost until a fault: a player's crash still ends in a report and a clean exit |
| GPU fence phase markers (`s_rphase`, `s_rseq`, `s_gmark`: one store each), the hang record note per record, the fence timeout and the GPU reset recovery | crash and hang safety (`gpu_reset_try` reads them); a store each |
| Always-on frame counters (record words, draws, the HUD's fps) | a few adds per call; they feed the fences and the fps HUD |
| The Options menu, its Debug mode row | the way back |

**Threads and memory**: switch `bgreport=N` (with Debug mode off: `retailkeep=bgreport`) writes one line at game frame N in every mode, `bgreport: debug D threads T created C heap in use H KiB arena A KiB linear free L KiB process P KiB` (`threads`: the kernel's thread list of the process; `created`: threadCreate calls since boot; heap: `mallinfo`; process: `svcGetProcessInfo` type 0).

**Measuring** with the log off: `bench=F,T` (every build; with Debug mode off only through `retailkeep=...,bench`) logs one line at frame T, `bench F-T: frame <us> busy <us> render <us> frames N vblanks V`, the mean wall time per game frame, the game thread's time outside the retrace wait, the render thread's last record time, over frames F+1..T; with the log off it is appended to `latest.log` by the SD worker. Run it with `--stall 0` (no heartbeat lines in retail mode) and keep the scene switches:

```sh
tools/port3ds/run_azahar.py --build build/3ds/game-retail/ttyd.cia --allow-hw-faults --stall 0 --long 220 \
    --switches "map=gor_01 story=30 retailkeep=map,story,party,battle,btlauto,fastboot,gx*,tex*,bench bench=721,841" \
    --until "bench 721-841:"
```

The shot line (`shot ...: this record`) also goes through `plat_log_always`, so `determ_ab.py` works in retail mode with `retailkeep=...,determ,shot*` and `--stall 0`; `--build-b` compares two builds.

**Results** (2026-11-27, release builds, Azahar, frames 722-841 by `bench=721,841`, best of 2 by frame time, ms per game frame: frame / game busy / render; "vb" vblanks over the 120 frames). base = `retail=0`; retail=1 = the same CIA; rbuild = the `TTYD_RETAIL` CIA. C3 = `gxdirty=1 gxdirect=1 gximmdirect=1 texfast=1 texasync=1 gxthread=2 gxpipeline=1 gxsdl=1 gxrecfuse=1 gxreclgroup=1`.

| Scene | Cfg | base | retail=1 | rbuild |
|---|---|---|---|---|
| gor_01 | C0 | 50.45 / 45.30 / 20.50, vb 362 | 50.45 / 45.30 / 20.50, vb 362 | 50.45 / 44.95 / 20.79, vb 362 |
| gor_01 | C3 | 33.45 / 23.00 / 16.93, vb 240 | 33.42 / 22.89 / 16.95, vb 240 | 33.44 / 23.01 / 16.84, vb 240 |
| pik_00 | C0 | 66.88 / 55.15 / 27.64, vb 480 | 66.87 / 54.98 / 27.71, vb 480 | 66.88 / 54.50 / 28.12, vb 480 |
| pik_00 | C3 | 33.44 / 28.74 / 11.57, vb 240 | 33.44 / 28.66 / 11.62, vb 240 | 33.44 / 28.70 / 11.56, vb 240 |
| usu_00 | C0 | 50.32 / 39.39 / 23.52, vb 361 | 50.19 / 39.54 / 23.30, vb 360 | 50.19 / 39.13 / 23.66, vb 360 |
| usu_00 | C3 | 33.05 / 19.47 / 18.67, vb 237 | 32.77 / 19.30 / 18.60, vb 236 | 32.64 / 19.30 / 18.85, vb 235 |
| battle | C0 | 37.12 / 27.96 / 15.68, vb 267 | 37.41 / 27.64 / 16.09, vb 269 | 37.12 / 27.67 / 15.92, vb 267 |
| battle | C3 | 28.95 / 21.07 / 11.65, vb 207 | 28.37 / 21.04 / 10.04, vb 203 | 28.24 / 21.20 / 10.50, vb 203 |

The frames are whole vblanks (2, 3 or 4) in every cell, so frame time does not move; game busy moves by 0.0 to 0.65 ms, within the run-to-run spread (battle C3 base: 28.95 and 30.33 ms frame in its two runs). The debug paths cost no measurable game-thread time when off: what retail mode buys is the memory (log queue 264 KB, soc buffers 512 KB to 1.5 MB), the core-1/core-0 debug threads, and the 0.45 ms heap walks every 500 ms (HUD full) and 30 s (memory log), which a 120-frame mean hides. Console numbers are still to be taken.

**Identity**: `determ_ab.py` shots 780-785, gor_01 and battle: `retail=0` against `retail=1 retailkeep=...,determ,shot*` 12 of 12 byte-identical; the base CIA (`retail=0`) against the `TTYD_RETAIL` CIA (`--build-b`, `--stall 0`) 12 of 12 byte-identical. `gwdump=30` under `determ` to frame 900 (gor_01), `retail=0` against `retail=1 retailkeep=log,...,gwdump*`: `gw_diff.py --logs A B --cross` 30 of 30 records equal (31 fields). Without `--cross` only the raw `gw` hash differs, from f=30: it hashes the struct with its pointers, and retail mode does not allocate the log queue and the update server's buffers, so the heap layout moves (two `retail=0` runs give equal `gw`).

### Audit of the debug paths (2026-11-27)

Cost when off is the check in the hot path; "on" is the cost with the switch given. Hot = per draw, per GX call or per vertex; frame = once per game frame.

| Feature | Where | Off | On | Verdict, fix |
|---|---|---|---|---|
| `PLOG_*` / `plat_log` / OSReport / `tst_log` | `plat/log.c` `plat_vlog` | none in hot loops at steady state (gor_01 after the warp: only `hb` and stats lines); disabled level: one call and one compare | vsnprintf into a lock-free slot (CAS), no lock, no SD call on the caller's thread | sane. Retail: first compare returns; `TTYD_RETAIL`: compiled out |
| Log writer thread | `plat/log.c`, core 1, prio 0x3F | wakes every 250 ms, fsync once a second only when lines came | drains the queue, writes, renders the console (libctru console, a framebuffer scroll per line) under the console lock | sane (game/render threads only `trylock` the console). Retail: not started, queue not allocated |
| Before the writer / after a crash: direct writes | `direct_write` | boot only | `write`+`fsync` per line on the caller | sane for boot; never in the frame loop |
| Live log socket | `plat/log.c` | only `livelog` or netload: 1 MB soc buffer | `send` from the writer | sane. Retail: off |
| Switch lookups | `plat/switches.c` | every caller caches its value in a static at first use (checked: all 190 call sites; `plat_switch_int` scans the 4 KB text with `strstr` per call, so a per-frame call would cost) | | sane. Retail adds one load to the lookup itself (not to callers) |
| `plat_is_dev_build` | `plat/boot.c` | `strstr` on the version per call, twice per frame | | fixed: cached |
| `plat_memory_log` | `vi.c`, every 1800 frames, dev builds | `mallinfo` heap walk, 0.45 ms on the game thread | | kept in dev builds; off in retail |
| HUD full (default) | `plat/menu.c` `plat_hud_frame` | every 500 ms on the game thread: `mallinfo` (heap walk), `linearSpaceFree`, 5 `snprintf` with floats, console text | | not sane for retail: retail shows fps only. (Dev builds unchanged: the owner's HUD) |
| `gxstats` timers (`gx_perf_on`) | `gx_*.c`, about 30 hooks | one global load and branch | `plat_ticks` pairs per draw/list/state build | sane. `TTYD_RETAIL`: constant 0 |
| `gxphase` (`gx_ph_on`) | `gx_internal.h` | `__builtin_expect` branch, cold call | per-call phase stack, ticks 1 in N | sane. `TTYD_RETAIL`: constant 0 |
| `texframe` (`s_tf_on`) | `gx_tex.c` | branch per lookup/hash | ticks per hash and upload | sane. `TTYD_RETAIL`: constant 0 |
| `gxthreadstats`, `vramstats`, `jobstats`, `stereostats`, `sdstats`, `texstats`, `texcensus`, `ndspstats`, `yieldstats`, `cardstats`, `loadprof` | various | the counters are a few adds per call or per frame; the report is gated on `s_*_every` | one log block per N frames | sane |
| Verify modes `gxcache=2`, `gxbatch=2`, `gxrecfuse=2`, `gxone=2` (dirty-class verify), `gxdirect=2`, `gxonehop=2`, `gxvsh_check`, `texverify`, `jobcheck`, `gxbbox_verify` | gx, `plat/gpu.c` | an int compare with 2 at the decision points | full second decode/build and compare | sane |
| `gpudrawcut`/`gpudrawskip` filter | `plat/gpu.c` render loop, per draw | a call to `plat_gpudump_draw_filter` per draw (inlined by LTO only) | | fixed: inline test of `plat_gpudump_filter_on`, the call only with a filter set (`render_record` 136 bytes smaller) |
| `gpudump` record note | `plat/gpudump.c`, per record | `GPUCMD_GetBuffer` and a 40-byte copy and the lists `GX_ProcessCommandList` was given (up to 64 pointer and size pairs, about 540 bytes) | files for one frame | kept: the hang dump needs the last list |
| Fence phase markers `s_rphase`, `s_rseq`, `s_gmark` | `plat/gpu.c` | one volatile store each | | kept (hang diagnosis, GPU reset) |
| `gpuhangtest`, `gpuhangrecover` | `plat/gpu.c` | one compare per record | | sane |
| PMU spans | `plat/pmu.c`, per translator batch and per present | a call and an atomic load | counter reads | sane. `TTYD_RETAIL`: inline no-ops |
| Translator busy ticks | `gx_rec.c` `translator_main` | one tick pair per consumed batch (gxthread=1..3) | | sane (per batch, not per call); feeds `gxthreadstats` |
| Crash handler | `libs/ctr-devkit/crash` | guard thread 4 Hz and watchdog 1 Hz on core 1, a counter add per frame, stack fill once per thread | | kept in retail (crash safety) |
| Devupdate server | `libs/ctr-devkit/devupdate` | dev builds: thread on core 1, 500 ms poll, 512 KB soc buffer; a flag test per frame | | sane for dev; off in retail |
| Supervisor heartbeat | `libs/ctr-devkit/supervisor/client.c` | dev builds: a thread on core 0 (prio 0x3F), IPC once a second; two stores per frame | | sane for dev; off in retail |
| `gwdump`, `determ`, `syslog`, `btlauto`, `npctrace`, `evtdump`, `memmap` | `port3ds/game/test_*.c`, `debug_dump.c` | each a cached flag per frame | log lines per N frames | sane |
| `padscript`, `padrec`, `padfile`, `fastboot` | `plat/input.c`, `vi.c` | a flag per frame | | sane |
| `shots`, `gxdumpcopy`, `shotbottom` | `plat/gpu.c`, `plat/menu.c` | a compare per frame | EFB read-back and an SD write per shot | sane |
| `assert` | port code | none (`NDEBUG`; the port uses no `assert`) | | sane |

## Running on the New 3DS

Setup on the console (once):

- Luma3DS with the Homebrew Launcher.
- The disc image at `sdmc:/3ds/ttyd/game.iso` (1.4 GB: an SD card reader is much faster than ftpd).
- For sound, `sdmc:/3ds/dspfirm.cdc` from the DSP1 homebrew. Without it the game runs silently and says so in the log.

```sh
export N3DS_IP=192.168.1.50      # the console's address (System Settings or the Homebrew Launcher's Y screen)
# Homebrew Launcher: press Y to wait for 3dslink, then:
tools/port3ds/run_hw.py --switches "wdog=30" --until "warp:|title" --timeout 300
tools/port3ds/run_hw.py --switches "map=gor_01 wdog=30" --until "warp: gor_01" --timeout 300
```

`run_hw.py` sends the `.3dsx` with 3dslink, passing the switches as arguments, and then connects to the game's live log on TCP port 17492. A netloaded game opens that port by itself. It prints and saves every line to `build/hw-last/log.txt` and stops like the Azahar runner. The game also writes `sdmc:/3ds/ttyd/latest.log` and keeps the previous run as `previous.log`, so the report of a crash that cut the connection can be fetched with ftpd.
Without FTP: `devupdate.py log [--prev] [-o FILE]` reads the same `latest.log` / `previous.log` over devupdate (`files_ro_dir`, read-only, needs the devupdate server).

A 3dsx gets the memory of the title the Homebrew Launcher runs in, and it does not get the QTM mapping. If the game reports at boot that the heap or linear heap is too small, install the CIA instead (copy `build/3ds/game/ttyd.cia` to the SD card and install it with FBI) and start it from the HOME Menu. A CIA's switches come from `sdmc:/3ds/ttyd/debug3ds.txt`. Its live log needs the `livelog` switch.
Put `livelog` in `sdmc:/3ds/ttyd/debug3ds.txt`, start the CIA, then run `run_hw.py --no-send --until ...` to attach (`run_hw.py` adds `livelog` itself when it sends a 3dsx).
`--connect-timeout N` (default 60) is how long it retries the connection.

Installing the CIA without an SD card reader: open FBI > Remote Install > Receive URLs over the network, then run `N3DS_IP=<ip> tools/port3ds/fbi_install.py` (`--cia`, `--port 8080`).
It serves a copy of the CIA over HTTP from this PC's address toward the console and sends FBI the URL on TCP 5000.
It ends when FBI closes the connection (a reset counts) and prints whether the file was fully requested.

The probe (`build/3ds/probe/ttyd_probe.3dsx`) shows its results on the top screen and writes `sdmc:/3ds/ttyd/probe.txt`.

### Profiling (PC sampling)

```sh
tools/port3ds/pc_sample.py --elf build/3ds/game/ttyd.elf --duration 60 --interval 200 --threads game=1,render=8
```

`pc_sample.py` attaches to a running process through a GDB stub, repeatedly interrupts it, reads the PC and LR of every thread, continues, and prints a flat profile per thread (self functions with their top 3 callers from LR, an inclusive list, busy shares) and an overall top 30. `--json FILE` writes the same data. The tool takes the ELF and the process as arguments and knows nothing about the game. With no `--pid` it talks to Azahar's stub (port 24689).

- **Azahar.** Start the game with `run_azahar.py --gdb` (the guest waits for a debugger), connect once, continue, and detach after the game reaches the scene (`hang_probe.py` shows the connect-and-continue steps); then run `pc_sample.py`. Azahar's stub costs about 150 ms per stop, so the rate is about 6 Hz at `--interval 20` and the game barely advances between stops: with a 20 ms interval the game thread showed the same PC in every sample. Use `--interval 200` or more there. Results are a relative guide only, because Azahar's timing is not the console's.
- **Safety.** The target is detached and continued on exit, Ctrl-C and errors (verified in Azahar: the game's log kept growing after detach and after Ctrl-C).
- **Samples slower than 200 ms** print a warning and double the interval (up to 1 s).

## Profiling on hardware

1. Luma3DS: open the Rosalina menu (L+Down+Select), choose Debugger options, and enable the debugger. It listens on TCP ports 4000 and up (one per attached process). Enabling it freezes the console until a client connects, so do it, start the CIA from the HOME Menu, then open the Rosalina menu again, Process list, and note the game's process ID (PID). Luma's GDB server is only up while the debugger is enabled and a client has not attached yet.
2. Make sure the CIA's ELF is the one that was built into the installed CIA (`build/elfs/<build>.elf`, or `build/3ds/game/ttyd.elf`).
3. Run, from this PC (the console must be reachable):

```sh
N3DS_IP=192.168.1.223 tools/port3ds/pc_sample.py --pid <PID> --port 4000 \
    --elf build/3ds/game/ttyd.elf --duration 30 --interval 20 \
    --threads game=<tid>,render=<tid> --json build/pc_sample.json
```

   Thread ids are printed in the output's first table; run once without `--threads` to see them.
4. `--title <hex title id>` instead of `--pid` asks Rosalina for its process list over the protocol (`qXfer:osdata`). That is written from the GDB specification, not checked against Rosalina; if it fails, use `--pid`.

Not verified (written from Luma3DS's documentation and the GDB protocol, tested only against Azahar): attaching with `vAttach;<pid>`, the 20 ms rate Rosalina can sustain, and whether `D` resumes the process (the tool also sends `c`, and Rosalina detaches when the socket closes). Expect the achieved rate to be printed on the first line of the output; if samples are slower than 200 ms the tool backs off by itself.

## ctr-devkit: crash and devupdate

The crash handler and the updater are the libctru-only libraries in `libs/ctr-devkit/` (MIT, see its README). `port3ds/plat/crash.c` and `port3ds/plat/devupdate.c` are TTYD's glue. Reports now start with the format version (`[CRASH] v1 ...`); `crash_report.py` reads both forms.

```sh
tools/port3ds/build.sh libs/ctr-devkit          # examples: build/3ds/ctr-devkit/examples/{crash,devupdate}/
D=libs/ctr-devkit/devupdate/devupdate.py
$D --ip $N3DS_IP push build/3ds/game/ttyd.cia --switches "map=gor_01 wdog=30" --wait 120   # needs devupdate on
$D --ip $N3DS_IP restart map=hei_13 wdog=5
$D --ip $N3DS_IP report --out build/devupdate-last/report.txt   # after a crash (recovery mode)
$D --ip $N3DS_IP bootstrap --cia build/3ds/game/ttyd.cia --switches devupdate   # first install, no FBI
```

- **Updater screen.** When a push, restart or queue relaunch begins (`on_begin`), the updater takes the whole bottom screen: it is cleared, and the log, the HUD and a menu only fill their buffers until it ends. Layout (40x30): title, `build <running>`, `new <incoming>`, `PC <address>` and the request; the request's main stages (`ok`/`>>`/`!!` and their times: `Receive CIA`, `Install CIA`, `Restart game` or `Start title`; with `--stage` `Receive CIA to SD`, `Install CIA from SD`); the running step with a `- \ | /` spinner (one step per chunk, at most ~8 per second), `1.23 / 4.68 MB`, KiB/s and a progress bar; on a failure `FAILED at <stage> (error N)`, the reason and `rc XXXXXXXX at <bytes>`; then the steps that really ran, oldest first, with a note and their time (`connection`, `pause game`, `mute audio, hold watchdog`, `core 1 limit`, `AM: start CIA install`, `receive CIA -> AM`, `verify CRC`, `AM: finish install + commit`, `wait for the save write` only if a save was being written, `restart game (app relaunch)`; staged: `SD: create staging file`, `receive CIA -> SD`, `verify CRC (received)`, `SD: flush + rename`, `SD: read back + verify CRC`, `AM: write CIA from SD`, `SD: remove staged copy`); the last row is the dev server's address. "Restart game" is an app relaunch (APT chainload of this title), never a console reboot. A refused or aborted update shows the error for 3 s and then repaints the exact earlier screen (`on_resume`). The model and the text are the library's (`devupdate_progress`, `devupdate_format`); the drawing is `plat_updater_lines` in `plat/menu.c`, written by the CPU with `ctrdk/fbtext.h` (no stdio, no GSP, so neither a crashed thread nor a hung GPU can stop it). After a crash the same view replaces the crash screen's bottom half as soon as the PC sends a request in recovery mode. `shotbottom=N` also counts the updater's redraws, so `shotbottom=4` with a push into an Azahar session (`devupdate.py azahar-session start`, then `push ... --no-relaunch [--bad-crc]`) gives shots of every phase. The top screen is greyed only when the game thread is parked at a frame boundary (the GPU is idle then); if it did not get there in 2 s the log says `pause: the game thread is not at a frame boundary, the top screen is not greyed`. The pause takes no GPU sync, so a hung GPU cannot stop an update.
- **Incoming build text.** `devupdate.py push` sends a version text in the protocol header (flag bit 2, a length byte and the text at the start of the argument area). Default: the first line of `<cia name>.version` next to the CIA (`build.sh` writes `build/3ds/game/ttyd.version`); `--version-text TEXT` overrides; none shows `?`. The same line is logged (`devupdate: build #463 57c52944 -> #470 deadbeef`). A relaunch appends `ctrdk_from=<running build>` to the next launch's switches; that launch logs `updated from #455 19cb5688`.
- **Debug pause (Options menu, Select menu, updater).** All three call `plat_pause_begin/end` (`plat/pause_screen.c`): the game thread is frozen, the watchdog is held (a long pause never fires it, and the pause is left out of the frame times: no `slow frame` or `frame gap` lines), the sound is muted and the top screen greyed. The Select menu is a loop in the frame hook like Options, so it pauses the game too. `plat/pause_screen.c` greys the last frame of the top screen on the CPU (both eyes when 3D is on) and swaps it in; the game's next frame replaces it. `plat/audio.c` applies a gain to the mix that ramps to 0 over one buffer, so `wavdump` shows silence and the `audio: peak` line (with `audiostats=1`) reads 0. `shotbottom=N` also saves the frozen top screen as `shots/pNNNNN.ppm`.

- **Switches.** `restart` and `push` switches reach the relaunched game as APT deliver arguments, which `plat_switches_load` puts first. They hold for that one launch; a start from the HOME Menu gets only `debug3ds.txt`. In a development build the server is on for a HOME Menu start too (unless `nodevupdate`); in a release build it needs the `devupdate` switch. A devupdate relaunch keeps the server on.
- **GPU probe mode.** `restart "gpuprobe ..."` (development builds only) runs the PICA rules probe instead of the game and keeps the server up; see `docs/archive/PORT_3DS_GPU_RULES.md`.
- **PICA cost probe.** `restart "gpuprobe=cost livelog"` (development builds only; `docs/PORT_3DS_60FPS_PATH.md` item 0.4) runs in the same mode as the probe above (the game does not start; the devupdate server stays up; START or a relaunch leaves) but measures cost, with citro3d and the game's vertex shader (`port3ds/shaders/gx.v.pica`). Code: `plat/gpuprobe_mode.c`, `cost_run`. A case is a frame time (`C3D_GetDrawingTime`, read after the next, empty frame has begun) of N full-target quads against a shorter frame; the least of 3 repeats. Cases `cost_<size>_<colour>_<depth>_<mode>`: size `480x800`, `efb512x608` (the port's EFB: 512 x 608) and `240x400`; colour `rgba8`, `rgb565`; depth `d24s8`, `d24`, `d16`, `none`; mode `flat`, `blend` (src alpha), `depth` (LEQUAL test + write; skipped with no depth buffer), `texvram` and `texlin` (a 512x512 RGBA8 texture in VRAM or in linear memory, linear filter). ns per pixel = (10 quads - 2 quads) / 8 / (width x height). Cases `costvtx_unlit` and `costvtx_lit`: 30,000 vertices of zero-area triangles through the shader path (`vsh` on, `lit` off or on with one light), ns per vertex = (30,000 vertices - an empty frame) / 30,000, on a 240x400 RGBA8 target. All quad passes without a texture run first, so no texture unit stays bound in them. Allocations (targets, 2 textures, the vertex buffers) are freed after each use; a VRAM or memory failure gives a `SKIP` row and a log line. Each frame wait stops after `probetimeout=ms` (default 3000): the row says `HANG`, the probe stops and frees nothing. `probe=ids` selects cases (ids, the groups `cost` and `costvtx`, or `prefix*`, comma list; e.g. `probe=cost_efb*,costvtx`). Output: `sdmc:/3ds/ttyd/gpuprobe_cost.txt` (header lines start with `#`; columns case, group, result `OK`/`SKIP`/`HANG`/`ERR`, ns, unit `px`/`vtx`, lo_ms, hi_ms, note), fetched with `devupdate.py files get @/gpuprobe_cost.txt`; the log has one `gpuprobe cost:` line per target and `GPUPROBE COST DONE: <n> measured, <n> skipped`. Azahar: the probe runs and writes the file (116 measured, 6 skipped), but every frame reads the same constant time (0.0841 ms), so all ns values are 0 and the note says `(no difference)`; only the console gives numbers. Console run (owner-gated): `tools/port3ds/console_session/picacost.json` (`session.py run --manifest tools/port3ds/console_session/picacost.json`; install the dev CIA, run, fetch). New groups (2026-12-02, docs/archive/PORT_3DS_GPUCOST.md section 6): `texfill` (ns per pixel by texture format, placement vram / lin / qtm and filter), `texchg` (ns per draw of a texture change), `state` (TEV, uniform and fixed-function state per draw), `lists` (cost of an extra command list); `probe=texfill,texchg,state,lists`. The `texvram` / `texlin` rows were missing in build #964 because the CPU wrote the VRAM texture (read-only mapping: data abort at 1F000000); fixed in e6eea14a. Not checked on the console yet: whether `C3D_GetDrawingTime` is the drawing time of the frame measured (the numbers must be sane: flat RGBA8 480x800 well under 1 ns per pixel, `texvram` and `texlin` ordered by cost).
- **Saves.** Before a relaunch the game only waits for a card write in progress. It never touches the files in `sdmc:/3ds/ttyd/`.
- **Azahar.** The same commands work with `--ip 127.0.0.1` against one long-lived headless instance:

```sh
$D azahar-session start --profile build/azahar-profile --boot build/3ds/game/ttyd.cia   # takes an Azahar slot
tools/port3ds/devupdate_azahar.py [--app ttyd|ttyd-crash]   # the scripted check, one instance per run
```

Azahar runs:
- the protocol and the CRC refusal;
- the AM install, also over the running game, which keeps running;
- the pause at a frame boundary and the resume;
- recovery mode after `crashtest=fatal`;
- `files` and `queue`, and (with `azahar-session start --supervise`, which emulates the relaunch) restarts and whole queues.

It cannot do an APT application jump: the Flatpak Azahar aborts, or never starts the new title, on any relaunch (`restart`, a push with relaunch, the bootstrap's jump); `--supervise` stands in for it by starting the title again. In Azahar a cancelled push over an installed title also removes that install, because its AM writes into the title's folder. Whether APT really keeps the deliver arguments across a relaunch, and the old install surviving a refused push, are therefore checked on the console only.

### Console walk (`hw_walk.py`): milestones only

A walk runs a list of test runs on the console unattended: no live scripting, everything is uploaded first. **It is for milestone checks, not routine ones**: it ties up the console for tens of minutes, so routine checks (a map, a fix) stay in Azahar (`run_azahar.py`, `map_sweep.py`). `hw_walk.py` therefore takes only an explicit list (`--maps`, `--list` or `--manifest`; there is no "every map"), prints the entry count and an estimated time before it does anything, wants `--yes` for more than 12 entries, and pauses 10 s before starting.

```sh
export N3DS_IP=192.168.1.50                      # the title runs with the devupdate switch (debug3ds.txt)
tools/port3ds/hw_walk.py --name m5 --maps gor_01,hei_00,gon_02 --story 30 --frames 600 --shots 1 --dry-run
tools/port3ds/hw_walk.py --name m5 --maps gor_01,hei_00,gon_02 --story 30 --frames 600 --shots 1
tools/port3ds/hw_walk.py --name pads --maps gor_01 --pad gor_01=build/pads/gor01.tpad     # the entry ends with the padfile
tools/port3ds/hw_walk.py --name custom --manifest walk.json                                # any entries
```

- **Entries.** One per map: `fastboot livelog map=M story=S party=P`, ended after `--frames` game frames (from the process start, so include boot and load; about 30 fps is assumed for the estimate) or, with a `--pad MAP=FILE`, when the TPAD file ends (`[PAD] padfile end`). `--shots N` takes screenshots in the last 40 frames (`shots=1 shotfrom=... shotmax=N`) and collects `shots/`. `--timeout` is per entry, counted from the process start.
- **What happens.** The manifest goes to `build/hw-walk/<name>/manifest.json`; the pad files and the queue are uploaded with `devupdate.py` (`files`, `queue`; docs in `libs/ctr-devkit/README.md`); `queue start` relaunches the game for each entry; the script follows the live log (`live.log`, reconnecting across the relaunches) and polls `queue status`; at the end it pulls `results.txt` and the collected files.
- **Results.** `build/hw-walk/<name>/results.json` (per entry: result, frames, ms, detail, files), `shots/` as PNG (Pillow) or PPM, `live.log`, and a table on the terminal. Results: `pass` (the `until` pattern matched) and `frames` count as passing; `timeout` and `crash` (recorded by recovery mode, with the report in `out/.../crash.txt`) do not. Exit status 1 if any entry did not pass.
- **Manifest** (JSON, `devupdate.py --help`): `{"defaults": {...}, "entries": [{"name", "switches", "padfile", "until", "frames", "timeout_s", "collect"}]}`. `until` is matched against the game's own log lines by a small matcher (no groups or counts). A crash test entry: `{"name": "crash", "switches": "fastboot map=gor_01 crashtest=fatal crashframe=300", "timeout_s": 300}`.
- **On the SD card** (`sdmc:/3ds/ttyd/queue/`): `queue.txt`, `state.txt`, `results.txt`, the uploaded pad files and `out/r<run>_<N>_<name>/`. The log lines are `[QUEUE] entry N <name> start|done result ...` and `[QUEUE] done`. SD writes of the queue go through `plat/sdio.c` (core 1) like all others.
- **Azahar.** Azahar has no APT relaunch, so `devupdate.py azahar-session start --supervise` emulates it (see the README): `devupdate.py azahar-session start --profile build/azahar-profile --boot build/3ds/game/ttyd.cia --supervise`, then `hw_walk.py --ip 127.0.0.1 ...`, then `azahar-session stop`. Checked 2026-11-22 with a 3-entry queue (a `gor_01` pad file, a `gon_02` battle, a deliberate `crashtest=fatal`). Not testable there: that APT keeps the deliver arguments across a self-relaunch, the relaunch time, and the Luma behaviour.

## Running the GameCube game in Dolphin

```sh
tools/port3ds/run_dolphin.py --frames 600 --deref gp:0x40 --read marioStMain:16 --addr 0x80000000:8 \
    --json build/dolphin-last/f600.json
```

- **How it runs.** Headless (`-p headless -v Null`) in an isolated user folder `build/dolphin-profile/`, with the GDB stub on port 55555, unlimited speed, and debugging enabled so the JIT honours breakpoints.
- **Frames.** `--frames N` stops at the Nth call of `marioStMain`, which runs once per game frame. Expect about 10 frames per second of wall time in this mode, because every frame stops at the breakpoint.
- **Symbols.** These come from `build/<version>/MarioSt.elf`. The decomp is byte-identical to the retail DOL, so its addresses are valid for the retail disc.
- **Reads.**
  - `--read NAME[:SIZE]` reads at a symbol.
  - `--deref NAME:SIZE` follows a pointer variable (for example `gp` to `GlobalWork`).
  - `--addr 0xADDR:SIZE` reads raw memory.
- `--dol FILE` boots a built DOL with `iso/game.iso` as the disc, for an instrumented decomp build.

## Running paper-cut

```sh
tools/port3ds/run_papercut.py --map gor_01 --frames 450 --shot 400        # screenshots in build/papercut-last/
tools/port3ds/run_papercut.py --frames 300 --print "gp->retraceCount"     # stop at frame 300 under gdb, print
tools/port3ds/run_papercut.py --ptype GlobalWork                          # layout with offsets (64-bit)
```

The runs use:

- an isolated user folder (`build/papercut-profile/`) with the intro skipped;
- paper-cut's deterministic 60 Hz clock (`TTYD_FAST`);
- an offscreen window;
- no Discord connection.

## Hardware probe

`port3ds/probe` reports what the process was granted and measures a few costs. It writes them to the top screen and `sdmc:/3ds/ttyd/probe.txt`.

Results in Azahar (2026-11-21, CIA):

| Item | Result |
|---|---|
| Model | New 3DS, with a 124 MB application region |
| QTM | mapped read/write at `0x1E800000`, size `0x3E0000` (before the change to 2 MB). The game now maps only the first 2 MB (`0x1E800000-0x1E9FFFFF`) |
| QTM physical address | `osConvertVirtToPhys` gives `0x1F000000` |
| CPU use of QTM | write and read back: ok |
| GPU copy linear → linear | ok |
| GPU copy QTM ↔ linear | fails in both directions. The GPU does not use QTM; plan section 5.7 |
| Execute permission (`exec heap page`, `exec QTM page`, added 2026-11-23) | both refused in Azahar (`svcControlMemory` 0xE0E01BEE, `svcControlProcessMemory` 0xFFFF8001), so the test function is not called. The console's answer decides whether code can run from QTM (PORT_3DS_QTM.md section 5) |
| Core 1 limit | `APT_SetAppCpuTimeLimit(80)` accepted |
| Threads | threads start on cores 0, 1 and 2, but `svcGetProcessorID` returns garbage in Azahar, so core placement cannot be checked there |
| Timings | not meaningful in Azahar; measured on hardware in plan phase 8 |

## Still to come

| Tool | Phase |
|---|---|
| `tools/port3ds/memcompare.py`: the same structures read from Dolphin, paper-cut and Azahar and compared field by field. GameCube and 3DS layouts come from the 3DS ELF's debug info (the two layouts are identical apart from byte order); paper-cut values come from its own debug info | 1 |
| `tools/port3ds/golden.py` | 4 |
| Story sweep by full input replay (checkpoints done: "Story sweep" above) | 6–7 |

### Host decode (no console, no emulator)

`tools/port3ds/test_decode.py [--disc iso/game.iso] [--papercut ../paper-cut] [--full]` builds `tools/port3ds/host_decode` (the port's own converters compiled for the PC) and checks it against paper-cut's decoders:
- swap tables applied twice give back the original;
- the disc's file table matches `gcdisc.py`;
- every disc file converts, and converting again changes nothing;
- the disc-data arrays match an independent `main.dol`/REL read;
- TPL headers and pixels, anim keyframes, map vertex counts and bounds, and MusyX all match paper-cut;
- paper-cut's `disc_sweep` accepts the same files.

It takes about 1 to 3 minutes and exits 1 on any failure. Without the disc image or paper-cut, the checks that need them are skipped. Manual use: `host_decode --disc iso/game.iso list|decode PATH|all|discdata`. Details are in [PORT_3DS_HOST_DECODE.md](archive/PORT_3DS_HOST_DECODE.md).

### Saves

- `tools/port3ds/test_gci.py selftest` needs only `gcc`, no emulator. Run it after any change to the save structs, `card.c` or `save_swap.c`. It builds the real `card.c` and `save_swap.c` for all three releases. It checks:
  - the GCI header;
  - that the data on disk is big-endian (the GameCube layout);
  - the migration of old little-endian port saves;
  - the game's own checksums;
  - paper-cut's genuine saves.
- `tools/port3ds/test_gci.py check FILE...` validates any GCI file.
- If a save struct changes, the build regenerates the swap tables, and a `_Static_assert` fails the build if the layout drifts from the probe.
- **Azahar save check:**
  1. Put a `card1.gci` in the profile's `sdmc:/3ds/ttyd/card/`.
  2. Reach file select with `wait*850` followed by repeated `a*3,wait*150`, with `shots=100` to see it.
  3. Rogueport has a save block, so saving mid-game is a cheap test.

### Systems tests

`tools/port3ds/systems_test.py` runs the systems scenarios of backlog lane B item 6 in Azahar, one `run_azahar.py` run each (headless, under the Azahar slot lock), in order, and prints each check with PASS or FAIL. Exit status 0 when every scenario passes.

```sh
tools/port3ds/systems_test.py                       # all of them, in order
tools/port3ds/systems_test.py --list
tools/port3ds/systems_test.py reset_load copy_delete  # some (a scenario's card comes from an earlier one)
tools/port3ds/systems_test.py adhoc --card slots1234 --switches "shots=20" --padscript "@pad([(950,'start',3)])" \
    --until "gwdump f=1500 "                        # explore: pad() takes (frame, keys, frames held) events
```

- **Profile.** Its own Azahar profile, `build/systems-profile/` (the disc is hard-linked in on first use). Before each run the SD card's `card/` folder is emptied or set to a fixture, and old shots and logs are removed.
- **Input.** Each scenario is a `padscript` under `determ`, so a run repeats frame for frame (the same scenario gave the same RNG state at the same frame in every run so far). The game also gets `syslog` and `gwdump=30`. The presses are at fixed game frames, fitted with shots (`adhoc`); a change that moves the game's timing (the `determ` card model's durations moved the file select by about 250 frames) needs them refitted. A press that comes too early, while a message is still printing or a prompt is still opening, is ignored.
- **Fixtures.** A scenario that passes and leaves a card saves it as `build/systems-test/cards/<name>.gci`; later scenarios start from it (`slot1`, `slots12`, `slots123`, `slots1234`).
- **Results.** `build/systems-test/<scenario>/`: the game and Azahar logs, the shots as PNG, the card after the run; `results.json` for all.
- **Checks.** Every scenario fails on a `run_azahar.py` failure (crash, stall, Azahar fault lines) and on `[CRASH]`, `ERROR` or `fatal` lines in the game log.

| Scenario | Starts from | What it does | Checks |
|---|---|---|---|
| `save_new` | no save file | Title, "Create a Save File now?" Yes, New Game in file 1, name, the new file is saved; `warpingame map=gor_01 story=30` warps to Rogueport, `marioat=` puts Mario under the save block, A jumps into it and saves (the first save shows the save-block tutorial); then B+X+START held 1 s | the card check created the file; slot 1 written twice (new file, save block) and nothing else; `OSResetSystem` (the soft reset; the port quits with a relaunch request); the GCI valid, big-endian, header and slot 1 checksums good, slots 2 to 4 empty |
| `reset_load` | `slot1` | Boot again (the soft reset ends the process, so the next boot is the reset's restart), "The Save File has been loaded.", file 1, "Start with File 1?" Yes | the game continues on `gor_01` at story 30; story flag hashes (GSWF, GSW) equal the saved game's; Mario within 10 units of the saved position; nothing written to the card |
| `save_slot2`, `save_slot3`, `save_slot4` | `slot1`, `slots12`, `slots123` | New Game in that file (the cursor starts on the last file used), name, the new-file save, soft reset | only that slot written; the slots before it still valid; the ones after it empty |
| `copy_delete` | `slots1234` | Copy Data: file 1 onto file 2 ("overwrite?" Yes); Erase Data: file 3 (Yes) | file 2's data equals file 1's (main and backup copies); file 3 empty; files 1 and 4 unchanged; the file select's shots after each step |
| `game_over` | no card | `map=hei_01 story=30 battle=4 btlauto=fail hp=1`: Mario at 1 HP loses to the Goomba | sequence battle → game over → title (the game over screen returns to the title by itself); GAME OVER shots drawn |
| `pause_tabs` | no card | `map=gor_01 story=30`: START, then Mario, Party, Items, Badges, Journal: A into each, B out, right to the next; B closes | each tab entered (the pause menu's state from `syslog`) with a shot; right from Journal wraps to Mario; closed |
| `mail_journal` | no card | `storyjump story=30` (the story setups up to 30, which deliver two mails): Items, important items, Mailbox SP, the mail list, read the first mail; Journal: Map, Crystal Stars, Tattle Log, Badges | two mails delivered; the mail list and the open mail (shots); four Journal pages with shots |

Test switches added for these (port only, `port3ds/game/test_systems.c` and `vi.c`):

| Switch | Effect |
|---|---|
| `warpingame` | With `map=`: the warp waits for a game started from the file select (the new game's prologue map), so the save slot and name are that file's, instead of starting its own new game at the title |
| `storyjump` | With `map=` and `story=N`: the warp's new game runs the setup of every story point up to N (the event tables of `event.c`, as the E3 scenario select does: items, mail, partners, flags) instead of only setting GSW 0 |
| `marioat=x,y,z` | Once the map has been up `marioatwait=N` frames (default 30), puts Mario there through `evt_mario_set_pos`. Once per run |
| `hp=N` | At the same point, sets Mario's HP |
| `syslog` | Logs `sys:` lines on change: the sequence, the pause menu (open, `active`, tab, the Items, Badges, Journal and Party pages' states, the mail count) and Mario's HP |

`card.c` now logs each create, write and format (`card: write offset ... length ... result ...`) and each delete.

Results (Azahar, US build, 2026-11-23, with the `determ` card model): **9 of 9 scenarios pass**, from an empty card, 41 minutes on a shared machine (1 to 10 minutes each, mostly the wait for an Azahar slot and software rendering). Found:

- **Mario 5 units off after a load.** The save block save stores Mario's position (`savePlayerPos`, 185, 0, -55 in the GCI) and the map change puts him there (`seq_mapchange.c`), but the first record after the load (9 frames after the map is up) has him at 180, 0, -55. Not yet compared with Dolphin, so it may be the game's own (the partner placed beside him, or the save block's collision); `reset_load` allows 10 units.
- `test_gci.py selftest` no longer linked: `card.c` calls `tst_rngtrace_wanted`, `tst_cur_frame` and `tst_log`, which its host stubs lacked (fixed in the stubs).

Behaviour seen, as on the GameCube: a file made by New Game is saved at once and lists as "New" until saved in play; the yes/no of "Create a Save File now?" and "Start with File 1?" start on Yes, the name check, overwrite and erase prompts on No; the game over screen returns to the title by itself; the soft reset quits the port (relaunch request), so a restart is the next boot.

### Side content tests

`tools/port3ds/side_test.py` runs the side-content scenarios of backlog lane B item 5 in Azahar. It works like `systems_test.py`: one `run_azahar.py` run per scenario, under `determ` with `syslog` and `gwdump=30`. It has its own profile (`build/side-profile/`, no save file) and its own results (`build/side-test/<scenario>/`, `results.json`). Exit status 0 when every scenario passes.

```sh
tools/port3ds/side_test.py                  # all, in order
tools/port3ds/side_test.py quiz shop        # some
tools/port3ds/side_test.py --list
tools/port3ds/side_test.py adhoc --switches "map=gor_03 story=30 hitpos=A_mot_a npcpos hitlog" --until "gwdump f=720 "
```

How a scenario works:

1. It starts a new game on the map (`map=`, `story=`).
2. It sets up flags, items, coins and Piantas.
3. It places Mario next to the thing to use. `marioat=` accepts a hit object name or an NPC slot, and `marioat2=`...`marioat4=` add more placements at later frames, for example after a door.
4. A short padscript walks him in and presses A.
5. The dialogue autopilot answers the windows: `mash` presses A through the messages, and `msgkeys` picks choices by their message tag. A choice is moved with the D-pad.

The checks read the `sys:` lines:

- the message tags shown (`sys: msg <tag>`);
- the choices made (`sys: select <tag> -> N`);
- the coins and held items;
- Mario's motion id;
- the watched story flags (`swwatch=`);
- the sequence and map changes.

| Scenario | Set-up | What it does | Checks |
|---|---|---|---|
| `quiz` | `hei_07` (Shhwonk Fortress), story 30 | A at the Thwomp statue, "take the quiz?" Yes, question 1 (answer 0), "final answer?" Yes, question 2 (cursor down twice: answer 2) | greeting, both questions shown, choices 0 and 2, "right answer" twice, no wrong-answer message |
| `shop` | `gor_01`, story 30, 100 coins, shop and item tutorials seen (GSWF 0, 235) | door of house 02, A on the Mushroom shelf, Yes; the shopkeeper, Sell, the Mushroom, Yes | 100 → 95 coins and a Mushroom; counter menu choice 1 (Sell); 95 → 97 coins and no item |
| `cook` | `gor_01`, story 30, Contact Lens delivered (GSWF 1188), a Mushroom | door of house 01, talk to Zess T., Cook? Yes, the Mushroom, Yes | greeting, both Yes, Mushroom taken, a Shroom Fry (0xB3), closing message |
| `trouble` | `gor_02`, story 30, the Trouble Center lecture heard (GSWF 5374) | door of house 04, A at the board, the list (no mash; stick down twice), trouble 3, Yes; the third stall seller, his four questions | trouble 3's text, GSW 1420 (active trouble) 0 → 3 → 0, GSWF 5377 (solved), 100 → 120 coins, "trouble solved" |
| `paper_tube` | `gor_02` open ground, Paper and Tube Curses | R held 30 frames; R + five stick circles (45° steps, 2 frames each); B | motion 0x15 (paper), back to 0, 0x16 (tube), back to 0 after B |
| `boat` | `gor_02`, Boat Curse, on the panel (hit `Ship_Change01`) | Y; B every 20 frames | motion 0x19 (boat), then 0 (docked) |
| `plane` | `gon_01`, story 60, Plane Curse, on the panel (hit `a_hi`) | Y | motion 0x18 (plane), then 0 (landed) |
| `parlor_plane` | `yuu_00` warped in, 20 Piantas held | the game makes Mario the plane; A on the result screens; "Play again?" down, A | motion 0x18, Piantas paid out, choice 1 (No), pipe to `gor_03` |
| `parlor_paper` | `yuu_03` warped in, 20 Piantas | no input: the wind blows Mario off (a lost round); "Play again?" No | the fall, choice 1, pipe to `gor_03` |
| `parlor_tube` | `yuu_02` warped in, 20 Piantas | roll right; START (the minigame pause window), "Quit?" up, A. The round itself is a 180 s timer, too long for a short run | motion 0x16, the pause window, choice 0, `gor_03` up |
| `pit` | `jon_00` through its entry pipe, floor 1 | Mario on the floor's enemy (NPC slot 0): battle with `btlauto=perfect`; on the risen pipe, stick down | battle started and won, GSW 1321 (floor) 0 → 1, GSW 33 (deepest) 2, `jon_00` loaded again, floor 2's battle starts |

Test switches added for these (port only, `port3ds/game/test_systems.c`):

| Switch | Effect |
|---|---|
| `items=ID,...` | Gives each item (`pouchGetItem`; `0x` hex or decimal), at the `marioat` point |
| `coins=N`, `piantas=N` | Sets the coins; sets the Pianta Parlor's tokens, held as inside the parlor (taken out: the counter only counts then) |
| `gsw=I:V,...`, `gswf=I,...` | Sets GSW bytes and GSWF flags while the warp's first map loads, so its set-up script sees them |
| `marioat=hit:<name>[,dy,dx,dz]` | Mario at a hit object's centre plus the offset; `hit:npc<i>` is NPC slot i's position |
| `marioat2=...@F` (`3`, `4`) | More placements at game frame F, in the field |
| `hitpos=name,...`, `npcpos` | Logs hit object centres, and every NPC's slot, name (Shift-JIS as hex) and position, to find where things are |
| `hitlog` | Logs, on change, the hit objects in front of Mario (what A acts on) and under him |
| `mash=N` | A every N frames while a message window waits or Mario's controls are off (an event runs) |
| `msgkeys=<tag>:<k>.<k>,...` | When a window with that tag opens, presses those keys (`a b x y l r z start up down left right`, `w` none) every `msgstep` frames from `msgdelay` frames after it opens; each entry is used once, in order |
| `nomash=F1-F2,...` | Frames without mash, for a menu the padscript drives (the trouble list) |
| `swwatch=I,fI,...` | Logs those GSW bytes / GSWF flags on change |

With `syslog` the log also has coins, held items, Pianta tokens, GSW 0, Mario's motion id, the talk target NPC, each event message or choice window (`sys: msg <tag>`, `(choice)` for msgdrv's type 5) and each choice's answer.

Results (Azahar, US build, 2026-11-24): **10 of 11 pass**, 32 to 122 s each.

Found:

- **Port bug, fixed: Zess T.'s cooking list.** `evt_win_item_select` with an item table (Zess T.'s ingredient list, the Contact Lens hand-over) passes a pointer as the list type. `winMgrSelectEntry` (`src/manager/winmgr.c`) tests for that with `type < 0`. That is true for GameCube heap addresses (0x80000000 and up) and false on the port. The pointer then indexed `select_desc_tbl`: Azahar logged unmapped reads at 0x06037D78, and the list never opened, so the cooking stopped after "Cook?". On the port, any type above 0xFF is now a list (`TARGET_PORT` only; the GameCube build still matches 100%).
- **Open, `parlor_tube`: the Tube Game's quit crashes in `gor_03`.** START, then "Quit?" Yes. The pipe takes Mario back to `gor_03`, and at game frame 1688, 40 frames into the map load, the port stops with `GX: no memory for a 164x210 copy texture` (`GXCopyTex`, called from `dispDraw`). The log at the crash shows linear memory free 139 KiB and QTM on. It happens the same way in every run so far (3 of 3). The Plane Game and Paper Game return to `gor_03` without it. The log and shots are in `build/side-test/parlor_tube/`.
- **Not covered.** Bunny Teresa's table in `gor_03` (`A_hako_tele_01/02`): none of the placements tried put it in front of Mario (`hitlog` shows `A_hako_dai` or a wall), so the scenarios warp into the minigame maps instead of paying at the table. The Pit runs floor 1's battle and the pipe to floor 2 only; floor 1's battle takes about 3400 frames with `btlauto`.
- **Behaviour seen, as the game's scripts say.** The Tube Game's "Quit?" choice starts on No. With no input the Paper Game's wind blows Mario off at about frame 1010. The Plane Game's result screens wait for A while Mario's controls are on, so `mash` does not press it; the padscript does.

### Options

Player settings live in `sdmc:/3ds/ttyd/options.txt` as `key=value` lines ending in `#end`. Deleting the file resets everything to defaults.

### Regions

- **Building:**
  - `tools/port3ds/build.sh . -DREGION=JP` (or `PAL`) writes to `build/3ds/game_jp` (or `build/3ds/game_pal`).
  - The discs go in `iso/G8MJ01.iso` and `iso/G8MP01.iso`, (the arena table in `gen_disc_data.py` is filled from them once: `--print-arena`).
- **Wrong-disc check:** a build refuses a disc from another region. With the US disc, `run_azahar.py --build build/3ds/game_pal/ttyd.cia --switches "" --until "This build is for"` should pass.
- **Smoke test for all regions:** `tools/port3ds/region_smoke.py [--regions US,JP,PAL] [--scenes a,b] [--build]` (default JP,PAL; `--build` makes each dev build first). One Azahar at a time, each run under a minute (JP `fonttest` up to 150 s: it draws slowly). Scenes: `title`, `field` (`map=gor_01 story=30`, shots at 780 to 785), `battle` (`map=gon_02 story=30 battle=1 btlauto=perfect`), JP `fonttest` (`fonttest=sjis`), PAL `lang_de` (`lang=de`) and `hz50` (`hz=50`, log line `EURGB60: 50 Hz`), and `wrongdisc` (the build with another region's disc must stop with "This build is for" or "No disc image for"). PAL runs to frames 250 later (the 50/60 Hz prompt delays start-up). It prints a pass/fail table; PNG shots, game and Azahar logs are in `build/region-smoke/<region>/<scene>/`. PASS means the run reached its frame without a crash; look at one shot per scene for the language and for garbage. Profiles are `build/region-smoke/<region>/profile`.
- **JP and PAL in-game testing** needs the JP and PAL discs. The manual steps are in PORT_3DS_PLAN.md section 9.1.

### GameCube debug DOL and Dolphin comparison

- **Build:** `python3 configure.py --version G8ME01 --gcdebug && ninja -f build_gcdebug.ninja` builds a non-matching DOL with the same test switches.
- **Run:** `run_dolphin.py --gcdebug` boots it headless.
- **Compare:** `tools/port3ds/gw_diff.py` runs the same switches and padscript in Azahar (with `determ`) and in Dolphin, and reports the first frame and the fields that differ. Both runs start with the same memory card, no save files by default (`--card empty`) or exactly one GCI (`--card PATH.gci`); the port's `sdmc:/3ds/ttyd/card/` and Dolphin's `GC/<region>/Card A` folder are emptied and filled to match, and the state is printed. Save data changes the file-select text and so the RNG, so a run on a card with saves differs from one without.
- Details are in [PORT_3DS_TEST_INFRA.md](PORT_3DS_TEST_INFRA.md).

### Screenshot galleries and the TEV check

- `tools/port3ds/gallery.py fx|battle|frames|battlelist|battlesweep|report` runs the port in Azahar and the debug DOL in Dolphin (`run_dolphin.py --shots`, Vulkan headless) with the same switches in `determ`, diffs the 608x480 shots and writes `build/gallery/<name>/index.html`. Details in [PORT_3DS_TEST_INFRA.md](PORT_3DS_TEST_INFRA.md).
- `tools/port3ds/tev_check/build.sh && build/tev_check/tev_check [-v] [-b] [setup...]` checks the TEV to PICA compiler (`gx_tev.c` and the game's overrides, `port3ds/game/tev_override_ttyd.c`) on the PC: the game's TEV setups evaluated as GX TEV and as the compiled PICA program over random inputs, largest and mean difference per setup; `-v` prints the program, `-b` gives textures 1-bit alpha. No emulator.

### Recorded inputs

**Regression replay (port vs GameCube):** `tools/port3ds/testdata/title_newgame_save.tpad` (3286 frames: title, file select, new save created and written). Copy it to `build/gcdebug-disc/files/` and to the Azahar profile's sdmc root, then `tools/port3ds/gw_diff.py --switches "determ gwdump=10 padfile=/title_newgame_save.tpad" --frames 3400`. Passing (2026-11-22): 340 of 340 records equal, f 10..3400, 22 fields, with both memory cards empty (`--card empty`, the default) and the determ card timing model.

`padrec=` writes the pad state the game saw into a TPAD file, and `padfile=` plays it back, so a run (a hand-played session, or a `padscript` run) can be repeated exactly, or a Dolphin movie can drive the port.

- **File format** (little-endian): a 16-byte header, the magic `TPAD`, version u32 (1), frame count u32, flags u32 (bit 0 = recorded under `determ`); then 8 bytes per game frame, the GameCube `PADStatus` fields the game reads: buttons u16, stickX s8, stickY s8, substickX s8, substickY s8, triggerL u8, triggerR u8. Buttons are the `PAD_BUTTON_*` bits.
- **Frame index:** record `n` is what `PADRead` returns during the `n`th game frame, counting from the first `VIWaitForRetrace`. Recording and playback both ignore frames in which the game never reads the pad (recorded as neutral).
- **Record:** `determ gwdump=10 padscript=... padrec=run.tpad`. Add `determ` if the file is to be replayed under it; the header notes it.
- **Replay:** `determ gwdump=10 padfile=run.tpad`, with no `padscript`. The `gwdump` stream matches the recorded run's record for record, apart from the lines after the file's end in a longer run. Compare with `tools/port3ds/gw_diff.py --logs A B`.
- **Dolphin movies:** `tools/port3ds/dtm2pad.py dtm2pad movie.dtm out.tpad` converts controller 1 of a GameCube DTM; `pad2txt out.tpad` lists the frames; `selftest` checks the converter on a synthetic movie. The conversion is tested on a synthetic movie only; whether a real movie lines up with the port's boot frames is untested.
- **GC debug DOL:** `padfile=/name.tpad` reads the file through `DVDOpen` from the extracted disc folder (`build/<disc>/files/name.tpad`, put there by hand, for example `build/gcdebug-disc/files/`; at most 8192 frames) and logs the same `[PAD]` lines. It has no `padrec=`. Checked in Dolphin: a 1888-frame file recorded in the port under `determ` loads and ends at frame 1888.
- **Limits:** the Select menu and the Options menu still take the live input while open. A first run after a fresh Azahar profile can differ from later runs in `rng` (seen once at game frame 1160; two later runs of the same switches matched each other and the replay).

### THP movies

The US disc has no THP files, so the tests make their own.

1. Make a test movie: `tools/port3ds/thp_test/make_thp.py OUT.thp [--size WxH] [--frames N]`.
2. Build `thp_dump` with gcc from `port3ds/third_party/aurora_thp/*.c`. Add `-DTHP_SDK_QUARTER_IDCT_BUG=0` for an exact decode.
3. Compare against ffmpeg: `tools/port3ds/thp_test/compare.py OUT.thp --dump ./thp_dump`.
4. On-device timing: the `tools/port3ds/thp_test/arm_bench` CIA (`--until "BENCH DONE"`).

### Battle-background (`stg`) maps in the sweep

- **What they are:** the `stg_*` maps are battle backgrounds (`bmapLoad`'s `specificStageDataDir`). Only `stg_01_0` to `stg_01_4` are in the map table.
- **How the sweep reaches the others:** through a battle on `hei_01` at story 30. It waits `--frames` frames after the battle is set up, then logs `sweep: <map> ok (battle stage)`.
- **What counts as a pass:** both battle maps load, shown as `stage: <map> up: 2 maps, stage map joints N`.
- **Result:** all 52 pass (2026-11-22).

