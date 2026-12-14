# HANDOFF: wip/gxown2 (native render step 0, the `gxown` census)

Branch `wip/gxown2`, from `wip/port3ds` at e7566d12. Code only: no game data, no emulator in this session.

## Commits

- `gxown: GX attribution census counters` (port3ds/game/gx/gx_own.c, port3ds/include/port3ds/gxown.h, hooks in gx_state.c, gx_pipe.c, gx_misc.c, gx_draw.c, gx_rec.c, gx_internal.h; `plat_gpu_fl_words` in plat/gpu.c)
- `dispdrv (TARGET_PORT): gxown enter/leave around each draw callback` (src/driver/dispdrv.c, TARGET_PORT only)
- `tools: gxown_report.py`
- `docs: native render step 0` (docs/archive/PORT_3DS_NATIVE_RENDER.md, section "Step 0: gxown census")
- `gxown: no table work when off` (retail -Wnonnull fix) + this file

## Done

- Switch `gxown=N` (default 0): counts per owner (dispDraw callback slot, 256 table; outside dispDraw the GX call's return address, 64 table): setter calls, version steps (changed state), texture loads, matrix loads, list calls (geometry / state-only / gxsdl-fused), immediate primitives / vertices / pipe slots, list primitives / vertices, copies, getters, bbox calls, fences, draws emitted (shader / CPU path), frame-list words, callback invocations, callback CPU ticks (two `plat_ticks` around each callback only). `[GXOWN]` lines every N frames (raw sums; no division on the device).
- `gxownmode=2` verify: per-window `[GXOWN] check` line (row draws vs `gx_stat_draws`, enter/leave balance, open primitives at callback entry, hooks inside lists), `ok`/`BAD`.
- `gxownskip=S` ablation: slot S's callback is not called; owner GX ms = run A - run B at the same vblank count.
- Needs `gxthread=0` (refuses otherwise). Off cost: setters unchanged on their `w == 0` path (hook sits behind the existing `rw_ != 0` test, enabled by a new bit in `gx_rec_fast.w`); one load + not-taken branch at GXEnd, gx_call_list (x2), draw_from_reader (lists), copies, getters, bbox, fences, tex loads, dispDraw; one increment on the CPU draw path (`gx_stat_cpu_draws`). TTYD_RETAIL compiles all hooks out.
- `tools/port3ds/gxown_report.py`: parses the log, addr2line on the ELF (falls back to locating the function in src/ when the ELF has no line info), subsystem grouping (map; characters: npc/mario/party/mobj/item/battle unit/anim; effects by file; shadows; window; fonts; icons; battle UI; fades/bg/env; camera; dispdrv; gx internal; other), flags >3% GX time (`--gx-ms`, else callback-ms sum) or >1,000 events/frame, `--ablate-a/--ablate-b`, `--selftest` (passes on host).

## Compile status

- Release 3dsx (LTO, `TTYD_CCACHE=0 tools/port3ds/build.sh --no-cia`): OK, no warnings in the new code, image end 0x00bf889c.
- Dev (`--dev --no-cia`): OK. Retail (`--retail --no-cia`): OK, no warnings in gx_own.c.
- LTO inlining trap check (ELF sizes, base e7566d12 -> this branch): GXSetVtxDesc 4544 -> 4588, GXSetChanCtrl 7572 -> 7592, every setter +12..+60 bytes, none shrank; `gx_rec_call` 1468 both. Text +3.4 KB. Two LTO clones merged away (`GXSetBlendMode.constprop.2`, `GXSetNumTevStages.constprop.2`) and `GXGetVtxDesc` is now inlined into its callers.
- GameCube matching build (`python3 configure.py --version G8ME01 && ninja`): **pending** (needs the disc). The src/ change is inside `#ifdef TARGET_PORT` only.
- Note: Docker in this container needed a local image without the CIA tools and ccache (proxy blocks those downloads); the repo's Dockerfile is unchanged. CIA not built.

## Runs for measurement (owner; Azahar, one at a time)

Build: `tools/port3ds/build.sh` (release CIA). `L` = `gxone=1 gxchunk=1 gximmfl=1 gxthread=0 gxown=60 gxthreadstats=60`.

1. Verify: `run_azahar.py --build build/3ds/game/ttyd.cia --frames 1501 --switches "map=gor_01 story=30 L gxownmode=2"`. Pass: `gxown=60: GX attribution census ...` start line, every `[GXOWN] check` line `ok`.
2. Census, each followed by `gxown_report.py --log build/azahar-last/game_log.txt --elf build/3ds/game/ttyd.elf --from 1141 --gx-ms <ms> --md build/gxown/<scene>.md` (copy the log away first):
   - gor_01: `--switches "map=gor_01 story=30 L"` (`--gx-ms 26.6`)
   - pik_00: `--switches "map=pik_00 story=30 L"` (`--gx-ms 31`)
   - usu_00: `--switches "map=usu_00 story=30 L"` (`--gx-ms 23`)
   - battle / effects battle: `--switches "map=gon_02 story=30 battle=1 btlauto=perfect L"` (`--gx-ms 17`)
   - pause menu: `--switches "map=gor_01 story=30 padscript=wait*700,start*3 L"`
   All with `run_azahar.py --build build/3ds/game/ttyd.cia --frames 1501`.
3. Ablation per flagged callback slot S (slot column of the report): the same scene run with `gxownskip=S` added, then `gxown_report.py --ablate-a A.log --ablate-b B.log --from 1141`.
4. Off-cost check: gor_01 with `gxone=1 gxchunk=1 gximmfl=1 gxthread=0 gxthreadstats=60` (no gxown) on this build vs e7566d12: core-0 busy within noise.

## Risks

- Draws / frame-list words / version steps go to the previous hook's owner: a batch flushed by a later GX call is counted there (same owner except across a callback boundary, where enter/leave sample). `chg` counts every `gx.version`/`gx_xf_version` step, including GXCopyTex's.
- With gxown on, setters run the full REC test (behaviour identical: nothing records with gxthread=0), so the setter path is slower in census runs; callback ticks are inflated by the hooks. Use the ablation pair for ms, the census for counts.
- Return addresses of setters LTO-inlined into game code point at the caller's caller; GX port helpers (GXSetVtxDescv, GXSetTevOp) that call setters count each inner call; not-inlined helpers show as `gx internal` outside callbacks.
- List primitives/vertices served from gxdlcache are not decoded, so `lprim`/`lvtx` miss them (`list`/`lgeo` still count).
- Callback slots are hash slots of the callback address: stable for one ELF only; rerun the census after a rebuild before an ablation.
- `gxownskip` removes everything the callback does, not only its GX work; measurement runs only.
- The "effects battle" is the gon_02 battle with `btlauto=perfect`; no separate effects-battle switch set was found in the docs.
