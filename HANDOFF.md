# HANDOFF: `nmap` stages 1 and 2 (native map renderer)

Branch `wip/nmap`, from `origin/wip/port3ds` (`e7566d12`). Code only: nothing was run in an emulator or on a console.
Design and as-built notes: `docs/PORT_3DS_NATIVE_RENDER.md`, section "`nmap` stages 1 and 2 as built".

## Commits

| Commit | What |
|---|---|
| `f425f466` | `gx_ret`: game-agnostic retained-object API (`port3ds/include/port3ds/gx_ret.h`), state deltas (`gx_ret_delta.h`), arena, mesh batch draw, verify, log; host test `tools/port3ds/gx_ret_test/` |
| `cd264217` | GX hooks: `gx_pipe_state_list` (state calls of a list, no cache), `gx_dlcache_open_tok` / `gx_dlcache_run_lists` (a batch drawn without its list calls), `nmap` log line in the gxthreadstats block |
| `19b342fc` | map glue in `src/driver/mapdrv.c` (all `TARGET_PORT`): stage 1 (display-list parts), stage 2 (lit / non-DL parts: `mapSetMaterial` split into `mapSetLight` + `mapSetMaterialL`), build on first draw, free hooks |
| `ddf49195` | stage 2: an object that gains a per-frame flag after the build stays on GX |
| `3c7a2850` + final | this file, the as-built section |

## Done

- Switch `nmap` (default 0, `2` verify, `nmapkb` budget, default 1024 KB). On only with `gxone=1`, `gxchunk` 1/2, `gxthread=0`, `gxcache`+`gxbatch`, no `gxstatededup`; else one `nmap=N: off (reason)` line.
- Per part, baked once: the GX state its GX path writes, as a masked word delta. Built by running the calls on two scratch states (0x00 / 0xA5); a byte whose result depends on prior state refuses the bake. Applying it is a word compare + store plus the setters' own dirty bits and version bumps (superset), so the GX shadow, later GX draws and `GXGet*` see the GX path's state. Never reimplements `mapSetMaterialTev`: stage 2 bakes the game's own `mapSetMaterialL`; the light objects are loaded each frame by the game's own loop (`lightsOnly`).
- Mesh: the packed lists' gxbatch batch, learned from one GX-path draw, then drawn by `bat_open` (all its checks) + all members + `bat_close` (gxchunk chunk, COPY mode) in one call; no list-call walk, no material-list replay, no vertex-description setters.
- Fallbacks counted per part (`dlrec bbox bake kind dyn key churn format verify`), mesh hit/learn/miss, bakes and refusals by cause, arena KB.
- `nmap=2`: per part, native state vs GX path state, byte compare (version excluded), the GX result kept; mesh drawn by GX and its batch compared with the learned one.

## Not done (plan items left for stage 1b)

- Precomputed per-part class ids (5 PIX blend variants x 2 fog) handed to the back end: `build_one` still interns TEV/TEX/PIX from content at `bat_open`.
- Clip rows / KCOLOR0 / texture rows written directly: they go through the existing paths (`gx_draw_batch_begin` uniform block; the game's `mapSetMaterialLastStageBlend` and `mapSetTextureMatrix`, always called).
- Building at map load (built lazily on each object's first draw after `makeDisplayList`; the hook only drops the entry's slot).
- "Shader path from frame 1": native parts follow the batch's route decision; while undecided the lists go by GX (`mesh miss`).
- Register-file compare (`pica_model`) of native vs GX path at every draw: not built; both paths draw the same batch object; `gxchunk=2` checks chunk words vs per-draw words; `determ_ab`/`gw_diff` are the identity gate. GX-shadow class hashes after each object: replaced by the per-part full-state byte compare.
- `nmapjob` (bakes on core-2 jobs).

## Compile status

- 3DS dev build (`tools/port3ds/build.sh --dev --no-cia`, devkitARM container): **clean**, no warnings in changed files.
- 3DS release (LTO) `--no-cia`: **clean** (image-size check passed); hot sizes below.
- Host test `tools/port3ds/gx_ret_test/build.sh && build/gx_ret_test/gx_ret_test`: **all checks passed** (delta on 2000 random states equals the calls; byte masks; version never in the delta; dependent calls refused; empty and out-of-room cases).
- GameCube matching build: **pending** (needs the disc). Evidence it is unaffected: every `src/` change is inside `#ifdef TARGET_PORT`; the file with all `TARGET_PORT` blocks stripped is byte-identical to the base (`include/` untouched).
- Note for this environment: the build image's `docker build` cannot fetch makerom / ccache through the agent proxy; the dev/release `--no-cia` builds were made with the pinned devkitARM base image (proxy CA added locally, nothing committed) and `TTYD_CCACHE=0`.

## Release build

`tools/port3ds/build.sh --no-cia` (LTO) of this branch and of the base `e7566d12` (a worktree), `arm-none-eabi-nm -S` compared:

- First attempt showed the LTO inlining trap: `gx_dl_replay_port_op` (inlined into `run_commands` as its only caller) became a call once `gx_pipe_state_list` called it too, and `mapSetPolygonVtxDesc` / `mapSetLight` left the map draw path. Fixed: `gx_pipe_state_list` goes through `run_commands` itself (a `s_state_only` flag refuses primitives in its two primitive branches, +60 B), and the two map functions are `always_inline` under `TARGET_PORT`.
- After the fix: no `GXSet*`/`GXLoad*` change except `GXSetArray.constprop.2` -40 and `GXInit` +8; `_mapDispMapObj` 1932 -> 2004 (+72: the `gx_ret_on` test and call); `bat_open` +40, `bat_close` +44, `form_end` +84, `call_slow` +32, `run_commands` +60, `plat_gpu_chunk_draw` +96 (untouched file: LTO partition noise, as the other `plat_gpu_*` +-4..32 lines); `mapSetMaterial` 3648 -> 488 (wrapper) + `mapSetMaterialL` 3244; `gx_call_list` 20416 -> 18020: the cold `gx_dlcache` `init()` (11 `plat_switch_int`, `memalign`, `plat_heap_note` calls) is no longer inlined into it because `gx_dlcache_enabled` has a second caller (`gx_dlcache_batches_on`); the hot body is the same calls. New: `nmapDrawParts` 5928 (noinline), `gx_ret_apply` 1052, `gx_ret_bake_state` 1136, `gx_ret_init` 628, the bake functions.

## Runs for measurement (exact)

Build first: `TTYD_CCACHE=1 tools/port3ds/build.sh` (release CIA). Scenes: gor_01 `map=gor_01 story=30`, pik_00 `map=pik_00 story=30`, usu_00 `map=usu_00 story=30`, battle `map=gon_02 story=30 battle=1 btlauto=perfect`. K = `gxone=1 gxchunk=1` on the defaults.

1. Verify, 4 scenes: `tools/port3ds/run_azahar.py --build build/3ds/game/ttyd.cia --frames 841 --switches "<scene> gxone=1 gxchunk=1 nmap=2 gxthreadstats=60"`. Pass: start line `nmap=2: retained map parts (verify)`; every `nmap verify:` line `state checks N differ 0 | batch checks M differ 0`; no `nmap verify: item` error; `bake refused` warnings 0 (else report the byte offsets); gxone/gxchunk lines unchanged from K.
2. Same with the batch's own member check: `--switches "<scene> gxone=1 gxchunk=1 nmap=2 gxbatch=2 gxthreadstats=60"`: no `gxbatch verify` warning.
3. Counters, 4 scenes: `--switches "<scene> gxone=1 gxchunk=1 nmap=1 gxthreadstats=60"`: report the last `nmap 60 frames:` line (native vs each GX reason, mesh hit/learn/miss, bakes, arena KB). If `bakes ... room` > 0: repeat with `nmapkb=4096`.
4. Chunk words under nmap: `--switches "<scene> gxone=1 gxchunk=2 nmap=1 gxthreadstats=60"`: `gxchunk frame` `differ 0`, `records over 0`.
5. Identity: `tools/port3ds/determ_ab.py --a "gxone=1 gxchunk=1" --b "gxone=1 gxchunk=1 nmap=1" --scenes gor_01,pik_00,usu_00,battle` (shots 780-785): 24 of 24 identical. Then `--a "" --b "gxone=1 gxchunk=1 nmap=1"`.
6. `tools/port3ds/gw_diff.py` 1600-frame padscript in gor_01 as in GX_PERF.md step 4 item 4, A = `gxone=1 gxchunk=1`, B = `gxone=1 gxchunk=1 nmap=1`: 160 records equal.
7. Map changes and battles (free/rebuild hooks): `tools/port3ds/map_sweep.py --maps gor_01,tik_01,gor_01,hei_01,gon_02 --story 30 --frames 300 --switches "gxone=1 gxchunk=1 nmap=2 gxthreadstats=60"`, and `--area tik --story 30`, `--area jin --story 30` with the same switches: every map ok, `differ 0` in every log.
8. Stereo: `tools/port3ds/stereo_ab.py --a "gxone=1 gxchunk=1 stereoforce=1" --b "gxone=1 gxchunk=1 nmap=1 stereoforce=1" --scenes gor_01 --count 3`: identical.
9. GPU hang: `run_azahar.py --build build/3ds/game/ttyd.cia --frames 840 --switches "map=gor_01 story=30 gxone=1 gxchunk=1 nmap=1 gpuhangtest=700 gpuhangrecover=1 shots=1 shotfrom=820 shotmax=1"`: `reset #1 done`, the shot has content.
10. Timing: `tools/port3ds/gx_perf_ab.py --repeat 2 --scenes gor_01,pik_00,usu_00,battle --a "gxone=1 gxchunk=1" --b "gxone=1 gxchunk=1 nmap=1"` (and with `gximmfl=1` on both sides). Report frame, core-0 busy, render. Expected (est.): core 0 less by the material-list replay, vertex-description setters and list-call walk per part; `build_one` interning stays.

Console: nothing new to probe (COPY mode only, same chunk path as gxchunk). Not pushed to a console.

## Risks

- Scratch bake writes patterns into `gx` for the length of the bake (game thread, gxthread=0, no reader in between); a setter that dereferenced a state pointer would read a pattern (none found: no state-indexed arrays in the setters).
- Side effects are a superset (all the bake's dirty bits and version bumps when any word changes): correct, possibly more `build_one` work than the GX path on parts whose material equals the previous part's in some classes.
- Stage 2 key: assumes `mapSetMaterialL` reads nothing per frame beyond the key, the material, the map file and the excluded flags/modes. `nmap=2` (run 1, 7) is the check; usu_00 is the scene that exercises it.
- A batch learned once and reused relies on `bat_open`'s checks (same as a GX-path succ-guess open). A batch whose slot was recycled for other lists fails the member compare and relearns.
- Arena budget 1 MB default: large maps may hit it (counted as `bake room`, GX fallback).
- LTO: `nmapDrawParts` is `noinline` so `_mapDispMapObj` with nmap=0 only gains one load + branch (+72 B); sizes in "Release build". Timing run 10 with nmap=0 against the base is the check that nothing regressed.
- Push: `git push` and the GitHub API both returned 403 in the cloud session (no write access for this integration); the branch exists locally only unless re-pushed.
