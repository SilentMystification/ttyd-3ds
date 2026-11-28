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
