# Native renderers: moving the boundary above GX

Written 2026-11-28 from a read-only design study. All ms are Azahar ms; numbers marked est. are derived from source structure and existing counters, not measured.

## Why

The GameCube's GX is a stream machine: a call is a few FIFO stores and the command processor does the rest. The PICA200 is a retained machine: it executes prebuilt command buffers, vertex buffers with one index for all attributes, a vertex shader and fixed combiners. Cheap on the PICA is executing a prebuilt buffer and writing a few uniform rows; expensive is every command word, vertex or state compare the CPU builds.

The game's data already holds stable identities (map object x part with its material and mesh, animation pose data x shape x draw, effect entries). The drivers flatten them into about 30 K anonymous GX events per frame, and every design at the GX API (gxone, gxchunk, gximmfl, gxsplit) spends 50-2,000 instructions per event rediscovering those identities by content. The floor of any GX-API design is events x per-event cost. A native renderer keys PICA objects by the game's object at the driver, builds them at load, and per frame sends only item + matrix + the few dynamic values.

Facts from the sources: map materials are already baked by the game (`makeDisplayList`, mapdrv.c:541, runs `mapSetMaterial` + cull into a display list per part at map load; meshes are packed lists in the map file). TTYD characters have no weighted skinning: `animPoseMain` writes morphed float positions/normals, each shape is rigid under one modeling matrix.

## Renderers (src/ under TARGET_PORT; each behind a default-off switch; GX kept as fallback)

| Renderer | Replaces | Built from | Per frame |
|---|---|---|---|
| `nmap` map geometry | the body of `_mapDispMapObj` for `MAPOBJ_FLAG_DISPLAY_LIST` objects and the 5 blend cases in `dispDraw` | build hook after `makeDisplayList` in `_mapLoad`/`bmapLoad`, freed in `mapUnLoad`/`bmapUnLoad`; per part: TEV/TEX block ids (the baked list applied once to a scratch GxState and interned with gxone), 5 PIX blocks, 2 fog variants, vertex stream + layout block, index buffer, one chunk | clip rows (same products as today), KCOLOR0, texture rows if not identity, changed block ids, copy/call the chunk: ~300-500 instructions per part (est.) vs ~40 GX events |
| `nanim` characters | `renderProc`/`materialProc` vertex setup and the `GXBegin` fan loops | built at `animPoseEntry` from `AnimationPoseData` (shapes, draws, index streams, static colour/texcoord buffers): single-index vertices, static u16 index buffer, static stream; TEV id memo keyed by `mapSetMaterialTev`'s inputs, filled by capturing the game's own call | gather pos/nrm into a dynamic stream (~15-20 instructions per vertex), rows from the modeling matrix, light block, ids, one draw packet |
| `nspr` fonts, icons, windows | glyph quads in fontmgr, icondrv, later windowdrv/win_root | call-site rectangles, UVs, colours, textures | 4 vertices + 6 indices per sprite, one draw per run |
| GX fallback | effects (180 files), shadows, fades, env, offscreen, bbox passes, everything else | - | gximmfl path; size decided by the step-0 census |

Material capture: native code never reimplements `mapSetMaterialTev`; it runs the game's code once into a scratch state and keeps the interned ids. A verify mode compares against the GX path.

Portability: the port layer gets a game-agnostic retained-object API (`bake_state`, `bake_mesh`, `bake_soup`, `draw`); map/anim glue stays in src/driver under TARGET_PORT.

## GX state the game reads back

- Later GX-path draws and `GXGetCullMode`/`GXGetProjectionv`/`GXGetViewportv`/`GXGetScissor`: after each native part, apply its net state delta to the GX shadow (word compare + store; gxsdlx's delta builder). Camera, projection, viewport, scissor stay GX calls.
- `GXReadBoundingBox`/`GXClearBoundingBox` callbacks stay on GX (native checks a "bbox armed" flag).
- `GXCopyTex` (22 calls): native writes into the same frame list in call order, so copies see native draws.
- `GXPeekARGB`: fence, unchanged. Draw sync: answered when core-0 work is done.

## Identity

| Class | Applies to | Gate |
|---|---|---|
| Byte-identical register file at every draw | `nmap` | gxchunk=2-style `pica_model` compare, gxfldig, determ, gw_diff, GX shadow hashes |
| Geometry-equivalent draw (new rule, owner decision) | `nanim`, `nspr` (deduplicated vertices: addresses, index values, counts differ) | register file equal except attribute/index addresses and counts; triangle lists bit-equal after decoding; determ pixels identical |
| First frames after a load (owner decision, same as `gximmnow`) | native items take the shader path from frame 1 | until decided: native follows the GX route's state and falls back while a group is undecided |

## Budget (Azahar core 0, est.)

| Scene | C3 today (c0 / c2 / render) | K today | K + nmap | + nanim | + remainder on core 2 |
|---|---|---|---|---|---|
| gor_01 | 22.6 / 13.1 / 7.4 | 35.6 | 19-21 | 13-15 | 11-12 |
| pik_00 | 27.2 / 15.4 / 7.5 | 42.9 | 28-30 | 18-22 | 13-16 |
| battle | 15.6 / 20.8 / 3.8 | 24.3 | 16-17 | 12-13 | 9-11 |

GX instructions per frame in gor_01 (est.): map ~3.5 M -> 0.16 M; characters ~1.5 M -> 0.06 M; rest ~0.9 M -> 0.8 M. Game logic (7-10 ms gor_01, ~12 ms pik_00) becomes the largest part of core 0.

## Migration

| # | Switch | Work |
|---|---|---|
| 0 | `gxown` | attribution census: tag the running draw callback class in `dispDraw` (map / anim / npc / effect / 2D / other); count GX events, list calls, primitives, vertices and CPU cost per class per scene; name the source of pik_00's 1,155 primitives. Fallback target: below a threshold (e.g. <10% of today's GX CPU per scene); any class above it gets its own native path |
| 1 | `nmap=1/2` | display-list map parts, COPY mode, on K; verify runs the GX path into a side buffer and compares register file + GX shadow per object |
| 2 | `nmapjob` | bake on core-2 jobs at map load; lit and non-display-list objects |
| 3 | `nanim=1/2` | static topology + gather + material memo; fallbacks for paper/pera, custom GX funcs, offscreen poses, bbox |
| 4 | decide | measure the GX remainder; small: keep on core 0 and retire the record ring; else gxsplit for the remainder; consider record-once-replay for static fallback work |
| 5 | `nspr` | fonts, icons, windows |
| 6 | CALL mode, QTM | after the console probes |

## Step 0: `gxown` census (built 2026-11-28, not yet measured)

Switch `gxown=N` (measuring, default 0; `port3ds/game/gx/gx_own.c`, `port3ds/include/port3ds/gxown.h`). Needs `gxthread=0` (off otherwise, with a warning), so run it on layout K: `gxone=1 gxchunk=1 gximmfl=1 gxthread=0`; every GX call's CPU then runs inside the game's call.

- **Owner**: the dispDraw callback running (`src/driver/dispdrv.c`, TARGET_PORT: `gx_own_enter`/`gx_own_leave` around `entry->callback`; a 256-slot table keyed by the callback address, slot = hash of the address, stable for one ELF); outside a callback, the GX call's return address (64-slot table). Row kinds in the log: `c` callback slot, `r` return address outside dispDraw, `g` between a callback's end and the next GX call (dispDraw's per-entry blend set-up lands in `r` rows of `dispDraw`), `o` a full table.
- **Counted per owner** (raw sums over the N frames): `calls` (callback invocations), `set` (setter calls), `chg` (state version steps after them = changed state), `tex` (GXLoadTexObj/GXLoadTlut), `mtx` (pos/nrm/tex matrix loads), `list` (GXCallDisplayList) split `lgeo` (holds primitives) / `lstate` (state only) / `fused` (gxsdl took its state run), `prim`/`vtx`/`slot` (immediate primitives, vertices, pipe slots), `lprim`/`lvtx` (primitives decoded inside lists; a gxdlcache hit decodes none), `copy` (GXCopyTex/GXCopyDisp), `get` (getters), `bbox`, `fence` (draw sync, GXDrawDone, GXPixModeSync, GXPeekARGB), `dsh`/`dcpu` (draws emitted on the shader / CPU path), `flw` (frame-list words), and per callback slot its CPU ticks (two `plat_ticks` around the callback, nothing else timed; they include the callback's game code).
- **Hooks**: the setters' mode word (`gx_rec_fast.w` gets bit `GX_REC_FAST_OWN`, so the REC macros leave their `w == 0` fast case for the full test, which calls the cold `gx_own_set`); GXLoadTexObj/GXLoadTlut; `gx_call_list` entry/exit (setters and primitives inside a list are the list's, not counted again); GXEnd (with `gx_begin_caller`'s return address, so primitives the game never closed count too); GXCopyTex/GXCopyDisp; the getters' `gx_rec_getter`; bbox and fence calls. Draws, frame-list words and version steps are monotonic counters sampled at each hook: the difference goes to the previous hook's owner. Off: one load and a not-taken branch per hook, the setters' fast path unchanged; the TTYD_RETAIL build compiles the hooks out.
- **Output**: `[GXOWN] fields ...` once, then every N frames `[GXOWN] win <frame> frames <N> ticks <T>` and one `[GXOWN] row <frame> <slot> <kind> <addr> <ticks> <counts...>` per non-empty owner.
- `gxownmode=2` (verify): a `[GXOWN] check` line per window: sampled draws of all rows against `gx_stat_draws`' own difference, enter/leave balance, primitives open across a callback boundary, hooks ignored inside lists; `ok` or `BAD`.
- `gxownskip=S` (ablation, default -1): the callback in slot S is not called. GX ms of an owner = core-0 busy of run A minus run B at the same vblank count. Run B loses that owner's image and whatever else its callback does, so it is a measurement run only.
- Report: `tools/port3ds/gxown_report.py --log build/azahar-last/game_log.txt --elf build/3ds/game/ttyd.elf --from 1141 --gx-ms <scene's GX ms> [--md out.md]` (addr2line on the ELF of the build that ran; without line info it finds the function's file in src/). Groups by file into map; characters by caller (npc, mario, party, mobj, item, battle unit, anim direct); effects by file; shadows; window; fonts; icons; battle UI; fades/bg/env; camera; dispdrv; other. Flags rows and subsystems above 3% of the GX time (`--gx-ms`, else the sum of callback ms) or 1,000 events per frame (setters + lists + primitives + copies + getters + bbox + fences). `--ablate-a A.log --ablate-b B.log --from 1141` prints A - B from the `gxthread` busy lines. `--selftest` checks the parser and grouping.

Measurement runs (release CIA, `tools/port3ds/build.sh`; one Azahar run each; `L` = `gxone=1 gxchunk=1 gximmfl=1 gxthread=0 gxown=60 gxthreadstats=60`):

| Scene | Switches |
|---|---|
| gor_01 | `map=gor_01 story=30 L` |
| pik_00 | `map=pik_00 story=30 L` |
| usu_00 | `map=usu_00 story=30 L` |
| battle | `map=gon_02 story=30 battle=1 btlauto=perfect L` |
| pause menu | `map=gor_01 story=30 padscript=wait*700,start*3 L` |
| effects battle | the battle row, windows during `btlauto=perfect`'s attacks (frames 1141-1501) |

Each: `run_azahar.py --build build/3ds/game/ttyd.cia --frames 1501 --switches "<scene> L"`, then `gxown_report.py --log build/azahar-last/game_log.txt --elf build/3ds/game/ttyd.elf --from 1141 --gx-ms <ms> --md build/gxown/<scene>.md` (copy `game_log.txt` away first). One gor_01 run with `gxownmode=2` (every check line `ok`). Ablation for each flagged callback slot S: the same run with `gxownskip=S` against the run without, `--ablate-a/--ablate-b`. Cost check: gor_01 K without `gxown` against the base build (core-0 busy equal within noise; the switch is off).

## Reuse

Reused: gxone intern tables and `pica_enc.c` encoders, the chunk store and frame-list writer, `oh_state_one`, the stream builder and layout blocks, `gx.v.pica`, `vsh_const` row maths, the light block, `pica_model`/`gxfldig`/gxchunk=2 verify, gxsdlx's delta builder, gximmfl (effects), the texture tier, `texdt`, `plat_job`, memplace placements, mapdispjob's outcome table.

Fallback-only from here (stop optimising): the gx_rec ring, dedup, gxrecfuse/gxreclgroup/gxsdl, batch forming and `bat_open` validation, route/group keys for map and character draws; most of gxbopen/gxlcall/gxrows/gxtexkey's gain goes away with `nmap`.

## Owner decisions (2026-11-28)

- Identity for `nanim`/`nspr`: pass = GPU register file equal except buffer addresses and index counts, decoded triangle lists bit-equal, determ shots byte-identical.
- First frames after a load: native items use the shader path from frame 1 (no K=30 hysteresis); the first ~30 frames after a load may differ, identical afterwards.

## Fallback coverage (addendum, est.)

Estimated GX CPU share by subsystem (K layout; baseline GX CPU gor_01 ~26.6 ms, pik_00 ~31, usu_00 ~23, battle ~17):

| Subsystem | gor_01 | pik_00 | usu_00 | battle |
|---|---|---|---|---|
| Map | 62% | 47% | ~60% | 47% |
| Characters (animdrv via npc/mobj/item/mario/party/battle units) | 23% | ~40% | 26% | 30% |
| Everything else (effects, shadows, windows/HUD/fonts/icons, battle UI, fades, bg, env, camera) | 15% | 13% | 14% | 23% |

usu_00's map is mostly lit / non-display-list parts (`mapSetMaterial` every frame), so `nmap` stage 2 (lit and non-DL parts) follows stage 1 directly.

Residual fallback share after each step (est.): `nmap` stage 1: 38% / 53% / ~95% / 53%; stage 2: 38% / 53% / 40% / 53%; `nanim`: 15% / 13% / 14% / 23%; shadows + `nspr` + battle UI: 6-12%; trace replay on the rest: 2-5%.

Target: fallback GX CPU <= 10% of today's GX CPU in every census scene and <= 3,000 GX events per frame. Any subsystem above 3% of today's GX time (~0.8 ms) or 1,000 events per frame gets its own native path. The census reruns after every step; fallback-reason counters must explain every native-eligible item sent to GX.

Making the fallback non-interpreting: trace replay per owner (record the event sequence between draw boundaries once; next frame each call is one compare against the trace's next member, and a full match takes the stored class ids, route and plan; mismatch drops to the interpreter and re-records; verify runs both), static fallback lists stay retained (ListObj + chunk), constant-argument setters fold to compare + store with gxfifo. Only immediate vertex conversion remains.

Revised order: 0 `gxown` census -> 1 `nmap` stage 1 -> 2 `nmap` stage 2 (lit/non-DL) -> 3 `nanim` -> 4 shadows / `nspr` / battle UI per the threshold -> 5 trace replay for the fallback -> 6 bake jobs, CALL mode, QTM.

## `nmap` stages 1 and 2 as built (2026-11-28, branch wip/nmap)

Switch `nmap` (default 0; 2 verify; `nmapkb=N` arena budget, default 1024). On only with `gxone=1`, `gxchunk` 1 or 2, `gxthread=0`, `gxcache` + `gxbatch` on and `gxstatededup=0`; otherwise one `nmap=N: off (...)` line. Files: `port3ds/include/port3ds/gx_ret.h` (game-agnostic API), `port3ds/game/gx/gx_ret.c`, `port3ds/game/gx/gx_ret_delta.h` (pure delta code), `gx_pipe.c` (`gx_pipe_state_list`), `gx_dlcache.c` (`gx_dlcache_open_tok`, `gx_dlcache_run_lists`), `gx_rec.c` (log line), `src/driver/mapdrv.c` (glue, all under `TARGET_PORT`; the GameCube-visible text is unchanged: checked by stripping the `TARGET_PORT` blocks from the old and new file and comparing), `tools/port3ds/gx_ret_test/` (host test).

- **State delta (`gx_ret_bake_state`).** The part's GX calls run twice on scratch copies of `gx` filled with 0x00 and 0xA5. A byte is written when it left its pattern in either run; a written byte whose two results differ was computed from state the calls do not write, and the bake is refused (`bake dependent`). The delta is runs of (mask, value) words; the version word is never in it. The side effects the setters made in the two runs (dirty bits, `gx_vtx_version`, `gx_xf_version`, `gx_vdesc_ver[0]`) are kept with it. `gx` is restored afterwards with a newer version (versions only go forward). Applying (`gx_ret_apply`): per word `(old & ~mask) | value`, stored only when it differs; when any word changed, `gx.version++` and the kept side effects once (a superset of what the calls make: every consumer keyed on a version or dirty bit looks at the content again). So later GX draws and `GXGet*` see the state the GX path leaves, by construction; `nmap=2` checks it.
- **Mesh (`gx_ret_draw_mesh`).** The part's packed lists are drawn once by the GX path; if they then form the open gxbatch batch exactly (all members called), its index is kept. From then on `gx_dlcache_run_lists` closes the open batch, opens this one with every one of `bat_open`'s checks (epochs, memory trust, vertex state, route decision, `gx_draw_batch_begin`), marks all members called and closes it at once: `bat_close` draws the gxchunk chunk (COPY mode) as the list calls would; nothing records words between a batch's last member and its close, so the draws keep their place. Any check that fails draws the lists by GX and learns again (`mesh miss`).
- **Stage 1 (display-list parts).** Baked per part: `mapSetPolygonVtxDesc` + the material display list `makeDisplayList` recorded (its state calls replayed without the display-list cache, `gx_pipe_state_list`; a primitive in it refuses the bake). Per frame: `mapSetTextureMatrix` and `mapSetMaterialLastStageBlend` (KCOLOR0) through the game's functions, the delta, the batch.
- **Stage 2 (lit and non-display-list parts, ver1.02 files).** `mapSetMaterial` is split under `TARGET_PORT` into `mapSetLight` + `mapSetMaterialL(obj, mat, lights, count, lightsOnly)` (the game's code, moved, not rewritten; `mapSetMaterialTev` is called as before). Per frame: `mapSetLight` (once, as before), the key (light count, each light and its flags, ambient colour, material colour, object flags), on a key hit `mapSetMaterialL(..., TRUE)` loads the light objects through the game's loop, then the material delta (baked from `mapSetMaterialL` with the light objects left out) and the mesh delta (`GXSetCullMode` + `mapSetPolygonVtxDesc`), then the batch. A key change draws by GX and bakes again (at most 4 bakes per part, then `churn`: GX for good). Parts with per-frame or other-driver inputs stay on GX (`dyn`): object flags char/projected/depth shadow, highlight, charge shine, TEV callback, and TEV modes 8 (retrace colour) and 9 (queen scroll, whose static would advance in a bake); checked at the build and every frame.
- **Build and free.** An object's parts are built on its first draw (lazily, so bake cost spreads over frames); slots per (map work, entry) are dropped when `makeDisplayList` runs for the entry (all its three call sites), in `mapUnLoad` and `bmapUnLoad`, and when the entry's objects or display-list buffer change.
- **GX path kept for:** a display list being recorded (`dlrec`), the bounding box armed (`bbox`; covers `mapDispMapObj_off`), refused bakes (`bake`), parts outside 1..8 (`kind`), pre-1.02 meshes (`format`), `dyn`, `key`, `churn`. Each is counted per part in the `nmap N frames:` line (with `gxthreadstats=N`).
- **`nmap=2`.** Per baked part: the state before, the native state (lights loop + deltas), the state put back, the GX path's calls (kept: the picture is the reference), the two GX states compared byte for byte except the version (`nmap verify: state checks N differ 0`; the first 16 differences logged with the part and byte); the mesh is drawn by its list calls and the batch they formed compared with the learned one (`batch checks N differ 0`). The PICA words of the native mesh path are those of the batch path; `gxchunk=2` with `nmap=1` compares them with the per-draw words.

Not done from the plan (stage 1b, next): per-part precomputed class ids (5 PIX blend variants x 2 fog) handed to the back end without `build_one`'s content interning; clip rows written from the part without the uniform-block path; texture rows skipped when identity (the game's `mapSetTextureMatrix` still runs); building at load instead of on first draw; "shader path from frame 1" (a native part follows its batch's route decision; until decided `bat_open` fails and the lists go by GX, counted as `mesh miss`); a register-file compare of the native mesh path against the GX list path at every draw (the batch is the same object both ways; `determ_ab` / `gw_diff` are the gate).

## Step 3 as built: `nanim` (2026-11-28, code only; not run)

Switch `nanim` (default 0; 2 verify). Needs `gximmfl` (so `gxone=1`, `gxchunk`, gxthread=0); otherwise it logs a warning and stays off. Files: `src/driver/animdrv.c` (TARGET_PORT glue before `renderProc`, hooks in `renderProc`, `animPoseFileRelease`, `animPoseDrawShape`), `port3ds/include/port3ds/nobj.h` (game-agnostic API), `port3ds/game/gx/gx_nobj.c` (draw, verify, counters), `port3ds/game/gx/gx_nobj_bake.c/.h` (bake, platform-free), `gx_draw.c` (`gx_draw_indexed_fl`), `gx_pipe.c` (`gx_pipe_native_begin`), `tools/port3ds/nanim_test/` (host test).

- **Boundary.** Lower than the table above: the game's material code (`mapSetMaterialLight/Tev/LastStageBlend/Fog`, `animSetMaterial_Texture`, paper texture changes), the matrices and the vertex description and arrays (`GXSetVtxDesc/AttrFmt/Array`) stay GX calls; only the per-vertex index writes (`GXBegin` + `GXPosition1x16`... per fan vertex) and the per-fan conversion go. So every state class id, uniform block and light block is the one the GX path builds, and the draw differs only in its vertex and index addresses and counts.
- **Bake** (first draw of each `AnimPoseShapeDraw`, kept per `wp->files` slot until `animPoseFileRelease` frees the file; the slot is also rebuilt when its FileEntry, size or shape count changes): the draw's fans read from `posIndex/nrmIndex/clr0Index/texIndex` exactly as renderProc sends them (low 16 bits of each entry; TEX0 = `texArrayIds[texCount-1]`), deduplicated into unique (pos, nrm, clr0, tex...) tuples (power-of-two hash, masks only) and one u16 triangle list in emit_tris' order and winding. Refused (counted `bake`, drawn by GX, not tried again): more than 3 texture coordinates (not shader-eligible anyway), more than 4096 unique vertices, 32768 sent vertices or 49152 indices, no memory.
- **Per frame** (`nobj_draw` -> `gx_draw_indexed_fl`, gx_draw_imm_fl's flow): pipe readied as GXBegin does, batch flush, state, the same eligibility bits (uniform parts + the vertex plan's), one `gx_vsh_route` call for the mesh (the first call of a pass group decides its path for the frame, so a later GX fallback in the group agrees), the unique vertices widened to pipe slots and converted from the current arrays through the same plan into the immediate ring, `plat_gpu_imm_begin`, indices + ring offset written into the record's index arena, `plat_gpu_imm_end`. One draw per shape draw in place of `drawCallCount` primitives.
- **Static / dynamic streams: not split.** Every attribute is converted per frame into the ring (positions and normals change every frame; colours and texture coordinates are converted again). Audit: `clr0VtxBuffer` and `texVtxBuffer` are written only by filemgr's pointer relocation (`src/manager/filemgr.c` 111/121/207/217/310/320/394/404); their contents never change after load, so a static colour/texcoord stream would be valid. It needs a second attribute buffer in the back end's layout (the vsh layout word is one interleaved buffer); left for a later step, with the per-vertex gather then dropping from ~9 to 6 words.
- **TEV memo: not built.** `mapSetMaterialTev(texCount, drawMode, flags, mtx)` also reads the modeling matrix (shadow, projection and depth texture matrices: mapdrv.c ~3380-3500) and the scroll state (`scrl_uv`, texture matrices 0x1E/0x21), so a memo keyed by its four inputs plus the blend flags would replay stale texture matrices. The GX calls it makes stay (compare + store under gxdirty, interned by gxone). Owner question: extend the key (which matrix-dependent branches can a character take) or keep it.
- **Fallbacks** (counted per reason in the `nobj frame N:` line of `gxthreadstats=N`): paper (`typeFlags`, PERA, TEX_OVERLAY, pose data not the pose's file), gxfunc (`gxCallback` set), drawshape (inside `animPoseDrawShape`), offscreen (current camera OFFSCREEN, OFFSCREEN2 or SHADOW), bake, pipe (no gximmfl, display list recording or caching, record ring on), old (bounding box armed, dump, matrix indices, gxvsh off), cpu (not shader-eligible, or the group's path is the CPU this frame), verify.
- **First frames.** The route call is the GX path's (K-frame hysteresis), so with `gximmnow=0` a group goes native only once its record is decided; run with `gximmnow=1` for the owner's "shader path from frame 1".
- **`nanim=2`.** Per shape draw: the bake's mesh and the GX path's fans (rebuilt from the file's tables now) both converted from the current arrays through the same plan; the GX triangle list (emit_tris per fan) and the baked one compared corner by corner (every converted byte: position, slots, normal, colour) and the attribute-to-slot map; then the draw goes through GX (the picture is the reference). Lines: `nobj verify: ... triangle vertices differ` (at most 8), totals in the nobj line. The register-file part of the identity rule is by construction (same blocks and ids; the frame-list words of the native draws go through `plat_gpu_imm_end`, which `gximmfl=2` already compares against the per-draw path through `pica_model`); a GX-vs-native register-file compare in a side buffer is not built.
- **Host test.** `tools/port3ds/nanim_test/build.sh && build/nanim_test/nanim_test`: decodes both draws to ordered triangle lists over synthetic attribute arrays: fan sets like character shape draws (3-6 slots, shared corners, seams, degenerate fans, long fans), strips, triangles, quads, and the refusals. All pass.

### Paper poses (2026-12-02, switch `npaper=1`)

The `nobj paperwhy` line splits the paper fallback by test (type, pera, overlay, data). In gor_01 every refused draw (158-173 a frame) had only the PERA (paper-turn) flag: the type flag, the overlay flag and the pose-data test never fired. PERA changes the modeling matrix (CPU side, loaded as GX state before the draw), not the arrays, so `npaper=1` lets those draws take the native route unchanged: no per-draw uniform or extra mesh was needed. Type and overlay poses still fall back (not seen in gor_01; their texture state is the game's GX calls and would work the same way, not measured).

## Step 5 as built: `nspr` sprite runs (2026-11-30, branch nspr)

Switch `nspr` (default 0; 2 verify). Needs `gxthread=0` (else one `nspr=N: off` warning); works on the defaults (D) and on K/I.
Files: `port3ds/game/gx/gx_nspr_run.h` (the run rule, platform-free), `gx_pipe.c` (`GXEnd` / `GXBegin` / `gx_end_open_primitive` /
`run_pending_raw` hooks, `nspr_add`, `nspr_flush`), `gx_nspr.c` (switch, counters, verify, log), one-line flushes in
`gx_ret.c` (bake) and `gx_own.c` (callback boundaries), `tools/port3ds/nspr_test/` (host test). No `src/` change.

- **Boundary: GX, not the call sites.** The census (below) shows the 2D cost is per sprite: every icon, window piece and most
  glyphs load their own position matrix and texture before their quad (`iconGX`, `windowDispGX_*`, `FontDrawMessageMtx`,
  `FontDrawString*`, `FontDrawCode`). The identity rule (decoded triangle lists bit-equal, determ pixels identical) forbids
  folding those matrices into the vertices, so a call-site sprite path cannot draw more than one such sprite per draw either;
  it would only re-type the call sites. What can merge is sprites with no GX call between them; that is detected at the GX
  layer for every caller at once, game-agnostic (portability rule).
- **Run.** A `GX_QUADS` primitive of 4 vertices (game thread, no record ring, no display list recording or caching, direct
  attributes only, writes exactly 4 whole vertices of its format) is not drawn at its `GXEnd`: its pipe writes are copied to
  the run and `gx_prim_open` stays 1, so the next GX call (every setter, matrix and texture load, list call, copy, fence,
  getter-free path that closes an open primitive, nmap/nanim native draws, raw pipe commands) draws the run first, exactly as
  it closes a primitive the game never ended. The next sprite's `GXBegin` does not end the run; it joins when it has the same
  vertex format, the same `GXBegin` caller (the route keys its record by caller) and the same write count, up to 256 sprites.
- **Draw.** The run is one `GX_QUADS` primitive of 4 x q vertices through `draw_from_reader` (gximmdirect / gximmfl / CPU /
  old path as for any immediate primitive): one route call, one conversion, one draw of 6 x q indices in the order the
  separate draws emit them. State is the game's own setters' result: later GX draws and `GXGet*` read what they read before.
- **Fallbacks counted** (`nspr frame N:` line with `gxthreadstats=N`): runs ended by `state` (a GX call), `prim` (another
  primitive), `fmt`, `caller`, `slots`, `full`, `raw`; sprites drawn alone because of `rec`, `dlrec`, `index`, `big` (over 128
  writes), `slots` (not 4 whole vertices). `nspr caller <addr>:` lines give sprites and draws per `GXBegin` caller.
- **`nspr=2`.** Per run: the GX state words (version, matrix version, vertex version, dirty bits, vertex-description version)
  equal those at the run's start; the run converted at once and its sprites converted one by one give the same bytes and
  attribute slots; the run's triangle list and the sprites' lists, decoded corner by corner, are equal. The sprites are then
  drawn one by one (the GX path draws the picture). `nspr verify:` warnings (at most 8) and totals in the nspr line.
- **Host test.** `tools/port3ds/nspr_test/build.sh && build/nspr_test/nspr_test`: random GX event streams through the GX path
  model and the run model, triangle streams compared corner by corner and state epoch by state epoch; the rule's edges.
- **Measured (Azahar, dev build, 2026-11-30).** `nspr=2` in gor_01, pik_00 and a battle (gon_02): `differ 0`, `state 0`. `nspr=1` determ (gor_01, pik_00, 6 shots each) identical to `nspr=0`. In these scenes the runs are all of 1 sprite (`longest 1`, every run ended by `state`): about 30 sprites per frame, each with its own matrix or texture load, so no draw is saved and GX ms and batch counts are equal to `nspr=0`. The switch is correct but gives nothing here; the console A/B (scene `pause`, text-heavy) decides.
- **Pause menu (gor_01, `padscript=wait*700,start*3`, `nspr=2`, 1021 frames).** Per frame 286 sprites in 251 draws (49 in runs of 2+, longest 4); runs ended by state 250, caller 1; verify checks 94383, differ 0, state 0. So merging happens in text-heavy screens, about 12 % fewer draws. `determ` of the pause scene (`nspr=0` against 1) gave no shots in three tries (timeouts at 150 to 280 s, shots 720 to 905), so identity there rests on the `nspr=2` verify only. A scene with `mash=30` in aaa_00 showed no dialogue sprites (29 per frame, longest 1).
