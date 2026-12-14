# Reference study: Melee New 3DS port (2gifts/melee-3ds, branch `3ds`)

Written 2026-12-03. Research only. Source: shallow clone read as data (nothing built or run). Paths below are relative to
`native-3ds/port/` in that repo. Line numbers are from the cloned commit. "est." and "guess" mark my own estimates; the repo
contains no measured ms figures (only counters that log), so no melee timing is quoted as fact.

What the project claims (`native-3ds/docs/PORT_STATUS.md:9`): 1v1 at 60 fps on most stages, 3D on; 4-fighter large stages
hold 30 fps; a few single-player team stages drop to the teens/20s. Only the New 3DS (small) is physically tested. Effects,
materials and shadows are "simplified or approximate" (`PORT_STATUS.md:15`). Game logic runs at full speed almost everywhere.

## 1. Short summary

Melee's architecture is the same as ours in the large: engine thread records GX calls into a ring, a translator thread on
core 2 replays them and builds the PICA lists. The gain does not come from the thread layout. It comes from
(a) caching decoded display-list geometry as immutable PICA vertex buffers and re-submitting them with only uniforms changing,
(b) moving all shading (lighting, the whole TEV algebra, skinning) into one vertex shader, so the fragment stage is one
texenv and the per-draw PICA state is tiny, (c) strong redundancy filtering of every PICA state/uniform write,
(d) culling cached chunks on the CPU before any GPU work, (e) starting the GPU on a command-list prefix while core 2 is still
translating, (f) a 320x240 render area for 4:3 content, (g) an AUTO 60/30 governor as the safety net.

## 2. Evidence by question

### Q1. GX to PICA: when and how

- Recording: every public GX call is a generated recorder that writes a record (op<<24 | words) into a 4 MiB word ring
  (`engine/gx_fifo.c:35`, generator output `engine/gx_fifo_ops.h`, ops list at :4-89, recorders from :336). Matrices,
  tex/light/TLUT objects are copied into the record. Immediate vertex data (`GXPosition` etc.) are appended as byte-stream
  records of up to 1 KiB (`gx_fifo.c:39,115`).
- Display lists are NOT copied: `GXCallDisplayList` records (pointer, size) (`gx_fifo.c:187-194`). Only a list that the CPU
  rewrote and flushed in the last 2 frames (`recent_flush`, :175-180) is copied inline (<=64 KiB) so it cannot race.
- Translation: on core 2 the translator replays records through the original GX implementation `gxr_*` (`gx_fifo.c:252-270`),
  which keeps a plain C GX state shadow (`engine/gx.c` setters, e.g. :1457-1481 are 1-line stores). There is no
  GX-state-to-PICA-words step per setter. PICA state is applied lazily at draw time in `native_submit`
  (`3ds/renderer.c:1194-1435`).
- Display-list decode runs once, then it is cached: `call_display_list` (`gx.c:1408`) builds a `GeometryKey` (vertex fields,
  stride, texgen config, raw-uv flag, texture matrices unless raw) and looks up `(list address, bytes, key)` in a set-associative
  cache (`geometry_find`, `gx.c:471-489`). A hit replays prebuilt chunks (`GeometryChunk`: count, indices, id, points, bounds) via
  `submit_geometry` (`gx.c:1441-1446`). Validity of a hit = every source array range (list bytes and the indexed ranges of
  each vertex array) is still equal; `GeometrySource` keeps a copy and a write clock, with page write tracking
  (`mp_gx_cache_range`, `gx.c:170-183`; `GXInvalidateVtxCache` bumps an epoch at :538-549). Capacity 6 or 12 MiB of decoded
  geometry depending on heap (`3ds/game.c:384-386`).
- Second cache on the renderer side: `NativeGeometry` (`renderer.c:281-283`, 2048 entries, 4 MiB budget, LRU; lookup
  `native_geometry_get` :706-736) keyed by `geometry_id`. On a miss it `linearAlloc`s one block, converts the vertices
  (`convert_vertices`), byte-swaps the index array once, flushes the cache range once (`mp_cache_flush`, :731). A hit gives
  a pointer into permanent linear memory: zero per-frame vertex work. Matrix palette use mask is computed once per geometry
  (`vertex_matrix_mask`, :636-642).
- Streaming path for non-cached draws: shared linear arrays `vertices`/`indices` (16384 vertices, `renderer.c:426`,
  allocated at :1108), flushed in batches (`flush_dynamic`).
- Immediate-mode merging: consecutive GXBegin primitives with identical remaining state are merged into one native draw of up to
  64 vertices (`gx.c:697-714`, `MERGE_VERTICES`), because particles/HUD quads arrive 4-6 vertices at a time.
- Vertex format: one fixed layout of floats, `MPGPUVertex {pos[4], color[4], uv[2], normal[4]}` (`engine/gpu_vertex.h:5`), 4 attribute
  loaders GPU_FLOAT (`renderer.c:437`), normal.w carries the matrix-palette row index (negative = CPU-transformed vertex). No
  compression; conversion happens once at cache fill, never per frame.
- Per-draw state cost: `raster_state` caches cull/scissor/texenv/depth/blend/alpha and skips the citro3d call when unchanged
  (`renderer.c:396-397,1216,1234,1355,1378,1380`).
- Uniforms: `upload_gpu_uniforms` (`3ds/uniform_upload.h:75-112`) uploads per-row only when the row differs from a cached
  copy (`upload_uniform_row`, :9-37), only palette rows used by the geometry (mask), and only the rows needed for the
  chosen shader route (flat / unlit / full). The material colour goes through a fixed vertex attribute (`C3D_FixedAttribSet(4..)`,
  :39-46), not a uniform. The route is selected by two bool uniforms (`renderer.c:1266-1292`). A link-time wrap of
  `C3D_UpdateUniforms` skips the citro3d dirty scan when nothing is dirty (`3ds/uniform_dispatch.c:32-51`).
- Command list: built by citro3d inside the frame (`C3D_FrameBegin/End`); no list reuse via CALL/JUMP and no memcpy of prebuilt
  command blocks (guess from absence; I found no such code). Each draw rebuilds its few state words through citro3d.
  `GX_ProcessCommandList` is wrapped to flush by the kernel call `svcFlushProcessDataCache` (SVC 0x54) instead of a GSP service
  request (`3ds/command_cache.c:13-32`).

### Q2. Threads and cores

- Core 0: engine thread (game logic, GX recording, audio poll), `melee.rsf` `IdealProcessor: 0`, `AffinityMask: 1`,
  `CpuSpeed: 804MHz`, `EnableL2Cache: true`, `CanAccessCore2: true`, `SystemModeExt: 124MB`.
- Core 2: `mp_gx_thread_create` makes the translator with affinity 2, 256 KiB stack (`3ds/gx_thread.c:55-69`). It also renders
  inline (all citro3d calls happen on this thread). A separate CPU render worker (`3ds/render_worker.c`) is used only if the
  translator is absent; when the translator exists the worker "runs inline" (`render_worker.c:184-198`). The comment records the
  measurement: the renderer ran about 7x slower on the system core 1 (80% time limit) and sharing core 0 cost 41-55 ms per
  Rainbow Cruise frame; the translator used 12-15 ms of core 2 (`render_worker.c:186-191`).
- Core 1 (system core) is not used for rendering. Core 3 is not used (guess: not available to apps).
- Feed/sync: single-producer single-consumer ring with monotonic word indices. Producer publishes every 512 words or when
  a display list is called (`gx_fifo.c:37,111-113,193`); consumer releases space every 4096 words (`CONSUME_BATCH`, :38,305).
  Consumer spins 16384 iterations on core 2 before sleeping (never on core 0) and sleeps only after declaring itself asleep, so
  the producer issues a kernel signal only for a declared sleeper (`gx_fifo.c:287-300`, `gx_thread.c:13`).
- Frame boundary: `GXSetDrawDone` records FRAME_END and returns (`gx_fifo.c:236-248`); the translator sets `frames_done`
  when it replays FRAME_END (`:256-260`); the engine delivers the draw-done callback from its own poll (`mp_gx_poll`, :211-215).
  `GXWaitDrawDone` blocks until frames_done == frames_recorded (`:216-220`). Pipeline depth is as the original game allows
  (HSD waits for the previous frame's draw-done token): "rendering of frame N overlaps simulation of frame N+1"
  (`gx_fifo.c:5-8`).
- HOME Menu: an apt hook drains recorded frames before suspend (`gx_thread.c:32-54`).
- Early GPU start: `submit_early_prefix` (`renderer.c:689-703`, `3ds/early_queue.c`): when the command buffer grows past a
  threshold (`gpu_early_queue_bytes`, valid range 256 to 262144 bytes, default not located) core 2 calls `C3D_FrameSplit` and
  starts or appends to the GX command queue, while it keeps translating. Eight queue entries are kept in reserve; resources
  used are pinned to the frame number until the final fence. Gate: `early_queue.c:41`.
- Render frame begin does not wait for VBlank: `C3D_FrameBegin(0)` (`renderer.c:1110-1124`, comment at :1112-1114: waiting
  for a second VBlank would quantize a late frame to 30/20/15).

### Q3. Memory

- Textures: decoded on core 2 into linear FCRAM `C3D_Tex`, budget 16 MiB (`renderer.c:346`), hashed lookup (`texture_index.h`, bucket
  `mp_texture_bucket`), LRU. 16-bit compaction: RGB5A3/CMPR/paletted-RGB5A3 become RGB565 (opaque) or RGBA5551 (binary alpha), else
  RGBA8 (`3ds/texture_compact.h:1-40`). Mip chains generated for world/stage textures only (`gx.c:671-674`).
- VRAM promotion of hot textures exists (`3ds/texture_vram.h`) but is compiled OFF on hardware:
  `#define texture_vram_disable 1` with the note "update 26 hung the GPU on a queued transfer after ~1700 promotions/releases, with
  textures corrupted across stages" (`texture_vram.h:30-33`). So the shipped port samples textures from FCRAM. (Contrast: ours
  are in VRAM/QTM. Their result says FCRAM sampling does not by itself block 60 in 1v1, but with a 320x240 target; guess.)
- Render targets (VRAM): mono 240x400 RGBA8 + D24S8 (`renderer.c:1057`), stereo 240x800 RGBA8 + D24S8 shared by two eye views
  (`:160,166-168`). Reserved at start before promotion can fragment VRAM (`:1105-1107`). Viewport width 320 (4:3 content centered
  in the 400 wide screen) or 400 for wide UI (`renderer.c:322-326,1146,1207`): 320x240 = 76,800 pixels against 400x240 = 96,000.
- EFB copies: GPU-resident textures (16 slots, `renderer.c:354-363`): image stays in VRAM, main memory gets a 4-word tag; a CPU
  write retires it. Uses `C3D_SyncDisplayTransfer`/`C3D_SyncTextureCopy` (:1534-1536,1642); CPU read-back path exists with
  RGB565 conversion (`efb_rgb565.h`) and an optional discard of unused copies (`efb_discard_disable=1` in the smoke build).
- Vertex data and indices: linear heap (`linearAlloc`), cache range flushed once per allocation. Command list: citro3d default
  buffer (`C3D_DEFAULT_CMDBUF_SIZE`, `main.c:102`, the game's own init is in `game.c`; not confirmed there), split by the early queue.

### Q4. TEV, lighting, fog, shadows

- TEV is not mapped stage-by-stage to PICA combiners. `engine/gx_shade.h` compiles a whole GX TEV chain at material time into
  an affine plan `out = c + x*ras0.rgb + a*ras0.a + y*ras1.rgb + b*ras1.a` (+ optional final clamp) per channel
  (`MPShadeValue`, `mp_shade_compile_channels`, `gx_shade.h:9-91`). Variable products, intermediate clamps that cannot be
  deferred, and comparisons of non-constants fail `valid` and go to a CPU shading fallback (`gx.c:150-163`, counters by
  reason: no plan, lit alpha, >4 lights, spot, etc.). Plans are cached in a 256-entry `shade_cache` keyed by stages, colours,
  konst colours (`gx.c:93-99`). The plan goes to the vertex shader as 5 uniform rows `shade[0..4]` and `finalclamp`
  (`gx.c:1022-1030`, `3ds/vertex.v.pica:288-300`).
- The PICA fragment stage is then one texenv: `PRIMARY_COLOR` replace, or `TEXTURE0 * PRIMARY_COLOR` for RGB, for alpha, or an
  intensity variant (`renderer.c:1355-1362`). Special layered/shield/refraction materials use up to 3 texenv stages with two
  textures (`renderer.c:1320-1354`); a second texture unit is bound only then.
- Lighting: per-vertex in the vertex shader, up to 4 lights, point/spot attenuation, diffuse function select (none/sign/clamp),
  channel 0 and 1, ambient, material (`vertex.v.pica:14-300`; shader is generated by `tools/generate_vertex_shader.py`). No
  fragment lighting, no LUTs. Three entry routes: `flat_vertex` (constant colour), `unlit_vertex` (affine plan only),
  `full_vertex` (lighting); the route is chosen per draw by two bool uniforms.
- Skinning: 10-matrix palette (30 rows of pos, 30 of normal) in vertex uniforms, row index in `normal.w`
  (`gpu_vertex.h:6`, `vertex.v.pica:15-22`); only the used rows are uploaded.
- Texgen: raw UVs are cached; animated texture matrices are applied by the renderer per draw and cached per frame
  (`gx.c:439-458`, `renderer.c:573-585`, `texture_matrix_uv`), so animated UV does not invalidate the geometry cache.
- Alpha compare: simple cases map to PICA alpha test; two-comparison predicates use the stencil plane with 2-3 passes per
  primitive (`renderer.c:1159-1186`, `blend_state.h`, `alpha_test.h`).
- Fog: `GXSetFog` and `GXSetFogRangeAdj` only store parameters (`gx.c:569-571`); I found no renderer use of `fog` (grep of
  renderer.c, display.c: no match). So fog is not rendered (guess: Melee rarely uses it).
- Shadows/refraction: HSD's shadow and refraction passes use EFB capture textures consumed by the GPU in the same frame
  (`renderer.c:1522` comment, `:1712`); no separate shadow-volume path.
- Points/lines: points use a geometry shader (`point.g.pica`), lines are CPU-expanded to quads (`primitive_expand.h`).
- Stereo: per-draw geometry is submitted twice (once per eye with a vertex shift), pairing eyes to reduce viewport/scissor
  switches (`renderer.c:1383-1432`). A geometry-shader single-submit variant (`stereo_reuse`) exists only in the smoke-test
  build (`#ifdef MP_SMOKE_TEST`, :1261-1263,1385-1401), so shipped 3D draws twice.

### Q5. Frame pacing

- The engine holds each rendered frame until `mp_native_frame_interval()` retraces have passed (`gx_fifo.c:221-235`). Interval 1 =
  every game step rendered, interval 2 = 30 fps with the game still at 60 logic steps per second ("game logic runs at full
  speed ... only the number of drawn frames drops", README `Performance to expect`; the engine report covers "two game steps and one
  draw" at 30, `frame_rate.h:54`).
- AUTO governor (`3ds/frame_rate.h`): start 60; drop to 30 when 6 of the last 30 rendered frames missed a VBlank (`span>=2`,
  :43-45); return to 60 only after three consecutive ~2 s reports where engine*0.6, translator and GPU are each under 13 ms
  (:55-56); a drop within 10 s of returning holds 30 until the scene or roster changes (:48). Manual 30/60 on the bottom screen.
- Hardware vblank counter is `C3D_FrameCounter(0)` (`frame_rate.h:21`).

### Q6. Skips and simplifications

- Optional movies skipped (`engine/movie.c`, `PORT_STATUS.md:15`).
- Shadows/materials approximate; unsupported TEV algebra falls to a CPU path (slower, not skipped).
- Fog not rendered (above, guess).
- Textures: RGB5A3/CMPR reduced to 16-bit when alpha is binary; CMPR blended palette entries rounded to 5/6 bits (`texture_compact.h:4-8`).
- Diet scenery (optional): lighter replacement stage files for five stages (README of repo: "prepared Diet scenery helps on its
  five stages"; `native-3ds/README.md:65-76`). This is asset-level reduction, applied to the player's own ISO copy.
- Geometry: off-screen chunks are skipped by CPU bounds test (`gx.c:1441-1446`, `mp_geometry_cull`), and whole lists by an early
  visibility test (`geometry_early_outside`, `gx.c:1417`; reject at :1421-1423).
- Single human player, up to 4 fighters (CPU), no online (`PORT_STATUS.md:12-13`).
- Render area 320x240 for the 4:3 game (above).

## 3. Comparison table

TTYD column from `docs/archive/PORT_3DS_PICA_RENDER_DESIGN.md` sections 0-1 (gxback decodes GX into PICA words on core 2, about 25 ms in
gor_01; GPU about 22 ms; textures in VRAM/QTM; vertex shader entry points; display-list caching with prebuilt chunks).
Gains are my estimates (guess) unless noted.

| technique | melee evidence | TTYD today | worth adopting? (est. gain, effort) |
|---|---|---|---|
| Ring of recorded GX calls, translator thread on core 2 that also renders | `gx_fifo.c`, `gx_thread.c:55-69`, `render_worker.c:184-198` | same shape (`gxback` on core 2) | Already have. Nothing to adopt; their measurement (system core 7x slower than core 2) agrees with our core split |
| Display lists referenced by pointer, copied only if CPU-rewritten in last 2 frames | `gx_fifo.c:175-194` | not checked in detail | Check ours: removes ring copy volume (we have 186 KB / 1,700 events per frame). Gain est. small to medium (core 0), effort low |
| Immutable converted-vertex cache keyed by display list + vertex-format key, validated by write tracking, 6-12 MiB | `gx.c:471-513`, `renderer.c:706-736` | prebuilt chunks exist (display-list caching) | Mostly have. Look at: write-clock validation instead of per-frame compare, and chunk bounds stored with each chunk. Gain unknown, effort medium |
| CPU cull of cached chunks with per-chunk bounds, plus whole-list early reject before any state or PICA work | `gx.c:1417-1423,1441-1446`, `geometry_bounds.h` | not mentioned in design doc 0-2 (map has about 250 chunks, 229 native parts) | Likely yes for map-heavy scenes (gor_01 map parts): skips decode-side and GPU work for off-screen parts. Est. core 2 -1 to -3 ms and GPU -1 to -2 ms in scenes wider than the screen (guess), effort medium |
| TEV chain compiled to an affine plan, evaluated per vertex; fragment stage = 1 texenv (modulate); plan cache 256 entries | `gx_shade.h:9-91`, `gx.c:93-99,1022-1030`, `renderer.c:1355-1362`, `vertex.v.pica:288-300` | TEV mapped to PICA texenv/combiners by state decode (per-draw cost 13 us core 2; GPU 22 ms) | Partial. Fewer fragment stages and fewer texenv writes cut GPU fragment time, but TTYD's materials use multi-texture and blend effects that are not affine (guess). Worth an experiment only for the unlit single-texture class. Est. GPU -1 to -3 ms, effort high |
| Three vertex-shader entry routes (flat / unlit / full) picked by bool uniforms; only the needed uniform rows uploaded | `renderer.c:1266-1292`, `uniform_upload.h:75-112`, `vertex.v.pica:12-13` | vertex shader entry points exist | Have the entry-point part. Row-wise upload filtering with a cache of installed rows (`uniform_upload.h:9-37`) is worth checking against our "uniform rebuild 2.8-3.5 us, rows 3.6 us" per draw (design 1.2). Est. core 2 -1 to -2 ms on 250 draws, effort low to medium |
| Per-state redundancy cache (cull, scissor, texenv, depth, blend, alpha) in front of every PICA write; material colour via fixed attribute | `renderer.c:396-397,1216-1380`, `uniform_upload.h:39-46` | state decode per draw (13 us per draw) | Check ours; fixed-attribute material colour saves a uniform row and does not touch cached vertex buffers. Est. small, effort low |
| Link-time wrap of citro3d uniform update to skip dirty scans | `uniform_dispatch.c:32-51` | we do not use citro3d in the same way (guess, not checked) | Not applicable unless we call citro3d |
| `svcFlushProcessDataCache` (SVC 0x54) instead of GSP flush request for each range and command segment | `command_cache.c:13-32` | unknown | Check ours: if we use the GSP service per flush, the IPC round trip is paid per call. Est. 0.2 to 1 ms (guess), effort low (exheader must allow SVC 0x54) |
| Early GPU start on a command-list prefix (C3D_FrameSplit + queue run/append at 256 B to 256 KiB thresholds) so the GPU runs while core 2 translates the rest | `renderer.c:689-703`, `early_queue.c:35-56` | GPU about 22 ms and gxback about 25 ms; I do not know if the GPU waits for the full list | Yes if we submit only at frame end: overlap can cut the sum toward the max of the two stages. Est. -5 to -10 ms of latency, and throughput only if the two stages are serial in one frame (guess). Effort medium (needs a safe split and resource pinning, see their reserve of 8 queue entries) |
| Merge consecutive immediate primitives with identical state into batches of up to 64 vertices | `gx.c:697-714` | UI is 934 events, 14-33 PICA draws (design 1.1) | Probably have equivalent (`nspr`, `gximmfl`). Low value |
| Skinning with a 10-matrix palette in the vertex shader, upload only used rows | `vertex.v.pica:15-22`, `renderer.c:636-642` | character draws are 53 us each on core 2 | Only relevant if TTYD characters are skinned meshes; TTYD NPCs use `nanim`, so unknown. Low |
| Texgen on raw cached UV, animated matrix applied per draw, cached per frame | `gx.c:439-466`, `renderer.c:573-585` | unknown | Possible if our chunks bake animated UV. Low to medium |
| Textures in linear FCRAM, 16-bit compaction, hash cache, 16 MiB; VRAM promotion OFF because of a GPU hang | `renderer.c:346`, `texture_compact.h`, `texture_vram.h:30-33` | all in VRAM/QTM, `tex16` exists | We are ahead. Their note is a warning: runtime copy queue into VRAM hung after about 1700 promotions. Our static VRAM table avoids this |
| Render area 320x240 (4:3) in 400x240 screen; mono target 240x400 | `renderer.c:322-326,1057,1146` | EFB 608x480 in design 0 ceiling, 400x304 planned (decision 2026-12-03) | Same direction. Their pixel count 76,800; ours planned 400x304 = 121,600 (1.58x). Check if TTYD's 4:3 content needs full 400 width, or whether a 320 wide viewport for 4:3 maps works. Est. GPU -20 percent fill if 320x240 usable (guess), effort low |
| GPU-resident EFB copies tagged in main memory; RGB565 CPU read-back with discard | `renderer.c:354-363,1534-1536,1642,1742-1748` | unknown | Have a different mechanism; not evaluated |
| Frame pace: no VBlank wait inside the frame begin; AUTO governor 60/30 (6 of 30 missed, return after 3 reports under 13 ms) | `renderer.c:1112-1114`, `frame_rate.h:1-62` | goal is locked 60 (`vsync=0` measure) | Useful as fallback only. Game logic at 60, draws every second step, keeps game-state identical. Effort medium (needs a draw-skip path that does not desync GX shadow state). The 13 ms per-stage thresholds are a good rule of thumb for a budget |
| Spin-then-sleep consumer with declared-sleeper signalling; batch publish 512 words, release 4096 words | `gx_fifo.c:37-38,111-113,287-310`, `render_worker.c:134-163` | ring exists; core 0 waits 7.6-8.6 ms per frame for core 2 on console (design 1.3) | Check wake costs: per-record signalling would be visible. Est. small, effort low |
| Alpha-compare via stencil multi-pass for two-comparison predicates | `renderer.c:1159-1186` | unknown | TTYD uses simple alpha test mostly (guess). Skip |
| Optional stage replacement ("Diet" scenery) | `native-3ds/README.md:65-76` | map is the biggest owner (23.5 ms delta gor_01, 33.3 pik_00, Az ablation) | Not code. A content-side reduction of map parts is the Melee port's way to hold 60 on heavy stages; an equivalent for TTYD would be merging map parts at load. Est. large but changes assets, owner decision |

## 4. What Melee does not show

- No evidence of PICA command-block reuse (CALL/JUMP or memcpy of prebuilt command words). Each draw builds its state words
  through citro3d. Our design's prebuilt-block plan is more aggressive than anything in this repo.
- No fragment lighting or LUT use; no light-weight shadows. Their lighting is vertex shader code, about 70 instructions per
  light in `vertex.v.pica` (instruction count affects vertex cost; our probe: unlit about 172 ns a vertex, design 1.3).
- No measured per-frame ms in the repo or docs. Their 60 fps claim for 1v1 rests on author statement only. The only budget
  hint is the 13 ms thresholds in the AUTO governor (`frame_rate.h:55`).
- 1v1 Melee has a far smaller draw count than a TTYD map scene (few characters, one stage). The comparison is about techniques,
  not about reaching the same fps.

## 5. Top 5 adoptable ideas (ranked by est. gain over effort)

1. Early GPU start on a command-list prefix (`early_queue.c`, `renderer.c:689-703`).
2. CPU bounds cull of cached chunks and whole-list early reject before PICA state (`gx.c:1417-1446`).
3. Row-level uniform change filtering plus fixed-attribute material colour (`uniform_upload.h`, `renderer.c:1266-1292`).
4. Direct kernel cache flush `svcFlushProcessDataCache` for command and vertex ranges (`command_cache.c`).
5. Smaller render area (320x240 viewport for 4:3 content) and an AUTO 60/30 governor as a fallback
   (`renderer.c:322-326`, `frame_rate.h`).
