# PICA-shaped renderer: design study

Written 2026-12-03 on branch `pica_design` (from `port3ds` 0deefc94). This is a design. No renderer code is in this branch.
Readers: the owner and the coding agents. Numbers marked "est." are derived, not measured. "Az" = Azahar LTO build, ms per
frame, gor_01 (`map=gor_01 story=30 seed=1`). "Con" = New 3DS, `vsync=0`.

Sources: `docs/archive/handoffs/SESSION_2026-12-02b.md`, `docs/PORT_3DS_60FPS_PATH.md`, `PORT_3DS_CORESPLIT.md` (S6 to S12),
`PORT_3DS_GPUCOST.md`, `PORT_3DS_NATIVE_RENDER.md`, `PORT_3DS_GX_NATIVE.md`, `PORT_3DS_QTM.md`, `PORT_3DS_KSLOW.md`, the failed
branches `nmap1b-2`, `nshadow2`, `npcring`, `npcmat`, and the console sessions `build/console-session/gpucostN_1202`,
`tex1202`, `tex2_1202`, `next_1203` (main checkout).

## 0. Summary

1. Today a native item (map part, character draw, shadow) still speaks GX to the words side. Core 0 applies a GX state
   delta and sends state events. Core 2 decodes them, finds the classes again, builds the uniform block again, routes and
   checks a batch. That costs 18.8 us a map part on core 0 and about 13 us a draw on core 2 (53 us for a character draw).
2. The new boundary: a native item is one small ring event `EV_PL` (item pointer, a few dynamic words). The item holds the
   ids of prebuilt PICA blocks. Core 2 writes the matrix rows and copies or calls the blocks. No GX state crosses the
   boundary for a native item. The GX shadow on core 0 is brought up to date only when GX code needs it.
3. Every memo that failed kept the GX-setter layer and added a key. This design removes the layer for native items. The
   keys left are one word each (ids), or a version the game already has.
4. New console facts change the order of work (section 1.3): core 2 is the critical path on the console (core 0 waits 7.6
   to 8.6 ms for it per frame), and the SP path costs 11 to 13 ms more GPU than the D path for the same picture. Both must
   fall before any core-0 gain shows as frame rate.
5. Honest ceiling for gor_01 (section 8): core 0 about 12 to 14 ms, core 2 about 12 to 15 ms, GPU about 17 to 20 ms at the
   608x480 EFB. The GPU does not reach 16.7 ms at that EFB size with the measures known today. A smaller EFB reaches it.

## 1. The layer boundary today

### 1.1 What crosses per frame, per owner (gor_01, SP)

Counts: `gxown` census (API events per frame), `mapcost`, `nobj` and `gxsplit` lines. Bounds: Az ablation deltas; a bound
removes the work, so it is an upper limit. Rows marked (old) were measured before `gxsplitref`; they include ring cost that
is gone.

| Owner | Path today | API events / frame | PICA draws | Core 0 bound (Az) | Core 2 bound (Az) |
|---|---|---|---|---|---|
| Map (`mapDispMapObj`, `mapDispMapGrp`, 240 objects) | `nmap`: 229 native parts, 16 `format` + 22 `kind` on GX (`nmapcov=2` makes the 16 native) | 3,544 (2,084 setters, 1,459 list calls) | about 250 chunks | native parts 3.4 (18.8 us a part, dev 4.3); GX parts 1.3 to 1.8 (`nmapgx`); per object 0.6 | about 4 to 5 (S9 `nmapw` 1.9, `chunk` 1.2, `ncls`/`nctx` 1.0, state decode) est. |
| NPC (`npcDisp`, 13 calls) | `nanim` + `npaper`: 219 native draws; material and matrix blocks are GX setters | 927 | 219 | 5.2 (`cb_npc`): draw walk 4.7, of it material block 2.3; pose 0.1 | 4.7 |
| Mario, party (`marioDisp`, `partyDisp`) | as NPC (`renderProc`) | 191 | about 25 | 1.2 (timer) | not measured |
| mobj, items (`mobjDisp`) | as NPC | 277 | about 15 | 0.6 (timer); 4.8 with UI (old) | not measured |
| Shadows (`shadowDisp`, 8 to 18 entries, 3 passes each) | GX; `gxmacro=1` is a stand-in | 753 (614 setters, 139 list calls) | about 70 | 2 to 3 est. (`shvol` 5.4 old, less 4.6 of `gxsplitref`; dev 1.9). Con: `gxmacro` -10.7 against `gxsplitref` -9.0, so about 1.7 beyond the ring copy | 2.9 est. (`shvol` 4.8 old less 1.9) |
| 2D UI (`statusWinDisp`, `iconDisp`) | GX; `nspr` joins nothing | 934 (24 primitives) | 14 to 33 | 0.5 (timer) | about 1.3 est. (53 us a draw) |
| Effects, bg, fades, env | GX (`gximmfl`) | about 60 | few | under 0.2 | under 0.3 |
| `dispDraw` per-entry blend set-up | GX setters | 1,304 | 0 | 0.6 | in state decode |
| Frame-end fence (`GXDrawDone` waits for gxback) | - | 1 | - | 1.0 (Az); 7.6 to 8.6 (Con) | - |
| Game logic (Mario rays, `mapDisp`, `evtmgr`, ...) | - | - | - | 4.3 to 4.6 | - |

Totals, Az: core 0 busy 20.0, core 2 decode 17.6, ring 186 KB and about 1,700 events per frame, frame list 54 K to 70 K words.

### 1.2 Why the cost stays (code reading)

A native map part on core 0 (`nmapDrawParts`, `src/driver/mapdrv.c`): `gx_ret_ctx` 2.8 us, `mapSetTextureMatrix` +
`mapSetMaterialLastStageBlend` 0.9, `gx_ret_apply` (delta compare, store, `gx_mark_word`) 3.7 to 4.3, `gx_ret_classes`,
`gx_ret_draw_mesh` -> `gx_dlcache_run_lists` (preamble 1.3, `bat_open` checks 2.8, open event 3.6, close event 1.65).
The part is still a "batch of display lists" that is validated each frame, and its state is still a set of GX words that
the words side must read.

On core 2 the same part runs `dec_state`, `ret_ctx`, `ret_classes`, `w_begin` (`ensure_state`, `vsh_state`,
`gx_vsh_batch_route`, light and uniform rows) and `plat_gpu_chunk_draw` (copy). S8: ens 6.7 us a build, uniform rebuild
2.8 to 3.5, rows 3.6, route 1.5, chunk 5.

A character draw (`renderProc`, `src/driver/animdrv.c`): matrix block, then the material block
(`mapSetMaterialLight`, `animSetMaterial_Texture`, `mapSetMaterialLastStageBlend`, `mapSetMaterialFog`,
`mapSetMaterialTev`) as game code plus setters, then the layout, then `nanimDraw`. The material block is 13 us a draw.
Core 2 then pays the full per-draw chain.

The failed attempts all kept this shape:

| Branch | What it did | Why it did not pay |
|---|---|---|
| `nmap1b-2` | marked delta runs, one event for open + close | apply, ctx and the open event stay: 18.8 -> 18.4 us |
| `nshadow2` | shadows as `gx_ret` deltas + meshes | still 3 applies, 3 class records, 3 batch draws a shadow: +0.35 ms |
| `npcmat` | memo of the material block: skip when key and GX region are equal | key 60 to 100 words a draw, 3 KB region compare, 22 % hits: +2.8 ms |
| `npcring` | meshes by reference | the cost is game code and setters, not the copy |
| S9, S10 | prebuilt words per part | judged unsafe: the words depend on the back end's held state (`s_om`, `s_vg`) |

### 1.3 Console facts of 2026-12-03 (session `next_1203`, gor_01, last window)

| Config | Core 0 work | Fences (core 0 waits for core 2) | GPU | Frame |
|---|---|---|---|---|
| D | 45.8 | 0 | 33.3 | 46.5 |
| D `tex16=1` | 44.4 | 0 | 27.8 | 45.1 |
| D `tex16=1 vramtable=1` (F16VT) | 44.1 | 0 | 25.4 | 44.8 |
| D `tex16=1 vramtable=1 texqtm=1` (F16VQ) | 43.5 | 0 | 23.4 | 44.2 |
| F16VT + `vshslim=1` (vsB against vsA 24.8) | 42.7 | 0 | 23.2 | 43.3 |
| SPT (SP + tex16 + vramtable) | 33.5 | 5.4 | 38.5 | 43.3 |
| SPTQ (+ `texqtm`) | 33.9 | 5.2 | 38.5 | 43.2 |
| SPTQ + `vshslim=1` (window average, from the planner) | 32.5 | - | 40.0 | 22.6 fps |
| SPTQR (+ `gxsplitref`) | 24.1 | 7.8 | 35.1 | 38.8 |
| SPTQRP (+ `npaper`) | 23.9 | 7.6 | 35.0 | 38.0 |
| SPTQM (+ `gxmacro`) | 22.8 | 7.7 | 34.2 | 37.0 |
| SPTQMC | 21.1 | 8.6 | 34.3 | 37.2 |

Vertex cost probe (`VS1`, 30,000 vertices). **The table is not usable as it stands (probe bug).** The slim rows and
the "again" row return `lo` = `hi` (0 ns), and the `lo` of the lit row is the `hi` of the row before it, so the baseline
frame of a row is not an empty frame. Only the first row has a true baseline (0.00 ms):

| Shader path | `lo` ms | `hi` ms | Table ns / vertex | Usable |
|---|---|---|---|---|
| unlit, 3 texture units | 0.00 | 5.17 | 172 | yes |
| lit (1 light), 3 units | 5.17 | 9.17 | 133.5 | no (baseline = the unlit frame) |
| unlit, `vshslim`, 1 unit | 2.42 | 2.42 | 0 | no |
| unlit, `vshslim`, no unit | 1.52 | 1.52 | 0 | no |
| lit, `vshslim`, 1 unit | 1.53 | 6.44 | 164 | no |
| lit, `vshslim`, no unit | 5.30 | 5.30 | 0 | no |
| unlit, measured again last | 5.15 | 5.15 | 0 | no |

If each `hi` is the true time of its 30,000-vertex frame, the rows read 172, 306, 81, 51, 215, 177 and 172 ns a vertex,
which follows the instruction count (about 2 ns an instruction) and shows no order effect. This is a hypothesis until the
probe is repaired (stage 0).

Reading:

1. Vertex cost: only "unlit 172 ns" is a fact. In the game, `vshslim=1` lowers the GPU on the D path by 1.6 to 1.7 ms
   (24.7 -> 23.0), so the instruction count matters there. On the SP path the same switch raises the GPU by 1.8 ms
   (38.2 -> 40.0). This is not explained. It is one more sign that the SP path's GPU time is not set by the draws
   themselves (reading 4).
2. `gxsplitref` gives 9.0 ms of core 0 on the console (33.4 -> 24.4; Az said 4.6). `gxmacro` gives 10.7 (-> 22.7).
3. Core 0 work is 21 to 24 ms, but core 0 then waits 7.6 to 8.6 ms for core 2. Core 2 sets the CPU frame time on the
   console. Console core 2 is about 1.7 times Az (est. from busy + fences against Az `dec` 17.6); core 0 is about 1.2 times.
4. GPU: the SP path costs 34.2 to 38.3 ms against 23.2 for the D path with the same textures. This gap (11 to 15 ms) is
   larger than every other GPU item. `gpucostN_1202`: D 32.6, K 36.5, N 39.8; at 304x240 D 21.1, N 29.1. The gap is the
   same at low resolution, so it is not fill. The cause is not known.
5. Fill: (32.6 - 21.1) / 0.75 = 15.3 ms at 608x480 with FCRAM textures. The first 32 draws of the frame cost 7.4 to 8.4 ms
   (`gpuprof`). Overdraw is about 7 to 9 layers (est.).
6. `lists_4` in `tex1202`: 535 us for each extra command list (`lists_2`: 31 us). The two rows disagree. Run again.
7. `texetc1=1 vramtable=1` made the console unreachable (`tex2_1202`, step DE1VT). Not analysed.

The per-item ablations did not run. The first one (`ablate=cb_shadow`) made the console stop answering, with no log, and
the session stopped there (only `ABL0` exists: work 33.6, GPU 38.4). So every per-owner bound of 1.1 is an Azahar
number. The stop itself is a finding: a frame without `shadowDisp` is not safe on hardware (in Azahar it runs). A possible
reason is GX state that `shadowDisp`'s constant set-ups leave for later draws; this is not analysed. Stage 5 must keep
that state (the three set-up deltas are paid by `pl_sync`), and `cb_*` ablations need an Azahar `gpu_cmd_diff.py` rule
check before the next console session.

## 2. The proposed boundary

### 2.1 Terms

- **Block**: PICA command words, 16-byte aligned and padded, built once, never changed, absolute (it writes every register
  of its class; it does not depend on what the GPU holds). The `gxone` class blocks (TEV 44 words, TEX 32, PIX 48,
  `plat_gpu_one_block`) and the `gxchunk` chunks (`plat_gpu_chunk_build`) are blocks already.
- **Item**: a game object's retained record. It holds block ids and static data. Built once at the driver from the game's
  own code (capture), freed with the game object.
- **`EV_PL`**: a new `gxsplit` ring event: item pointer, flags, dynamic words. 4 to 20 words.
- **Frame list**: the one command list of the frame. Core 2 writes it.
- **Shadow debt**: the list of items drawn since the GX shadow (`gx` on core 0) was last correct.

### 2.2 The item (game-agnostic, new file `port3ds/include/port3ds/plist.h`)

```
PlItem
  tev, tex        gxone block ids (captured once by running the game's material code on scratch state: gx_ret_bake_state
                  + gx_cls_capture; no native code reads GX TEV bytes)
  pix[ctx]        PIX block id per context id (blend, depth, alpha test, fog variant: the existing GxRetCls table)
  geo             geometry block id (layout block, scale rows, cull word, draw packets: today's chunk, made absolute)
  rows            static uniform rows as words + row mask (texgen source rows, clrmix, matclr, vscale, bools tg0-2, lit)
  vsh             shader entry point id (stage 6; 0 = the general entry)
  dyn             which dynamic inputs EV_PL carries: konst colour, texture rows, TEV register, material colour
  delta           the GX state delta the game's calls leave (GxRetState) + its 40-word bitmap of written words
  group           the route group; registered as "shader path" at the build (owner decision 2026-11-28)
```

### 2.3 Core 0, per native item

1. The game's per-frame functions run under a **capture sink**: while the sink is set, the setters `GXLoadTexMtxImm`,
   `GXSetTevKColor`, `GXSetTevColor`, `GXSetChanMatColor`, `GXSetChanAmbColor` write (slot, value) into the open event
   and do not touch `gx`. The sink is one more bit in the setters' mode word (`gx_set_mode`, the cold path that `gxown`
   and `nspr` use), so the fast path of the setters does not change. Any other setter inside a capture ends it: the debt
   is paid, the item goes to the GX path this frame, counter `escape`.
2. `pl_draw(item)` writes `EV_PL` and pushes (item, event) on the debt. No delta apply, no compare, no marks, no batch.
3. Object-level state stays GX: position and normal matrix loads, the group's blend and depth setters, cull, fog, and
   `dispDraw`'s per-entry set-up. These words are not in any item delta (checked at the build: item bitmap AND context
   mask = 0; an item that fails the check is not built). A setter of such a word passes while a debt exists. They reach
   core 2 as `EV_STATE` as today.
4. **Paying the debt** (`pl_sync`, new, `port3ds/game/gx/gx_plist.c`): when a GX consumer comes (a setter outside the
   context mask, a getter, a GX draw, `GXCallDisplayList`, a copy, a fence), walk the debt from the newest item back.
   `need` starts as the owner's mask (OR of all item bitmaps of the arena, made at the build). For each item: store the
   words of `item.bitmap AND need`, then `need &= ~item.bitmap`; stop when `need` is 0. Then the captured dynamic words
   of the newest item per slot. Changed words are marked for the split as `gx_ret_apply` marks them, and versions and
   dirty bits are bumped once. Items of one owner write nearly the same words, so the walk ends after 1 to 3 items.
   Result: `gx` equals what the GX path leaves, by the same deltas `nmap=2` verifies today.

### 2.4 Core 2, per `EV_PL` (`pl_emit`, new, in `port3ds/plat/gpu.c` beside `plat_gpu_chunk_draw`)

1. Matrix rows: clip rows (and eye and normal rows for a lit item) from the words side's current position matrix and
   projection, with the same functions (`vsh_const_rows_m`), so the row words are the words of today. 14 to 40 words.
2. `pix[ctx]`, `tev`, `tex`: each sent only when its id differs from the held id (one word compare each, the `oh_state_one`
   rule). This keeps the texture-cache clears where the reference path has them.
3. `rows`: sent when the held rows id differs. Dynamic words after them.
4. `geo`: copied (COPY) or called (CALL, `pica_enc_call`).
5. The held model (`s_om`, `s_vg`) is set to the item's ids, layout, cull and rows: the stores that
   `plat_gpu_chunk_draw` makes at its end. A GX-path draw that follows sends only what differs.

Not run for an item: `dec_state` of material words, `ret_ctx` lookup when the context did not change, `build_one`,
`ensure_state`, `vsh_state`, `gx_vsh_batch_route`, `bat_open` checks, row dedup. This answers S9: the words do not depend
on the held state because the blocks are absolute and the held state is only compared by id.

### 2.5 Per owner: built once, patched per frame

| Owner | Built once | Per frame, core 0 | Per frame, core 2 | Events and volume after |
|---|---|---|---|---|
| Map part | at map load (`_mapLoad`, after `makeDisplayList`): item per part; vertex and index buffers from the packed lists, owned by the item (no dlcache batch); lit parts: one item per light key (at most 4) | per object: the game's matrix and context setters (0.6 ms). Per part: texture matrix and konst colour under capture, `pl_draw` | `pl_emit` | 245 `EV_PL` x 6 words + 240 object state events x 30 words: 35 KB |
| Character draw (NPC, Mario, party, mobj, item, battle unit) | per (pose instance, shape draw): up to 4 material records keyed as in 2.6; index buffer and static colour and texcoord stream (`nobj_bake_mesh` exists) | matrix block as today; key compare (4 to 8 words); hit: `pl_draw`; miss: the game's material block under a bake, then the record is kept | `pl_emit`; vertex conversion only when the pose's vertex version changed (stage 9) | 260 `EV_PL` x 8 words + matrix state 26 words: 35 KB; vertices when changed |
| Shadow | per volume variant (7): one item per pass (3), static geometry | per entry: matrix load, alpha and colour under capture, one `pl_draw3` (three items, one event) | 3 x `pl_emit` | 8 to 18 events x 18 words: 1 KB |
| 2D UI | per (call site, texture): TEV, TEX, PIX ids; quads batched on the CPU (stage 10, needs an owner decision) | 4 vertices a sprite into a run | one draw per run | 14 to 33 sprites: under 2 KB |
| Effects, bg, fades, bbox passes, offscreen cameras | nothing | GX as today | GX chain as today | about 30 to 40 KB |

Ring after all stages: about 75 to 110 KB per frame (186 today). The KB are not the gain. The gain is that about 520 of
the 560 draws need no state decode and no state build.

Frame list in COPY mode: about 210 words a map part (rows 14, TEV + TEX when changed 76, geometry about 117): about 50 K
words per frame, as today. In CALL mode about 45 words a part. `gxckheld` showed that 16 K words less changed the GPU
time by 0.2 ms, so the word count is not a GPU cost.

### 2.6 Character material record: the key

`npcmat` proved the input set (`npcmat=2`: 0 differences in 14,028 checks) and proved that a per-draw content key is too
expensive. The same inputs, split by how often they change:

| Level | Inputs | When computed | Per draw |
|---|---|---|---|
| Frame and camera | camera view, paper ambient colours, character ambient, map entry blend, colour and fog words, 3D-camera flag, near, far, the light entries' words | once per `dispDraw` callback entry: compared with the last copy, a change bumps `mat_epoch` | 1 word |
| Pose | `materialLightFlag`, `materialFlag`, `materialColor`, `materialColor2`, `typeFlags`, pose flags | once per pose per frame at `animPoseDrawMtx` | 1 word (serial) |
| Draw | `texAnimEntries` values of the draw's textures (at most 2: frame, transS, transT) | per draw | 3 to 6 words |

The record lives with the pose instance (a side table by pose id under `TARGET_PORT`), 4 ways per shape draw, so two NPCs
of one file do not evict each other and a texture animation cycles through kept records. Not covered (GX material path as
today, native geometry as today): character light lists (they depend on the draw position), more than 2 textures, draw
modes 8 and 9 with a texture, `typeFlags` texture changes, overlay.

### 2.7 CALL and JUMP (`GPUREG_CMDBUF_SIZE0/1`, `ADDR0/1`, `JUMP0/1`)

`gxcall` is built (`pica_enc_call`, `pica_enc_ret`, host test equal). **Console 2026-12-03 (cmdprobe2, `gpuprobe probe=cmdlist`): the control draw is OK, the first CALL case `cb_size8` HANGS and the GPU is dead. The CALL path (`gxcall`) is not viable as built.** Until a different CALL form is found (other size or alignment, a CMDBUF size register order), no stage may depend on it. The `thru` cost was not measured. The design does not depend on it: COPY and CALL give
the same register sequence, and an item's blocks are the same memory in both modes. The bound of CALL is the `chunk`
stage on core 2 (1.2 ms Az for 42 K copied words). CALL is stage 8, after the probe.

Considered and rejected:

- One complete list per map group reached by JUMP chains, with the model matrix in the list and view x projection as one
  uniform per camera. It needs a second matrix multiply in the shader (about +8 instructions = +16 ns a vertex = +0.8 ms
  GPU) and changes the rounding of every position. The CPU product costs under 1 us a part. No gain.
- Patching last frame's list in place (frame N = frame N-1 with new rows). It saves the id compares and the copy on core
  2, which are about 1 us an item after 2.4. Under 0.5 ms.
- Float32 uniform upload in place of f24. The GPU's own conversion is not proven equal to ours. Keep f24.

## 3. Where each piece runs

| Work | Unit | Note |
|---|---|---|
| Game logic, the game's draw walk, object-level setters, capture, `pl_draw`, key compares, `pl_sync` | core 0 | target under 12 ms on the console |
| Ring decode, `pl_emit`, the GX chain of the fallback, immediate vertex conversion, changed pose vertices | core 2 (`gxback`) | target under 12 ms on the console, so the frame-end fence waits 0 |
| Item builds at map load and on a miss | core 2 jobs (`plat_job`), core 0 on a miss inside a frame | a miss draws by GX in that frame |
| Texture decode and encode (`texasync`) | job worker | as today |
| Submit of the one list, memory fills, EFB copies, present, audio, I/O, log | core 1 (render thread with `gpucore=1`) | console pair `HWB(SP, SP gpucore=1)` decides; today the render thread shares core 2 with gxback |
| Blocks, geometry, textures | GPU reads them from VRAM, QTM or linear memory (section 5) | |
| Vertex transform, texgen, lighting | vertex shader, specialised entry points (stage 6) | |

**Is the ring still needed? Yes.** It keeps one order for native events and GX fallback draws, and it keeps the fallback's
state build off core 0. Its content changes from about 1,700 GX events to about 520 `EV_PL`, about 500 small state events
(matrices, context) and the fallback's events. Writing the frame list on core 0 without a ring would put `pl_emit`
(about 1 ms) and the fallback chain (1.5 to 5 ms) on core 0 and save the fence. It is an option only when the fallback is
under 1 ms; decide after stage 5 from the `gxbprof` profile.

## 4. Identity rules and verification

| Class | Rule | Gate |
|---|---|---|
| A. Register file | at every draw the PICA register file equals that of the reference path (the item drawn by its GX calls through `gxone`/`gxchunk`). "One-sided" writes (a register written again with its value) are allowed. Events (texture-cache clear, draw trigger, flush) equal in count and order | `pl*=2`: the words side builds the reference words in a side buffer (`ck_ref` of `gxchunk=2`) and both streams go through `pica_model.c`; `differ 0`. Host test in `tools/port3ds/pica_enc_test/` |
| B. GX shadow | after `pl_sync`, `gx` equals the state the GX calls leave, byte for byte except the version | `pl*=2`: the `nmap=2` method (`gx_ret_vbegin`, `gx_ret_vmid`, `gx_ret_vend`): sync is forced after every item and compared with the game's calls; `state checks N differ 0` |
| C. Material record | a key hit gives the ids and rows the game's material block gives now | `plchar=2`: the game's block runs on a copy, classes and rows compared (`npcmat=2` method) |
| D. Pixels and game state | `determ_ab.py` 6 of 6 per scene (gor_01, pik_00, battle, walk; `seed=1`), `gw_diff.py`, `gxsplit=3` mismatches 0, `gxowner=1` violations 0 | Azahar first, then the console |
| E. Relaxed, owner approved only | 16-bit and ETC1 textures; first 30 frames after a load (shader path at once); stage 10 (CPU-placed 2D quads); stage 11 (EFB size) | mean and max pixel difference reported, owner looks at shots |

Shader entry points (stage 6): the specialised code is the general code with the weights 0 and 1 folded (x * 1, + 0).
Outputs are equal except a signed zero. Gate: `determ_ab` in Azahar and a console screenshot compare (`shots`), because
Azahar's shader is not the hardware.

Fallback rule: an item that is not built, a refused bake, an `escape`, the bounding box armed, a display list being
recorded, an offscreen or shadow camera, a key outside 2.6: the draw takes today's path, unchanged, through the ring.
Every reason has a counter in the `plist N frames:` line. Target: under 5 % of draws in every census scene.

Each switch has values 0 (off), 1 (on), 2 (verify, the reference draws the picture). Each gets a ledger row in
`docs/PORT_3DS_SWITCHES.md` and is removed after its console test (switch lifecycle rule).

## 5. Memory plan

Fixed facts. VRAM 6 MiB, CPU read-only, filled by `GX_TextureCopy`. QTM 2 MiB, CPU writes, the PICA reads textures,
vertices, indices and lists from it at VRAM speed (QTM.md section 4). Linear FCRAM: texture reads 1.6 to 2.1 times slower;
vertex and command fetch speed from FCRAM is not measured (stage 0).

VRAM with `vramtable=1` (`efbpack=2`): EFB colour 1,248 KB, depth 936 KB, screen target 281 KB, copy-target slots
2 x 1,024 + 64 KB, texture tier 1,408 KB. The two 1 MB slots are used by the prologue and the pause menu only.

| Use | gor_01 | pik_00 | battle (gon_02) | Place |
|---|---|---|---|---|
| Textures alive, `tex16=1` | 5,742 KB (212 textures; 8,360 exact) | not measured | 3,604 KB (old 16-bit census) | VRAM tier first, then QTM pool, the rest linear |
| Textures bound per frame | about 3,500 KB (census of 11-23) | not measured | 1,852 KB | must all be in VRAM or QTM |
| Textures with ETC1 / ETC1A4 for CMPR | about 2,000 KB est. | - | about 1,300 KB est. | fits VRAM alone |
| Static geometry (map vertex streams and index buffers) | 1 to 2 MB est. (0.4 to 0.7 MB drawn per frame) | similar | under 0.5 MB | linear; VRAM or QTM only if the stage 0 probe shows a gain |
| Blocks (TEV, TEX, PIX 320 KB; geometry blocks 256 to 512 KB) | same | same | same | linear (the CPU builds them, the `C3D_FrameEnd` flush covers them) |
| Frame list, 2 x 128 KB | 200 KB written (COPY) | similar | 90 KB | QTM (`place=gx_frame_list:qtm`), after `cb_qtm` passes |
| Dynamic vertex ring (changed poses, immediate draws), 3 frames | 70 to 240 KB per frame | up to 240 KB | under 100 KB | QTM 384 KB |
| QTM left for textures | 2,048 - 256 - 384 = 1,408 KB | same | same | texture pool |

Plan:

1. Now (measured): `tex16=1 vramtable=1 texqtm=1`: GPU 33.3 -> 23.4 ms. 1,149 KB in VRAM and 256 KB in QTM carry that
   gain; 4.3 MB of textures are still linear.
2. Copy-target slots yield (new, stage 7): a slot with no live target for 120 frames lends its 1 MB to the texture tier;
   a `GXCopyTex` that needs it evicts by pointer swap (the linear copy is kept, as today). Field scenes then have 3.4 MB
   of VRAM + 1.4 MB of QTM = 4.8 MB for textures: every texture bound in gor_01 fits without ETC1.
3. ETC1 only if step 2 is not enough in some scene, and only after the console failure of `texetc1=1 vramtable=1` is found.
4. `gx record` (1,024 KB of QTM today) goes: under `gxsubmit` + `gxsplit` the frame list replaces it.
5. Stereo on: the snapshot wants 1.19 MB of VRAM. It takes one copy-target slot. Stereo off costs nothing (rule kept).

## 6. Staged plan

Order: expected ms per effort, with the console's critical paths first (GPU, then core 2, then core 0). Gains are for
gor_01. Core 0 and core 2 gains are Az ms; multiply by about 1.2 (core 0) and about 1.7 (core 2) for the console (est.).
GPU gains are console ms. A stage is merged only when its gate passes and its console A/B shows a gain; a stage whose
ablation bound is under 0.5 ms is not built.

| # | Stage | Switch | Core 0 | Core 2 | GPU | Effort |
|---|---|---|---|---|---|---|
| 0 | Probes and counters | none | - | - | - | small |
| 1 | Measured winners become plain code | `tex16`, `vramtable`, `texqtm`, `gxsplitref`, `gxmacro`, `nmapcov=2`, `npaper` (`vshslim` stays a switch) | Con: -9.0 (ringref) or -10.7 (gxmacro), -1.4 (nmapcov), done | Az -1.9, -1.8 | -10.2 (D path), done | small |
| 2 | GPU parity of the SP path with the D path | `gxonelist` | 0 | 0 | -8 to -13 est. | medium |
| 3 | Framework + map parts | `plmap` | -2.6 | -4 est. | 0 | large |
| 4 | Character material records | `plchar` | -2.8 | -3.5 est. | 0 | large |
| 5 | Shadows | `plshadow` (replaces `gxmacro`) | -1.5 to -2.5 est. | -2 est. | 0 | medium |
| 6 | Shader entry points (DONE, plain) | `vshent` | 0 | +0.1 | -2 est. (bound 4.2) | medium |
| 7 | All bound textures in VRAM or QTM | `vramtabledyn` (removed, plain code) | 0 | 0 | -3.7 / -5.8 (gor_01 / pik_00 GPU ms, console) | medium |
| 8 | CALL mode | `plcall` | 0 | -0.3 to -1.0 | 0 | small (built as `gxcall`) |
| 9 | Pose vertex buffers kept while unchanged | `plcharv` | -0.3 est. | -1 est. | 0 | medium |
| 10 | 2D UI runs | `plui` | -0.3 | -0.8 est. | 0 | medium, owner decision |
| 11 | EFB size | `efbscale` | 0 | 0 | -4 to -7 est. | small, owner decision |

### Stage 0: probes and counters

- Console, about 10 min: `gpuprobe probe=cmdlist,thru` (never run; decides stage 8 and gives the command processor's words
  per us); `probe=lists` again (31 us against 535 us); new probe rows in `port3ds/plat/gpuprobe_mode.c`:
  `costvtx_idx_reuse` (30,000 indices over 10,000 vertices in strip order: is there a post-transform cache),
  `costvtx_lin` / `_vram` / `_qtm` (vertex buffer place), `costvtx_min` (a 17-instruction shader, the stage 6 bound).
  Repair the `costvtx` rows first (`port3ds/plat/gpuprobe_mode.c`): every row measures its own empty frame and its own
  30,000-vertex frame, three times, least kept; a row with `lo` = `hi` is an error, not "no difference".
- Console: `vshslim` on SP again with `gpuprof=32` (38.2 against 40.0 is not explained).
- Console ablations: not before the `cb_shadow` stop is understood (run `ablate=cb_shadow` in Azahar with `gpudump` and
  check the lists with `tools/port3ds/gpu_cmd_diff.py`; then one console step with the supervisor, alone).
- Console: `gpuprof=32` on SPTQR against F16VQ (pass tables; stage 2).
- Azahar, 1 run: counter `vchg` in the `nobj` line (draws whose pose arrays changed since the last frame; a hash of the
  arrays, Debug only) for gor_01 walk and battle. Decides stage 9.

### Stage 1: winners as plain code

**Status (2026-12-03): done on branch `stage1`** (switch removals and the SP default: docs/PORT_3DS_SWITCHES.md, "Stage 1 status"; D path kept behind the internal `gxpath=d`).

No new code. Follow `docs/PORT_3DS_SWITCHES.md` for each switch named in the table. Gate: `determ_ab` SP against the
cleaned build 6 of 6; texture changes are class E. Console: one D and one SP row.
Console rows behind it (core 0 work / GPU / fps): SPTQ 33.4 / 38.2 / 23.4; + `gxsplitref` 24.4 / 35.3 / 25.8;
+ `gxsplitref npaper` 23.8 / 35.2 / 26.0; + `gxmacro` 22.7 / 34.2 / 26.8 (best fps); + `gxmacro nmapcov=2` 21.3 / 34.5 /
26.8. `gxmacro` and `gxsplitref` were not run together on the console: run that row before both become plain code.
`vshslim` wins on D (-1.7 ms GPU) and loses on SP (+1.8 ms): it stays a switch until stage 2 explains the SP path.
With these switches SP is GPU-bound at about 34 ms (26.8 fps).

### Stage 2: GPU parity (the largest GPU item)

Fact: same scene, same textures: D path 23.2 ms, SP path 34.2 to 38.3 ms: about 11 ms more at best. Known parts: extra
list ends and the K constant about +3 to +3.9, the native draws (`nmap`, `nanim`, `nspr`) about +3.3 to +4 (not fill: the
N to D gap is 8.0 at 304x240), `gxsplit` +1.5 to +3. Not the cause, by measurement: word count (`gxckheld`), draw count,
class block counts, vertex format. Two facts to explain on the way: `gxsplitref` and `gxmacro` lower the SP GPU time by 3
to 4 ms though they change no PICA word (they only make core 2 faster), and `vshslim` raises it. Hypothesis: the measured
SP GPU time contains waiting for list segments that core 2 has not written yet. If so, a part of the gap falls by itself
when core 2 gets faster (stages 3 to 5) and when the frame is one list that is submitted complete (item 1).

Work, in this order, each a console A/B of two rows:
1. One command list per frame. Files: `port3ds/plat/gpu.c` (`oh_close`, `oh_event`, `ck_submit`, the `gxsubmit` section).
   With stereo off a steady frame has no mark. The clear becomes a fixed block inside the list (KSLOW section 6 item 3)
   and the frame ends with one `pica_enc_list_end`. Switch `gxonelist=1`. Bound: 3 extra list ends x 0.03 to 0.5 ms.
2. `gxckheld=1` and `gxstereo=1` in the SP string (built, not run on the console in SP).
3. Read the `gpuprof` pass tables of stage 0: if the gap sits in the first chunks (large layers), compare the draw order
   and the depth and blend state of the two paths draw by draw with `gpudump` + `tools/port3ds/gpu_cmd_diff.py`.
4. Retained streams: place the nmap mesh arena as the D path places its streams; test `place=` variants.
5. GPU time is `C3D_GetDrawingTime` on one path and `s_ns_gpu_us` on the other (`gpu.c` near line 8913). Check that both
   time the same span.

Status 2026-12-03 (branch `gpuparity`): built `gxonelist=1` and `=2` (item 1), the idle / starved / flush counters (`gxthread   gpu idle per frame`, `gpuprof: GX entries`), `tools/port3ds/gpu_list_diff.py` and `console_session/stage2.json` (S2A to S2E). Not run on the console. Findings from code and Azahar: the native submit builds the whole queue before it runs it, so no list waits for core 2 inside a frame; the GPU idle it can have is between queues and per GX entry, which the new counters separate. List diff SP against D (GPUCOST.md section 8): SP sends +43 % words, mostly uniform rows, the attribute-buffer block 4 times as often (nearly all redundant) and fixed attributes; the console ablation puts 23.7 ms of the SP GPU frame in the map, so the native map parts are the next target. Identity: determ gor_01 and battle 6 of 6 for `gxonelist=1`.

Gate: pixels identical (class D). Expected: SP GPU equals D GPU within 1 ms. If the cause is not found, `pl_emit` of
stage 3 is the fresh writer: build it list-for-list like the D path and measure it against D before the map goes on it.

### Stage 3: `plmap` (framework and map)

Bound: native parts 3.4 ms core 0 (229 x 18.8 us dev), S9 1.9 + chunk 1.2 + class steps 1.0 on core 2.
Target: 3 us a part on core 0 (capture 0.9, event 0.5, glue), 1.5 us on core 2.

Files and functions:
- New `port3ds/include/port3ds/plist.h`, `port3ds/game/gx/gx_plist.c`: `pl_item_build` (from `gx_ret_bake_state`,
  `gx_cls_capture`, the delta bitmap), `pl_draw`, `pl_sync`, the debt, counters, `plmap=2` verify. Game-agnostic.
- `port3ds/game/gx/gx_state.c`: capture sink and the "context mask" test in the cold path of the mode word.
- `port3ds/game/gx/gx_split.c`: event kind `EV_PL`, `w_pl` in `dec_one`.
- `port3ds/plat/gpu.c`: `pl_emit`; geometry blocks made absolute (`plat_gpu_chunk_build` with a flag: the head is always
  in the block; `pl_emit` skips the head words when the held layout and cull are equal, the `gxckheld` rule).
- `port3ds/game/gx/gx_vsh.c`: a route group can be registered as decided at the build.
- `src/driver/mapdrv.c` under `TARGET_PORT`: `nmapBuildObj` builds items; build at map load (job) instead of first draw;
  `nmapDrawParts` calls capture + `pl_draw`; `nmapReplayCallback` parts (`nmapcov=2`) and lit parts keep their key and
  select the item by key.
- Removed for map parts when the stage wins: `gx_ret_apply` per part, `gx_ret_draw_mesh`, `gx_split_nmap_ctx/cls/after`.

Gates: classes A, B, D; `plmap=2` in gor_01, pik_00, battle, usu_00; GameCube build 100 % (`src/` changes under
`TARGET_PORT` only). Console: SP against SP `plmap=1`: core 2 busy and the fence fall first.

### Stage 4: `plchar`

Bound: material block 2.3 ms core 0 (`npc_mat`), NPC core 2 4.7 ms (`cb_npc`), Mario, party and mobj draws 1.8 ms.
Files: `src/driver/animdrv.c` under `TARGET_PORT` (`renderProc`: key of 2.6, record lookup before the material block, bake
on a miss; `nanimDrawBody` gives the mesh), `gx_plist.c` (records), `port3ds/game/gx/gx_nobj.c` (`nobj_draw` with an
item: no `gx_draw_indexed_fl` route), `gx_memo.c` (`npcmemo` stays for misses and uncovered draws).
The matrix block stays GX in this stage (26 words of state event a draw).
Gates: A, B, C, D; `plchar=2` in gor_01, pik_00, battle (battle units), walk. Hit rate target over 90 % in gor_01; under
70 % in a scene means the key is wrong for that scene: read the miss reasons before the console.

### Stage 5: `plshadow`

Bound: section 1.1 (2 to 3 ms each core, est.; the `ABLsh` row gives the console value).
Files: `src/driver/shadowdrv.c` under `TARGET_PORT` (`cylinderShadowDraw`: variant items, 3 passes; the `nshadow2` bake
functions in `shadowdrv_native.inc` are reused for the pass states), `gx_plist.c` (`pl_draw3`).
Per shadow: one matrix load, alpha (TEV register 0) and material colour under capture, one event. The three constant
set-ups per camera (about 225 setters per frame) become three deltas applied by `pl_sync` only when something reads them.
Not covered: camera OFFSCREEN2 (bounding box), modes 0, 1 and 3 (rare).
Gates: A, B, D. `gxmacro` is deleted when this wins.

### Stage 6: vertex shader entry points (DONE 2026-12-03, plain code)

Status: done. Console 2026-12-03 (build/console-session/vshent_1203d, vsync=0 gpuprof=32): gor_01 GPU default 23.98 ms, `vshslim=1` 30.3 ms, `vshent=1` 22.00 ms (-2.0 ms); pik_00 24.4 against 24.1 ms. No crash (mid-list GPUREG_VSH_ENTRYPOINT writes work); 36-85 pattern changes a frame, 1 run. Azahar: gor_01 and pik_00 6/6 identical. The entry points are the default; the `vshent` and `vshslim` switches are removed. The text below is the original plan.

Bound: 52,743 vertices per frame at 172 ns (the one usable probe row) cost 9 ms. `vshslim` gave -1.7 ms on the D path.
If the hypothesis of 1.3 holds (81 ns after `vshslim`, about 2 ns an instruction), the vertices cost 4.2 ms and a
17-instruction path costs about 35 ns: -2.4 ms if every map vertex takes it; expect about half. **Build only after the
repaired probe (`costvtx_min` against `costvtx_slim_tex1`) shows a difference above 20 ns a vertex, and after `vshslim`
no longer loses on SP.**
Design: one shader binary (`port3ds/shaders/gx.v.pica`), several `.proc` entry points, selected by one register write
(`GPUREG_VSH_ENTRYPOINT`) that is part of the item's `rows` words: `main` (general), `main_t0` (unlit, unit 0 from slot
v2 through its two rows, no post rows), `main_t0c` (same, constant colour), `main_lit1_t0`. The item picks the entry at
its build from the same row values that `vsh_bool_bits` tests. The outmap stays the same in this stage.
Files: `gx.v.pica`, `port3ds/plat/gpu.c` (`vsh_bool_bits`, entry table, held entry in `s_om`), `gpuprobe_mode.c`.
Gates: class A does not apply (a new register); pixels: `determ_ab` and console `shots` equal; `vsh_accept.py`.
Works for the GX path too (entry chosen at the uniform block change), so it does not depend on stages 3 to 5.

### Stage 7: `vramtabledyn`

Section 5, plan step 2. Files: `port3ds/plat/memplace.c` (`plat_vtable_build`), `port3ds/plat/vramtex.c` (arenas over
idle copy slots, eviction on `plat_gpu_tex_create_target`). Bound: F16 27.8 -> F16VQ 23.4 came from 1.4 MB; the next
3 MB are colder: -1.5 to -3 ms est. Gates: `determ_ab` identical, prologue and pause (copy targets come back), `vramstats`
shows 0 KB bound from linear memory. First repair the `textier` "bound per frame" fields (they print 0).

### Stage 8: `plcall`

**NOT VIABLE as built (console 2026-12-03: the CALL probe hangs the GPU at `cb_size8`, see 2.7).** The text below is the original plan; do not build it until a CALL form passes the probe.

After the stage 0 probe passes on the console. `geo` blocks are called (`pica_enc_call`; the store's two halves and the
3-present rule exist). Gate: `gxcall=2` method, class A. Bound: `chunk` 1.2 ms of core 2.

### Stage 9: `plcharv`

`animPoseMain` writes the pose arrays every frame, but their content changes only when the keyframes in play have
vertex deltas (`vtxPosCount`, `vtxNrmCount`). Under `TARGET_PORT` a version per (pose, array) is bumped when a delta loop
ran with a count above 0, when the animation is set and when the paper scratch (`wp->vtxArrayPos`) is used. The converted
stream of a pose is kept in the dynamic ring's "kept" area while the version stands. Build only if stage 0 `vchg` shows
under half of the draws change. Bound: `conv` 0.7 + `imm` 0.6 + `w_nanim` 0.2 ms core 2. Verify: hash of the arrays (=2).

### Stage 10: `plui`

`nspr` showed that every sprite has its own matrix or texture load, so nothing joins under the bit-equal rule. With the
owner's leave (question 4) the 2D owners transform their quads on the CPU and one run per (TEV, TEX, PIX) becomes one
draw. gor_01 has 14 to 33 sprites: small. The pause menu has 286. Build after stage 5 and only if the `ABLui` row is
above 0.5 ms.

### Stage 11: `efbscale`

Section 8. The owner decided (2026-12-03): the 60 fps mode may render at 400x304; 608x480 stays the 30 fps mode.

Status: built as a resolution mode, not a switch (branch `efb400`): `resmode=4` "Performance" (Options "Resolution").
The GC Native picture (4:3, bars, same framing) is drawn into a 400x304 EFB region: 0.6575 on EFB x, 304/480 on EFB y,
through the existing `s_nk_x` / `s_nk_y` scale of `efb_to_target_rect` (viewport, scissor, copy rectangles and peeks).
The target is 512 wide (a sampled target is a power of two; 304 columns used) and 528 rows, viewed through 1024 rows.
Copies keep the game size and sample the smaller EFB with the linear filter. Console GPU ms: not measured
(`console_session/efb400.json`, owner-gated).

Status 2026-12-03 (VRAM table and run-time change): the EFB lives in two fixed zones of the VRAM table (colour 1424 KB in
bank A, depth 936 KB at the start of bank B, the screen target behind the colour zone); a resolution mode lays its rows
at the start of the zones and the rest of each zone is a texture arena. Performance: EFB colour 816 KB + depth 612 KB,
texture tier 1940 KB (608 + 324 + 736 + 272); GC Native: 1248 + 936 KB, tier 1184 KB. The mode changes at run time
(Options "Resolution", or the Debug switch `resmodeflip=F1,F2,..`): between two frames the GPU is synced, the table is
built again, the tier gives back the arenas that changed (textures to their linear copies, epoch bump, sync), the EFB
target is bound again in place and cleared, stereo frees its resources and the `gxone` pixel blocks are reset. Details
and the tables: docs/archive/PORT_3DS_QTM.md, "Resolution mode and the VRAM table". Azahar gates (9 runs): `resmode=0` identical to the base (pik_00 30 of 30; gor_01 18 of 18 around flips); boot in
Performance identical to the old `resmode=4` (30 of 30); leaving Performance at run time identical; entering it differs in
about 180 edge pixels, so it applies after Reboot Game (cause open). Tier 1856 -> 2292 KB in Performance (stereo off).

## 7. Risks

| Risk | Effect | Control |
|---|---|---|
| The cause of the SP GPU gap is not found | SP stays at 34 ms GPU: 30 fps at best | stage 2 before stage 3; the new writer is measured against D alone |
| Core 2 on the console is 1.7 times Az, with the render thread on the same core | core 2 stays the critical path | `gpucore=1` pair; stage 3 and 4 cut core 2 most |
| A game function inside a capture calls a setter outside the list | `escape`: correct, but slow | counter; extend the list only with a `=2` proof |
| An item delta overlaps the context mask | the item is not built (GX path) | counted per reason; stage-2 lit parts write the cull word: put cull in the item, not in the context |
| A material input missing from the key of 2.6 | wrong material for some frames | `plchar=2` in every census scene and in `map_sweep --area`; the key is `npcmat`'s proven set |
| Shader path from frame 1 for item groups, GX fallback draw of the same group on the CPU path | z-fight between a base and its decal | groups registered as decided at the build; `vsh_accept.py` |
| Absolute blocks send registers again | GPU cost | `gxckheld` data says 16 K words = 0.2 ms; ids keep the texture-cache clears equal |
| CALL not as the probe model says | hang | stage 8 only after the probe; COPY is the default |
| `texetc1` + `vramtable` console failure | ETC1 not usable | not needed if stage 7 fits the textures |
| Lazy shadow and `gxsplit` fences (`GXF_RELEASE`, bbox, peek) | a stale `gx` at a fence | every fence calls `pl_sync` first; `gxsplit=3` |
| Stages 3 and 4 are large and touch `gx_split.c`, `gpu.c`, `gx_state.c` | merge conflicts between agents | stage 3 lands first and alone; 4 and 5 only add driver glue and records |
| Az under-reads ring and core-2 cost (9.0 ms real against 4.6) | wrong order of work | console A/B after every stage; decide from console rows |
| No console bound per owner exists (the `cb_shadow` ablation stopped the console) | stages 3 to 5 are ordered by Azahar bounds only | each stage's own console A/B is its proof; no `cb_*` run on hardware before the Azahar list check |
| The vertex probe is wrong | stage 6 could give nothing | stage 6 is gated on the repaired probe |

## 8. Honest ceiling for gor_01

| Budget | Today | After stages 1 to 9 | Margin against 16.7 |
|---|---|---|---|
| Core 0 | Con 21 to 24 work + 7.6 to 8.6 fence (Az 20.0) | Az about 9.5 to 10.5: 20.0 - 1.3 (nmapcov) - 2.6 (map) - 2.8 (NPC) - 0.9 (Mario, party, mobj) - 1.8 (shadows) - 1.0 (fence). Con about 12 to 14 | 3 to 5 ms standing; walking adds about 2 |
| Core 2 | Az 17.6; Con about 30 est. | Az about 7.5 to 9: 17.6 - 4 (map) - 3.5 (characters) - 2 (shadows) - 1 (vertices, CALL). Con about 12 to 15 | 2 to 5 ms; less if the render thread stays on core 2 |
| GPU | SP 34.2 (best row); D path 23.2 (tex16, VRAM, QTM), about 21.5 with `vshslim` | 21.5 - 2 (entry points, not proven) - 2 (all textures fast, est.) = about 17 to 20, if stage 2 reaches parity | none: 0 to -3 ms |

What the estimates rest on: core 0 uses measured bounds and a 1.2 ratio from two console rows. Core 2 uses S8 and S9
profiles and a 1.7 ratio from one indirect reading. The GPU sum assumes parity (not shown yet) and two estimates.

The GPU at 608x480 is made of fill about 9 to 10 ms (7 to 9 layers at 3.85 ns a pixel with fast textures), vertices
4 to 9 ms (not known better until the probe is repaired) and a rest of 4 to 9 ms that is not broken down. 16.7 ms is
not reached at this EFB size with the measures in this plan.

What else is needed:

1. **A smaller EFB** (stage 11). The top screen shows 400x240; the 608x480 EFB is reduced at the present. Fill scales
   with pixels: 480x384 saves about 3.5 ms, 400x304 about 5.5 ms, 304x240 about 7 ms (D measured 32.6 -> 21.1 at 304x240
   with slow textures). This changes edges and texture sampling over the whole picture: more than "a few pixels".
2. **Break down the 6 to 7 ms "other"** (`gpuprof` with fast textures, stage 0 vertex-place probe). Candidates: vertex
   and index fetch from FCRAM, the 563 draw set-ups, the clears and the screen transfer.
3. **Core 0 in heavier scenes** (pik_00: Mario logic 4.2 ms): the ray cache and `partyMain` on another core
   (`docs/archive/PORT_3DS_GAMEPAR.md`). Not a render item.
4. Early depth is not proposed: the PICA's early test is approximate and the draw order is the game's.

## 9. Owner decisions

1. **EFB size.** The GPU ceiling at 608x480 is 17 to 20 ms. May the port render the 3D scene at a smaller EFB (480x384 or
   400x304) as the 60 fps mode, with 608x480 kept as a 30 fps mode?
2. **Copy-target slots.** May the two 1 MB VRAM slots lend their memory to textures while no copy target is alive (the
   fixed table of 2026-12-01 becomes dynamic)?
3. **Order.** Stage 2 (GPU parity) and the core-2 cuts go before more core-0 work. Agreed?
4. **2D UI.** May 2D quads be placed on the CPU and drawn in runs (sub-pixel differences possible at sprite edges)?
5. **Render thread on core 1** (`gpucore=1`) as the SP default, if the console pair shows core 2 gains?
6. **ETC1.** Drop it from the plan unless stage 7 leaves bound textures in linear memory?
7. **Console time for stage 0** (about 10 min of probes, one `gpuprof` pair): go?

## Owner decisions (2026-12-03)

1. EFB size: the 60 fps mode may render at 400x304; 608x480 stays as a 30 fps mode.
2. Order: stage 0 probes, stage 1 winners to plain code, then stage 2 (GPU parity of SP with D) before stages 3-5.
3. Stage 1 go: tex16, vramtable, texqtm, gxsplitref, gxmacro, nmapcov=2, npaper become plain code; their switches are deleted; SP becomes the default path. vshslim stays a switch.
4. Approved: VRAM copy slots lend to textures (stage 7); 2D UI CPU-placed runs (stage 10); a console test of the render thread on core 1; ETC1 dropped for now.

## Stage 3 status (2026-12-03, branch `plmap`, Azahar LTO)

Built (switch `plmap`, ledger row in PORT_3DS_SWITCHES.md): the fused item event only. `PlItem` (port3ds/include/port3ds/plist.h), `pl_draw` (gx_plist.c), a state event with flag F_PL (gx_split.c: game side `gx_split_pl`, words side `dec_pl`), the batch's open and close split into a game-side part and a words-side part (gx_dlcache.c `gx_dlcache_pl_begin/_done/_w`), `gx_ret_apply_q` (delta to `gx` with no marks), `plmap=2` (GX state compare against the GX path's calls). Map glue: display-list parts only (`nmapPlDraw`, mapdrv.c). Coverage gor_01: 242 of 245 native parts a frame (3 batches not learned); pik_00: 312 of 315 (about 2 batches refused for a scrolling texture matrix: the GX path finds another batch). Lit parts, TEV-callback parts and the nmap fallbacks keep the nmap path.

Not built: the prebuilt absolute PICA blocks with ids, `pl_emit` (core 2 still runs ensure_state, vsh_state, route, uniform rows and the chunk draw per part), the capture sink and the lazy `pl_sync` (core 0 still applies the delta to `gx`, without marks), static uniform rows. The core 2 gain of the stage depends on these.

Results (Az, same build, seed=1, windows 121..241 after the warp, ms per frame): gor_01 busy 17.2 -> 16.0, dec 16.9 -> 17.2; pik_00 busy 19.2 -> 17.7, dec 16.5 -> 17.7; ring 176 -> 156 KB and 254 -> 230 KB. About 5 us a part saved on core 0 (not the 18.8 -> 3 of the design); core 2 is 0.3 to 1.2 ms worse (the delta apply moved there, one bat_same_state compare more).
Gates: `plmap=2 gxchunk=2` GX state checks 20515 / 18714 differ 0 (gor_01 / pik_00), gxchunk register compare differ 0; `determ_ab` 6 of 6 identical in gor_01 and pik_00.
GPU note from the stage 2 diff (attribute-buffer rewrites per draw, redundant face-culling and uniform rows): not touched here; the chunk path is `plat_gpu_chunk_draw` (`gxckheld`).

## Stage 3 part 2 (2026-12-03, branch `core2cut`): measurement, `pl_emit` not built

Measured first (Azahar LTO, gor_01, `plmap=1 gxbprof=60 gxthreadstats=60 seed=1`, window ending 541, net us per frame / calls, total 17.9 ms):
emit 3329/722, chunk 1316/241 (42.4 K words), rows 1718/472, vsh 1525/536, ens 1462/259, state 1230/954, idle 1657, disp 1034/1,
conv 1023/249, ncls 638/245, fn1 (nobj native draw) 651/204, route 1097/730, nctx 420/245, fn6 368/17, imm 159, ens0 + vsh0 + bend 135, nafter 31.
Events: 1017 a frame (state 713, imm 45), ring 202 KB.

Reading. About 245 map parts a frame go through `dec_pl`. Their share is about 4.7 to 5 ms of the 17.9 (est. from calls: chunk 1.3, ncls + nctx + nafter 1.1,
rows 0.8, vsh 0.8, route 0.4, state 0.8). The other 480 draws (nobj, nanim, immediate, shadows) cost about 7.5 ms (emit 3.3, ens 1.5, conv 1.0,
fn1 0.65, the rest of vsh, rows, route). That second group is stage 4 and 5 work, not stage 3.

Why `pl_emit` was not built. Every stage of the map-part chain is already keyed by ids: the class records hold the TEV, TEX and PIX block ids
(`gx_cls_install`, `oh_state_one` sends a block only when its id differs from the held id), `ens0` and `vsh0` cost under 0.1 us, the uniform rows are
compared as bit patterns (`vunif_u`) and the chunk is one prebuilt block. What is left is data movement that the held GPU state decides: 463 of 536
uniform rebuilds change the block (a new matrix or texture rows), so the rows words must still be written. The prior bound (CORESPLIT S9 and S10:
`ablate=nmapw` 1.9 ms, `nmapvr` 1.4 ms of core 2) is the most a warm skip can gain. A skip needs a key that includes the back end's held state
(`s_om`, `s_vg`), or blocks that are absolute and sent by CALL. CALL is `gxcall`, which is not viable as built (console 2026-12-03: the probe `gpuprobe probe=cmdlist` hangs the GPU at the first CALL case `cb_size8`), so `pl_emit` cannot rely on CALL.
Without it, a words cache would copy about 44 words a draw, as the chunk copy does today. No stage is large enough alone to cut under the 0.5 ms rule.
Next real cuts, in order: `gxcall` (dropped: the probe hung the GPU; only with a CALL form that passes) (the 42 K chunk words and the class blocks leave the list), class records for the non-map draws
(stage 4: `ens` 1.5 ms, emit 3.3 ms), stage 9 (`conv` 1.0 ms).

## Stage 4 status (2026-12-03, branch `c2nonmap`)

`plchar` is not built. The owner table of `gxbprof` (60FPS_PATH, "Core 2 non-map cut") puts the non-map draws at 9.4 ms of 16.3 ms of core 2:
nanim 5.6 ms (204 draws), shadows 2.4 ms, immediate 1.4 ms. `ens` for them is 1.4 ms, which is what a character material record removes. Cheaper cuts were
built first under `c2cut` (delta uniform rows for non-map draws, u16 nanim conversion): -1.05 ms in Azahar, same pixels. The material records still
need the game-side key of 2.6 in `animdrv.c`.

## Stage 5 status (2026-12-03, branch `plshadow`): not built, bound measured

`plshadow` is not built. No code changed; this section is the evidence.

State found. `gxmacro` is plain code since stage 1, so a shadow is already one call event (`w_macro`): one matrix, the TEV register 0 and the
material colour as inputs, the three passes' constant state as baked deltas (`shvPass0..2`), the draws replayed from a recorded template.
What stage 5 still adds over it is (1) the three deltas applied to `gx` lazily (`pl_sync`) and (2) a `pl_emit` on core 2 that sends
prebuilt absolute blocks.

Measured bound (Azahar, release CIA of the main checkout, gor_01, `seed=1`, windows 121..241 after the warp, same build, `ablate=shvol` skips the
whole shadow loop: no matrix, no setters, no list calls), ms per frame:

| Config | core 0 busy | core 2 dec |
|---|---|---|
| A `seed=1` | 17.2 | 16.9 |
| B `seed=1 ablate=shvol` | 16.9 | 14.4 |

- Core 0: all shadow work, including the three delta applies of `mac_state_g`, is 0.3 ms in Azahar. The lazy delta cannot reach 0.5 ms. It also
  puts a debt check in every GX consumer for at most 0.1 ms, so it is not worth the risk.
- Core 2: shadows are 2.5 ms (gxbprof owner `macro`: rows 0.74, emit 0.56, replay self 0.42, vsh 0.25, route 0.19, ens 0.15). Each shadow is three
  batches (one per pass: 3 or 4 lists as one chunk), each with `w_begin` (`gx_draw_batch_begin`: ens, vsh_state, route, uniform rows) and
  `w_close` (`plat_gpu_chunk_draw`), about 46 us a pass, the cost of a map part. Part of it (rows, emit) is cut by `c2cut=1` (macro 2.37 -> 1.87 ms in
  the c2nonmap measurement), which is not stage 5 work. A further cut needs the `pl_emit` of 2.4: absolute blocks per (variant, pass) and the held
  model (`s_om`, `s_vg`) set from the item. That is the same piece stage 3 part 2 found unbuilt, and it is the shared prerequisite of stages 3, 4 and 5.
  A words memo keyed on the held state does not work for shadows: every shadow changes all four clip rows, and which rows are sent depends on
  the held rows, so the sent-row pattern is not constant.
- The `cb_shadow` console crash: commit 8d392e59 (`c2abort`) found a kernel prefetch abort at 08000000 on core 2, not a GX state fault; the
  guards it added are in. The check "later draws see the same state with lazy deltas" is moot while the deltas stay eager. If `pl_sync` is built
  later, run `plshadow=2` (GX state compare as `plmap=2`) and `gpu_cmd_diff.py` A against B of the frame after `shadowDisp`.

Decision: build `pl_emit` once (blocks, held-model hand-over, `plmap=2`-style register compare through `pica_model`), then stages 3 to 5 each add
items on it. Stage 5 alone is under the 0.5 ms rule on core 0 and has no cut on core 2 without it. Azahar runs used: 2 of 6.

## Stage 0 status (2026-12-03, branch `worktree-agent-a274bad8663ab1122` from `port3ds` 9bb4e09e): code only, console not run

Built (dev build, one compile, no new warnings); 6 Azahar runs, all `seed=1`.

1. Probe repair (`port3ds/plat/gpuprobe_mode.c`). Cause of the broken table (reading of the old code and the 1.3 numbers): `C3D_GetDrawingTime` does not
   update for a frame with no draw, so the old "empty" frame returned the time of the frame before it, and `lo` (least of three) picked up an earlier `hi`.
   Every costvtx row now measures its own short frame (one triangle, 3 vertices: a frame with a draw) and its own 30,000-vertex frame, 3 times each, least of each
   kept; the note prints all six raw times. `hi <= lo` prints `ERROR` (not 0 ns) and counts as skipped.
2. New rows (all in `cost_vertex_extra`, run after every other probe group, so a hang loses only later rows): `costvtx_lin` (reference, shader of
   `costvtx_slim_tex1`), `costvtx_idx_reuse` (triangle t uses vertices t, t+1, t+2 mod 10,000, u16 indices), `costvtx_vram` (vertex buffer in a VRAM texture's
   memory, filled by `C3D_TexLoadImage`, a GPU copy; the CPU never writes VRAM), `costvtx_qtm` (QTM, hardware only; the buffer's physical base is set by hand),
   `costvtx_min` (new `port3ds/shaders/probe_min.v.pica`, 17 instructions: position 5, colour 2, texcoord 0 6, three output moves, `end`; `check_vsh.py` passes;
   embedded as `probe_min_shbin`; the count was not checked with a picasso listing). Select with `probe=costvtx_vram` etc.; no new switch (no ledger row).
   Azahar sanity (run 1, 3dsx, `probe=costvtx*`): every row reads 0.0841 ms for both frames (Azahar's drawing time is constant), so all rows print `ERROR`
   as designed, `costvtx_qtm` `SKIP` (emulator), nothing faults; so only the paths ran, not the numbers.
3. Counter `vchg` (`NOBJ_VCHG` in `nanimDrawBody`, `nobj_note_vchg` in `gx_nobj.c`): per pose, a hash of `vtxArrayPos` + `vtxArrayNrm`, once a frame; changed
   when the pose is new, was not drawn last frame, or the hash differs. Debug mode and `gxthreadstats=N` only; off: one load and branch. Own log line
   `nobj vchg frame N: per frame X of Y draws ...` after the `nobj frame` line (the nobj line itself is at the log line length limit; a vchg part there was cut).
   Results (draws a frame, changed a frame): gor_01 standing (windows to frame 421, 5 draws) 0 of 5; gor_01 walk (frames 541 to 901, 204 to 225 draws) 30 to 38,
   14 to 17 %; battle (`map=gor_01 battle=1 btlauto=perfect`, windows 661 to 961, 62 draws) 25 to 39, 41 to 61 % (61 % in 5 of 6 windows).
   Reading for stage 9: map scenes (and the pre-battle scene) are under half (about 15 %); the battle is over half. Stage 9 is worth building only for the map
   walk case (conv 0.7 + imm 0.6 + w_nanim 0.2 ms core 2, gain scaled by 85 % unchanged); it does not pay in battle. The owner decides.
4. `cb_shadow` (gor_01, `determ seed=1 gpudump=600`, SP path, default against `ablate=cb_shadow`, `gpu_draw_state.py` plus an aligned draw compare):
   615 draws become 500: exactly one block of 117 draws is removed (the shadow pass: logic op 9 or cull 1 or blend 98980000, tev 000E0000,
   untextured RGBA8 8x8 draws). Every other draw keeps identical vertex shader, attribute format, fragment, blend, depth-colour mask, cull, viewport, TEV state; 6 command
   lists in both. So in Azahar no GX/PICA register state set in `shadowDisp` is inherited by a later draw (the next draws set their own). Two differences
   remain: the removed draws change the texture placement of 29 later draws (u0 in QTM in the default run, in linear memory in the ablated run: the texture arena
   fills in another order) and the attribute-buffer and texture addresses move (noise). The console abort is therefore not explained by the lists. Open
   suspects, not testable in Azahar: the texture or arena placement change (QTM against linear), or CPU-side state outside the list (the `cb_shadow` skip also leaves
   `shadowCharShadowDisp_Collision` unrun, shadow entries stay unplaced, and the CAMERA_SHADOW view swap in `shadowBegin`/`projShadowEnd` is skipped). Before the console
   step: use a variant that skips only the shadow draws (not the collision and projection code), or pin the texture placement.
5. Manifest `tools/port3ds/console_session/stage0.json` (OWNER-GATED, GPU-risky steps last): Z0 install, P1 safe rows, V1 vshslim on SP with `gpuprof=32`,
   P2 vram, P3 qtm, P4 min (one step each). The CMD (cmdlist, thru) and `lists` probes of the Stage 0 list are not in it.

## Stage 7 status (2026-12-03, branch `vtdyn`)

**DONE (2026-12-03, branch `vtdynplain`): the switch `vramtabledyn` is removed; lending is plain code.** Console result
(vtdyn_1203c, vsync=0): gor_01 GPU 26.3 -> 22.6 ms, 32.2 -> 34.3 fps, linear bound 1438 -> 0 KB/frame; pik_00 GPU 29.4 ->
23.6 ms, 28.5 -> 29.9 fps, 1418 -> 0 KB; no crash in 4 runs. A resolution change leaves lent arenas alone (the copy-target
region is built once; the change moves only the EFB rows and the tier blocks, which `plat_vt_tier_changed` drops and
rebuilds). The text below is the record of the build as a switch.

Built, switch `vramtabledyn=1` (default 0), ledger row in PORT_3DS_SWITCHES.md, console manifest
`tools/port3ds/console_session/vtdyn.json` (OWNER-GATED, not run). Azahar used 6 runs.

Findings and changes:

- **The `textier` bound fields printed 0 for two reasons.** (1) A retained SP texture block (gxone id) is encoded once, so
  `oh_tex_prepare` saw a texture once, not once a frame; `one_put` in `gpu.c` now counts every send of a texture block as
  a bind. (2) Native records (gxsubmit) never call `C3D_FrameEnd`, so the tier's frame step (`vt_frame`: census line,
  heat, promotion, eviction) did not run after the first native frame. In SP the tier was frozen at its boot-time
  contents (the first run printed `textier` only up to frame 120). `plat_vt_frame_native()` (called at the end of the
  native record in `gpu.c`) runs it. Without the switch it runs census, heat and zombie reaping only (no promotion, no
  change to the default); with `vramtabledyn=1` it also promotes and lends.
- **Lending.** `vt_lend_step`: a big slot (512 KB and up; the two 1 MB slots) with no live copy target for 120 frames
  becomes an arena (`VT_LENT0`, 2 arenas, memplace.c `plat_vtable_lend`). `vramtexmax` defaults to 1024 KB with the
  switch (the 2 MB format-0 target and the stereo snapshot stay out).
- **Take back.** `plat_vtable_ct_alloc` (game thread) finds no free slot, takes a lent slot, and calls
  `plat_vt_slot_reclaim`: `plat_gpu_sync()` (GPU done with everything queued), textures of the arena go back to their
  linear copy (data pointer, epoch bump so retained blocks encode again, unit rebind), the arena is removed, then
  `plat_gpu_sync()` again (a record already on its way with the old address is done) before the target gets the slot.
  Nothing writes VRAM from the CPU: promotion is still the GX copy. A slot lock in memplace.c orders the game thread
  (alloc, free) and the render thread (lend); it is not held while waiting for the GPU. Open risk: the eviction runs on
  the game thread while the render thread is idle after the first sync; a record built by another thread in that
  window is protected only by the epoch check. Console check: pause menu in gor_01, then `[CRASH]`/hang lines.

Gates (Azahar, release CIA, `vramstats=60` on both sides):

| Gate | Result |
|---|---|
| `determ_ab` gor_01, `""` against `vramtabledyn=1` | 6 of 6 identical (build before the native hook) |
| `determ_ab` pik_00 | 6 of 6 identical (same build) |
| gor_01 B again with the native hook (A shots from the first run) | 6 of 6 identical (cmp) |
| Pause menu (START at warp + 300, B closes) with copy targets returning | no crash; `copy-target slots in use 1024 KB, taken back from the tier 1`; arena 3136 -> 2112 KB; the textures went back to linear and were promoted again (`promoted 16`, `evicted 122` at frame 840) |
| gor_01 KB bound per frame from linear | A (build before the hook, frame 120, the last census it printed): 1,413 KB linear (636 VRAM, 406 QTM). B: 264 KB at frame 180 (lending starts), **0 KB at frames 240, 300, 360, 600, 660** (VRAM 825 KB + QTM 1,024 KB; later 2,697 + 933 KB). Frames 420 to 540 and 720 to 840 show 34 to 1,735 KB: textures that were just created or re-created after the map load and the pause (`no room` 127 to 480 at 480 and 780 to 840: the tier is full there, 3.1 MB of VRAM + 1 MB QTM against 5 MB alive) |

Not done: pik_00 with the native hook (cap of 6 runs); A after the hook (the default only counts). The census of A against B
on the same build is therefore not a pair; the console manifest gives it (`V0`, `V1`, `vramstats=60`). Texture sets above
about 4 MB alive still leave some KB linear (the next step is ETC1 for CMPR, plan step 3). GPU ms is a console
question.

## Stage 10 status (2026-12-03, branch `worktree-agent-a4a8cfd93697f4c1a`): not built, bound measured

`plui` is not built. Code change: measurement key `ablate=ui2d` (`port3ds/game/ablate.c`, `gx_pipe.c` `GXEnd`): every 4-vertex `GX_QUADS` primitive
(sprites, glyphs) is not drawn; the setters (matrix, texture, TEV) still run. This is the draw cost of all 2D quads, an upper bound for the draw part only.
The upper bound of the setter part is not measured (a matrix load that moves to the CPU still needs its texture load).

Measured (Azahar release CIA of this branch, `gxbprof=60 gxthreadstats=60 seed=1`, windows 121..241 after the warp, `gx_perf_ab.py`, ms per frame;
core 2 = dec - wait, because `gxbprof` inflates dec):

| Scene | core 0 busy A -> B | core 2 (dec - wait) A -> B | ring KB A -> B |
|---|---|---|---|
| gor_01 | 17.5 -> 17.4 | 17.5 -> 17.3 (bound 0.2) | 174 -> 166 |
| pause (286 sprites) | 12.6 -> 11.2 (bound 1.4) | 12.8 -> 9.8 (bound 3.0) | 127 -> 74 |

Reading. gor_01 (14 to 33 sprites) is under the 0.5 ms rule on both cores: `plui` has no gain where 60 fps is decided. The pause menu is over 0.5 ms
(3.0 ms core 2), but its core 2 time is 12.8 ms and its core 0 time 12.6 ms, both under 16.7 ms, so no 60 fps gain follows. Real `plui` gain is
less than the bound: the quads still draw (vertices and indices stay; only draws and matrix events merge, 251 draws -> about 12 % fewer by nspr, more
with CPU placement). Azahar runs used: 4 of 6 (2 scenes x A/B). Not enough runs left for the determ A/B and measurement of a built `plui`.
Decision: stop at the bound. Revisit only if the pause menu or a text-heavy battle UI becomes a console 60 fps limit.

## Stage 6 status (2026-12-03)

### Console numbers (build #1184, `gpuprobe=cost`, repaired rows, `stage0_1203c`)

| Case (30,000 zero-area triangle vertices) | ns per vertex |
|---|---|
| unlit, 3 texture units | 169 |
| lit | 304 |
| `vshslim`, 1 unit | 78 |
| `vshslim`, no unit | 49 |
| `vshslim`, lit, 1 unit | 212 |
| lit, no unit | 174 |
| vertex buffer in linear memory / in VRAM | 78 / 78 (the place does not matter) |
| `idx_reuse` (3 x index reuse) | 26 (a post-transform vertex cache exists: 3 x reuse costs 1/3) |

The QTM vertex buffer (probe step P3) and the 17-instruction `costvtx_min` shader (P4) HUNG the GPU. Do not run them
again: the stage 6 bound comes from the `vshslim` rows (78 and 49 ns), not from `costvtx_min`.

In the game (SP default path, gor_01, `vsync=0 gpuprof=32`): default GPU 28.5 ms (26.2 fps); `vshslim=1` GPU 33.3 ms
(23.9 fps). gor_01 draws about 52.7K vertices a frame: 8.9 ms at 169 ns, 4.1 ms at 78 ns.

### Why `vshslim` loses on SP (cause, from the logs)

The shader is faster; the list is not. The gpuprof pass tables of V1.gor_01.SPA and SPB (per frame):

| Pass | SPA default | SPB `vshslim=1` |
|---|---|---|
| main pass (736 draws, 56.4K vertices) | 20.5 ms, 60 chunks | 15.0 ms, 480 chunks |
| `rt 0x0` (no draw: list ends, flushes, waits) | 6.1 ms | 9.9 ms |
| `rt 512x1024 depth 0 blend 0 tex 1` (1 draw) | - | 5.3 ms |
| `blend 1` pass (4 draws) | - | 1.4 ms |
| GX entries a frame | 4.0 (3 lists over 128 words) | 22.0 (12 over 128 words, 9 up to 128 words) |
| `gxonehop` line: `unif ops`, `runs` a frame | 1, 1 | 37, 37 |

So the vertex work drops by 5.5 ms (20.5 to 15.0), as the probe says, and 10 ms of list overhead comes back. The cause
is in `port3ds/plat/gpu.c`: with `vshslim` the bools `tg0`-`tg2` are part of `vsh_bool_bits`. When the unit pattern of a
uniform block differs from the last block's, `oh_const_lit` calls `oh_op`, which records a `CMD_OH_UNIF` with `oh_put`;
`oh_put` (gxonehop=1) goes through `rec_put`, which closes the open run (`oh_close`). With `gxchunk` each run is a
command list of its own, ended with `pica_enc_list_end` (framebuffer flush, a GPU idle gap before the next list). The
replay then sets the bool through citro3d (`oh_apply_unif`, `vsh_bool_set`), which dirties citro3d, so the next draw
also runs `C3Di_UpdateContext`. gor_01 changes the pattern 37 times a frame (default: 1, the `lit` bool). Not a GPU
drain on a bool register: each pattern change costs one command list (about 0.27 ms of GPU each: 10 ms / 37).

Counters (Debug counter added): the `vsh variants per frame` line prints, with `vshslim=1` or `vshent=1`, the
uniform blocks that changed the texture-unit pattern (`vchg`), the entry writes, `unif ops` and `runs`. Expected:
`vshslim=1` 37 / 0 / 37 / 37; `vshent=1` about 37 / 37 / 1 / 1 (a pattern change is one word, no op, no list end).

### Design built: `vshent` (switch, default 0)

- `port3ds/shaders/gx.v.pica`: `main` is unchanged (bools). New procedures `sh_core` (position, colour, light block,
  the register set-up before the texture units), `sh_u0` to `sh_u2` (one unit each), `sh_cpu`, and four entry points
  that call them: `ent0` (no unit), `ent1` (unit 0), `ent3` (units 0-1), `ent7` (all units). Each entry writes the six
  outputs once after the join, with the same outmap as `main` (one DVLE set from one source file), so a change of
  entry changes no output configuration. A mask without an entry uses the next entry that covers it (a unit that
  runs on dead rows gives (0, 0, 0, 1), as a skipped one does). Instructions: under the 512 limit (a 5th entry made 513).
- `tools/port3ds/check_vsh.py`: checks the output discipline per `.entry` procedure.
- `gpu.c`: `vsh_ent_of` picks the entry from the same rows `vsh_bool_bits` tests; `oh_const_lit` only remembers it
  (`s_om.ent_want`); the draw (`oh_draw`, the immediate-list draw) writes `GPUREG_VSH_ENTRYPOINT` with the entry's
  `mainOffset` before the packet when it differs from what the record's words set (`ent_gpu`; -1 at a record's
  start). The stereo mark writes it too. With `vshent=1` the tg bools stay true, so no bool changes except `lit`.
  Needs gxonehop=1 and gxstereo below 3, else it logs and turns itself off.
- Not done: outmap per variant (dropping texcoord1/2 outputs). The outmap stays constant, as the design says. The
  17-instruction `main_t0` entry is not built: `costvtx_min` hangs the GPU on the console, so no bound exists for it.
- Entry offsets: picasso makes one DVLE per file, so `tools/port3ds/vsh_entries.py` assembles the source once per `.entry`
  at configure time and writes `gx_entries.h` (`VSH_ENTRY_ent0` ...); `gpu.c` includes it.
- Gate (Azahar, 3 runs after the first 4): defaults already are gxonehop=1 and gxstereo=0 (SP path), so A is "" and B is
  "vshent=1". Run 1 (vacuous, 4 runs): `vshent` was off (offsets read from DVLE 1-4). Run 2: `vshent: entries at 403 417 431 445`;
  gor_01 6 of 6 identical, pik_00 0 of 6 (about 3000 pixels, max channel difference 197, bbox x 85-607, y 84-309). Cause:
  the entry write was only in two of the draw emitters; the chunk (`gxchunk`) call site did not write it, so chunk
  draws ran the entry of the last single draw. Fix: `oh_ent_flush()` before `oh_unif_flush()` in `oh_draw` and at the chunk
  call site. Run 3 (pik_00 B only, A shots reused): 6 of 6 identical, `vsh variants per frame` 86 pattern changes, 87 entry
  writes, 1 unif op, 1 run (vshslim=1 had 37 ops and 37 runs on gor_01). gor_01 was NOT rerun after the fix (its identical
  result is from the build before it), and `gx_perf_ab` was not run (no Azahar runs left): both go to the owner/next run.
  Next: console manifest `tools/port3ds/console_session/vshent.json` (OWNER-GATED).

Expected effect if the list overhead disappears and the vertex gain of `vshslim` stays: the default 28.5 ms becomes about
28.5 - 5.5 = 23 ms GPU. The console decides.
