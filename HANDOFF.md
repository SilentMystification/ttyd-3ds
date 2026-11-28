# HANDOFF: wip/nanim (native character renderer, switch `nanim`)

**Not pushed:** git push and the GitHub API both return 403 (the Claude GitHub App has no write access to the
repository). Commits exist only in this session's container; patch at the session scratchpad (`nanim.patch`,
`nanim.bundle`).

Branch `wip/nanim` from `wip/port3ds` (e7566d12). Code only: no disc, no emulator in this environment. Design and
as-built notes: `docs/PORT_3DS_NATIVE_RENDER.md`, section "Step 3 as built: `nanim`".

## What is in it

- `nanim=1`: renderProc's GXBegin fan loops replaced by one retained-object draw per `AnimPoseShapeDraw`
  (unique-tuple vertices, one static u16 triangle list baked on first draw, kept per file slot until
  `animPoseFileRelease`). Material, matrices, vertex description and arrays stay the game's GX calls, so the
  state blocks/ids are the GX path's; only vertex/index addresses and counts differ.
- `nanim=2`: both draws decoded to ordered triangle lists of converted vertices and compared per shape draw; the
  GX path draws the picture.
- Game-agnostic port API `port3ds/include/port3ds/nobj.h`: `nobj_bake_mesh`, `nobj_free_mesh`, `nobj_draw`,
  `nobj_verify`, `nobj_available`, `nobj_note_fallback`. No `wip/nmap` branch existed on origin when this was
  written, so no names to align with; `bake_state` is not provided (see "Not done").
- Fallbacks counted per reason: `nobj frame N:` line with `gxthreadstats=N`.
- Host test `tools/port3ds/nanim_test` (bake vs GX fan decode, triangle-list identity): all pass.

## Checks done here

- `tools/port3ds/build.sh --dev --no-cia`: builds, no new warnings (the devkitARM base image tagged as the build
  image: the Dockerfile's CIA-tool stage cannot download through this sandbox's proxy; compile is the same
  toolchain). Release LTO `--no-cia`: builds; no warning in a changed file; image-end check passed. LTO sizes
  (`nm -S`): `nanimDraw` out of line 0x18f0 (nobj_draw / gx_draw_indexed_fl inlined into it), `nanimTuples` 0x414,
  `renderProc.part.0` 0x1a90 (not compared against a baseline LTO build).
- `src/` edits all inside `#ifdef TARGET_PORT`; animdrv.c has no `__LINE__`/assert users, so the GameCube object
  should be unchanged. **GameCube matching build: pending** (needs the disc).
- No divide/modulo by variables on the per-frame path (masks; the only divides are in the log line, per N frames),
  no doubles, no syscalls/TLS per call. `nanimDraw` is `noinline` (renderProc calls it twice; keeps LTO from
  duplicating it into the fan loop).

## Not done (owner decisions / later steps)

1. **TEV memo.** `mapSetMaterialTev` reads the modeling matrix (shadow/projection/depth texture matrices) and the
   scroll state, so a memo keyed by (texCount, drawMode, materialFlag, blend flags) would replay stale texture
   matrices. The game's GX calls stay (gxdirty compare+store, gxone interning). Needs an owner call on the key.
2. **Static colour/texcoord stream.** Audit: `clr0VtxBuffer`/`texVtxBuffer` contents never change after load (only
   filemgr pointer relocation touches them), so a static stream is valid, but the back end's vsh layout is one
   interleaved buffer; splitting needs a second attribute buffer in gpu.c. All attributes are converted per frame
   for now (unique vertices only).
3. **Register-file compare in a side buffer** (GX path vs native through `pica_model`). Not built; identity of the
   state words is by construction, and `gximmfl=2` already checks the native draws' frame-list words.
4. Paper/pera poses, GX callbacks, animPoseDrawShape, offscreen/shadow cameras: GX fallback by design.

## Runs for measurement (exact)

Build first: `TTYD_CCACHE=1 tools/port3ds/build.sh` (release CIA). Let
`I="gxdirty=1 gxdirect=1 gximmdirect=1 texfast=1 texasync=1 gxone=1 gxchunk=1 gximmfl=1"`.

1. Verify, 4 scenes (pass: start line `nanim=2: characters drawn as retained objects (verify: ...)`, every
   `nobj frame N:` line with verify checks > 0 and `differ 0`, no `nobj verify:` warning, `bake` and `cpu`
   fallbacks small):
   - `python3 tools/port3ds/run_azahar.py --build build/3ds/game/ttyd.cia --frames 841 --switches "map=gor_01 story=30 $I gximmnow=1 nanim=2 gxthreadstats=60"`
   - same with `map=pik_00 story=30`, `map=usu_00 story=30`, `map=gon_02 story=30 battle=1 btlauto=perfect`
2. Native, same 4 scenes with `nanim=1` (and `gximmfl=2` once, to run the back end's frame-list word compare on the
   native draws): `--switches "map=gor_01 story=30 $I gximmnow=1 nanim=1 gxthreadstats=60"`. Pass: `nobj frame N:`
   native draws > 0, vertices well below GX vertices; no `gximmfl`/`gxchunk verify` warning with gximmfl=2.
3. Shots: `python3 tools/port3ds/determ_ab.py --a "$I gximmnow=1" --b "$I gximmnow=1 nanim=1" --scenes gor_01,pik_00,usu_00,battle`
   (expect identical or near-identical; differences only from vertex-order-independent rounding should be none,
   since the converted bytes are the same).
4. Sweep: `python3 tools/port3ds/map_sweep.py --area tik --story 30 --switches "$I gximmnow=1 nanim=2 gxthreadstats=60"`
   and `--area jin`: no `nobj verify:` warning in any map log.
5. Timing: `python3 tools/port3ds/gx_perf_ab.py --repeat 2 --scenes gor_01,pik_00,usu_00,battle --a "$I gximmnow=1" --b "$I gximmnow=1 nanim=1"`.
   Report frame, core-0 busy, render; expected (est.): character GX cost (23-40% of GX CPU per scene) drops by the
   per-vertex GX calls and the fan duplication; material setters remain.
6. `gw_diff.py` 1600-frame padscript in gor_01 (`map=gor_01 story=30 determ gwdump=10`), A = `$I gximmnow=1`,
   B = `$I gximmnow=1 nanim=1`: records equal (game state must be identical).
