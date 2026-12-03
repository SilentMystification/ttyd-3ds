# QTM, VRAM and the FCRAM bus: placement plan

Scope: what the port puts in the New 3DS extra RAM ("QTM", 2 MiB for the application at `0x1E800000`) and in VRAM (6 MiB), why, and how each choice is measured. Written 2026-11-23. Background: [PORT_3DS_PLAN.md](PORT_3DS_PLAN.md) section 5.7, [GC3DS_LIBRARY_NOTE.md](GC3DS_LIBRARY_NOTE.md) (the placement API), [PORT_3DS_60FPS.md](PORT_3DS_60FPS.md) (lever 6).

## Rules for this plan

- **Nothing is assumed about speed.** Whether QTM is faster or slower than cached FCRAM, whether the PICA can read it, and whether VRAM reads are cheaper for the GPU than FCRAM reads are console measurements. A separate benchmark CIA measures them (CPU bandwidth and latency per core and working-set size, cache attributes, flush cost, GPU reads from and writes into QTM, coherency, and CPU-against-GPU contention on FCRAM, QTM and VRAM). The console tests below run after it.
- **Default placements do not change until those numbers exist.** Everything added here is registered at the tier it has today and moves only with a switch.
- Azahar has no cache model and no bus model. Its data samples are an access-frequency ranking, and its runs show only that a placement works and that the picture is unchanged.

Owner decisions recorded here (2026-11-23):

| Question | Decision |
|---|---|
| Game textures in VRAM | Wanted. Order: format census, compact exact formats, then the VRAM tier. Target: all hot textures of a scene in VRAM |
| EFB size | A 512x608 render target with the existing 512x1024 texture view is approved (design below). The GX agent implements it; `gpu.c` and `stereo.c` are its files |
| EFB colour as RGB8 | Rejected: the game uses destination alpha (findings below) |
| 16-bit depth | Investigate only; no default changes |
| Native 400x240 rendering | Not now; only if later performance work needs it |

## 1. What is in QTM today

The CIA's ExHeader maps `1e800000-1e9fffff` read/write (`port3ds/rsf/ttyd.rsf`). `plat/memplace.c` packs the registered placements into it at boot. The HUD's `QTM 1600/2048` counts reserved budgets, not bytes in use:

| Placement | Budget | In use | Who touches it | Why it is there |
|---|---|---|---|---|
| `gx record` | 1024 KiB | 2 x 512 KiB (`plat/gpu.c`, `RECORD_BYTES`) | the game thread (core 0) writes one record per frame, the render thread (core 2) reads it; 170 KiB of it per frame in gor_01 (build #484; 409 KiB before state deltas) | the largest per-frame CPU-to-CPU stream; the plan's first candidate. `place=gx_record:heap` moves it out |
| texture pool (`texqtm=1` only) | the rest: 1024 KiB (2048 KiB with `place=gx_record:heap`) | the QTM arena of the texture tier (section 6) | the GPU samples it; the render thread copies textures into it | the PICA reads QTM at VRAM speed (section 4) |

Layout since branch `qtmtex` (2026-12-02): the dead `gx state` and `audio state` reservations are gone and the `log` (320 KiB, cold) is in the normal heap, with or without `gpuplace`. With `texqtm=0` the QTM holds the 1024 KiB `gx record` and 1024 KiB are free. With `texqtm=1` the free part is the texture pool (at least 960 KiB wanted; 1024 KiB now). The boot log has one line: `[MEM] QTM layout (KiB of 2048): gx record 1024, texture pool 1024, free 0`. The HUD's `QTM` count includes the pool.

In the data samples below, QTM gets 0 to 1.8% of the sampled accesses (the record, written by `memcpy` and read by `render_record`).

## 2. Measured hot data

Method: `pc_sample.py --data` through Azahar's GDB stub: at each stop the load or store instruction under each thread's PC is decoded and its address is named from the ELF's data symbols, the `[MEMMAP]` lines and the thread stacks. 150 s per scene from frame 841, one stop every 0.4 to 0.7 s (the stub is slow), default switches plus `memmap gxthreadstats=60 wdog=100000`. Scenes: `gor_01` (story 30), a battle (`gon_02`, `battle=1 btlauto=perfect`), `aaa_00`. Build #484. A thread parked in a wait is not counted.

The samples are few (108, 222 and 153 data accesses), so a share is good to about +-5 points and anything under 2% is noise. An earlier 300 s run of the same tool in the `gor` area (672 accesses, build of 2026-11-22) agrees with them and is the fourth column.

Share of sampled data accesses by region:

| Region | gor_01 | battle | aaa_00 | gor area, earlier run |
|---|---|---|---|---|
| thread stacks (game thread first) | 24% | 20% | 18% | 17% |
| static data of the image (`.bss`, `.data`) | 21% | 27% | 22% | 28% |
| literal pools and tables in `.text`/`.rodata` | 18% | 18% | 18% | 10% |
| libctru heap (display-list cache, vertex streams' tables, record ring) | 16% | 8% | 7% | 0.2% |
| game heap 1 (map data) | 11% | 1% | 18% | 20% |
| game heap 0 | 5% | 14% | 0% | 4% |
| smart heap (animation data) | 2% | 0.5% | 0.7% | 12% |
| linear heap | 4% | 10% | 15% | 9% |
| QTM (`gx record`) | 0% | 1.8% | 1.3% | 0% |

The linear-heap accesses are the log writer scrolling the bottom screen's console (`newRow`), which these runs caused themselves with `gxthreadstats=60`; a normal run logs almost nothing.

The top entries, all scenes together:

| Entry | Size | Share | Threads | Functions |
|---|---|---|---|---|
| game thread stack (the range it uses) | 14 to 18 KiB | 16 to 19% | game | `gx_call_list`, `tev_compile_pass`, `plan`, `draw_from_reader`, `plat_gpu_vsh_draw` |
| `s_state` (the PICA state being built, `gpu.c`) | 728 B | 4 to 7% | game | `memcpy`, `memset`, `plat_gpu_set_state` |
| `gx` (the GX state) | 5 KiB | 0 to 10% | game | `draw_from_reader`, `gx_draw_vertices` |
| `gpuCmdBufOffset`, `gpuCmdBuf`, `C3D_FVUnifDirty`, `s_vunif` (citro3d and uniform state) | 1.7 KiB | 5 to 9% | render | `GPUCMD_Add`, `C3D_UpdateUniforms`, `vsh_apply_const` |
| render thread stack | 10 KiB | 1 to 4% | render | |
| audio thread stack, `sBus` | 10 KiB, 5.6 KiB | 3 to 5% | audio | `salPcProcessPb`, `snd_handle_irq` |
| `gameheap1+0x1c000..0x21000` (aaa_00: collision data) | 24 KiB | 14% in aaa_00 | game | `hitCheckVecFilter` |
| everything else | | 1 to 4 samples per 4 KiB page | | spread over game heaps 0 and 1, the smart heap and the libctru heap |

No entry is touched by two threads on different cores often enough to show (the "shared data" list of the tool is empty in all three scenes).

**Conclusion.** There is no concentrated hot buffer to move. The hot set (game stack, GX and PICA state structures, citro3d's statics, the audio stack and bus, in one scene a collision block) is about 60 KiB. It stays in the caches (16 KiB L1 data per core, the 2 MiB L2), so the RAM under it does not matter. The rest of the accesses are flat over about 8 MiB of game heaps: no 2 MiB of it is hotter than the rest, and moving a heap would mean changing the game's allocator. Under the owner's rule above, QTM is therefore not expected to speed up the CPU by itself. What it can still do is section 3's point: carry traffic that would otherwise load the FCRAM bus.

Candidates that remain, each to be decided by a console A/B:

| Candidate | Size | Why it could matter | State |
|---|---|---|---|
| `gx record` (in QTM today) | 1024 KiB | 170 KiB written by one core and read by another per frame (gor_01): more than L1, a small part of L2 | A/B by `place=gx_record:heap` |
| `gx ring` (`gxthread=1/2`: the GX call record core 0 writes and core 2 translates) | 4096 KiB by default | the same kind of stream, larger; too big for QTM unless `gxthreadkb` is small | registered now, heap; `place=gx_ring:qtm` with `gxthreadkb=256` |
| `gx index` (the records' index arenas) | 768 KiB | the CPU writes 50 to 150 KiB of indices per frame and the GPU reads them: only useful in QTM if the PICA reads QTM | registered now, linear; `place=gx_index:qtm qtmgpu` |
| game thread stack | 64 KiB would do | the most accessed data, but cache-resident | not built: needs a stack switch at boot; only if the benchmark shows QTM beating cached FCRAM at L1-miss latency |
| collision data, animation data | several MiB per map | flat, map-dependent | not built: they live in the game's heaps |

## 3. FCRAM traffic census

The owner's idea: QTM and VRAM are separate memories, so traffic moved into them stops competing for the FCRAM bus (CPU, GPU, LCD controller and DSP all use it). This is the per-frame FCRAM traffic by source, from the code and the counters of PORT_3DS_60FPS.md (gor_01 where a number depends on the scene; mono; 60 Hz). "Estimate" marks numbers derived from sizes, not counted.

| # | Source | Per frame | Kind | Can it leave FCRAM? |
|---|---|---|---|---|
| 1 | **GPU texture reads.** Every game texture is in linear FCRAM (`C3D_TexInit`, `gpu.c` `plat_gpu_tex_create`). Bound per frame: see the `vramstats` table in section 6 (an upper bound: each bound texture read once in full; a minified texture without mip levels can be read more than once, a small or magnified one less) | **3.5 MB bound** in gor_01 (182 textures; 1.7 to 1.9 MB in the battle and in aaa_00) | GPU read | **VRAM** (the tier of section 6); 1.5 MiB free today, 3.1 MiB after the EFB change |
| 2 | **LCD scanout.** `gfxInitDefault` puts the framebuffers in linear FCRAM: top 240x400 BGR8 (288 KB, double buffered), bottom 240x320 RGB565 (154 KB, the console) | 442 KB at 59.83 Hz (26 MB/s); +288 KB in stereo | LCD read | the top screen's buffers could be in VRAM (`gfxInit(..., true)`: 576 KB of VRAM, 864 KB with the right eye). The pause screen greys the frame on the CPU and VRAM is mapped read-only, so that path would need the GPU. The bottom screen is drawn by the CPU and stays |
| 3 | **Display transfer** of the 240x400 screen target (VRAM) into the top framebuffer (linear) | 288 KB written; twice in stereo | GPU write | leaves with the framebuffers of row 2 |
| 4 | **Vertex streams** of the shader path (linear, 6 MiB budget): the lists drawn this frame, 27.9 K list vertices and 1.4 K immediate ones in gor_01 | 0.4 to 0.7 MB (estimate: 12 to 24 bytes a vertex) | GPU read; CPU write only when a list is first cached | VRAM is not possible for data the CPU writes every frame; cached streams could be copied there like textures, but they are larger than the VRAM left. QTM only if the PICA reads it |
| 5 | **Index arenas** (linear, 2 x 384 KiB): the indices of the frame's shader-path draws | 50 to 150 KB written by core 0 and read by the GPU (estimate) | CPU write, GPU read | QTM only if the PICA reads it (`gx index` placement) |
| 6 | **citro3d command buffer** (linear, 2 MiB, half active): 536 draw commands, states and uniforms in gor_01 | 155 KB (counted: `vramstats`) | CPU write (core 2), GPU read | QTM only if the PICA reads command lists from it. With prebuilt PICA command lists per display list (the GX rework) most of this becomes static GPU-read data |
| 7 | **Render record** (QTM in the CIA) | 170 KB written and read | CPU | already off FCRAM; `place=gx_record:heap` puts it back for the A/B |
| 8 | **CPU traffic of the game and the GX front end**: cache misses over the game heaps, the display-list cache (8 MiB), list bytes (355 KB of GX lists per frame in gor_01) | unknown; 1 to 3 MB is a guess from the sizes touched | CPU | needs the ARM11 performance counters (cache-miss counts) from the benchmark's API. No single buffer stands out (section 2) |
| 9 | **EFB copies** (`GXCopyTex`) | none while the targets are in VRAM; a target that fell back to linear memory is written by `TextureCopy` | GPU write | stays in VRAM as long as VRAM has room |
| 10 | **Stereo** (slider up): the colour snapshot `s_snap` is a 512x1024 RGBA8 texture in linear memory (`stereo.c:128`): the shown rows are copied into it and both eyes sample it | 1.6 MB written, up to 3 MB read (estimate: 480x800 pixels per eye) | GPU write and read | VRAM, once the EFB change frees room (1.19 MiB as 512x608 with the same view trick) |
| 11 | **DSP** (NDSP wave buffers in linear memory) | 2 KB (32 kHz stereo 16-bit) | DSP read | no (the DSP reads linear memory only); negligible |
| 12 | **DVD and ARAM DMA** | 0 in a steady scene; a streamed music track refills its ring at about 0.5 KB per frame | CPU | load time only |

Ranking for a mono frame: texture reads (1), then scanout plus the display transfer (2, 3: 730 KB), then vertex and index streams (4, 5), then the command buffer. In stereo the snapshot (10) is the largest by far.

What can move, and the bytes per frame it takes off the FCRAM bus:

| Move | Per frame | Needs |
|---|---|---|
| Hot textures to VRAM | up to the bound bytes of row 1 | the VRAM tier (built, default off) and room: compact formats and the EFB change |
| Top framebuffers to VRAM | 576 KB (288 scanout + 288 transfer) | 576 KB of VRAM; a GPU path for the pause screen |
| Stereo snapshot to VRAM | 1.6 to 4.6 MB, stereo only | 1.19 MiB of VRAM (after the EFB change) |
| Index arenas, command buffer to QTM | 0.2 to 0.4 MB | the PICA reading QTM (benchmark) |
| Render record in QTM (today) | 0.2 to 0.35 MB of CPU traffic (written once, read once) | nothing; the A/B says whether it helps |

Whether any of this buys frame time is the benchmark's contention test (CPU against GPU on FCRAM, on QTM and on VRAM): if the GPU's FCRAM reads do not slow the CPU measurably, only the GPU-side gain (VRAM against FCRAM read speed) is left.

## 4. Data shared between CPU and GPU

Does the PICA read QTM? **Yes (console, 2026-11-30 `qtmbench`, 2026-12-02 `gpuprobe=cost`).** The PICA reads textures, vertex buffers, index buffers and command lists from QTM correctly (0 bad pixels), texture reads from QTM are as fast as from VRAM (3.82 to 3.89 ns a pixel for every format, against 6.0 to 8.0 ns for linear FCRAM) and they do not load the FCRAM bus. Writing into QTM with the GPU (`GX_TextureCopy`) gives wrong data, so the CPU fills QTM (`memcpy` and `GSPGPU_FlushDataCache`). What is known:

- Azahar: the probe's `GX_TextureCopy` between QTM and linear memory fails in both directions (PORT_3DS_TESTING.md, "Hardware probe"), but its GPU does read index buffers and (with `texqtm=1`) textures from QTM: the gor_01 shots are byte-identical to the default's (section 10). Azahar does not model memory speed.
- libctru's `osConvertVirtToPhys` maps `0x1E800000` to physical `0x1F000000`, so a QTM address can be written into a GPU register (a texture's `data` pointer works as it is).
- The placement table refuses `GPU_READ`/`GPU_WRITE` placements in QTM unless the switch `qtmgpu` is given (`gpuplace` and `texqtm` imply it); `DSP` placements never go there.

If the PICA reads QTM, the candidates are the per-frame CPU-written, GPU-read buffers: the index arenas (768 KiB, registered as `gx index`), the command buffer (citro3d allocates it itself with `linearAlloc`; it needs a hook in the renderer), and the immediate-mode part of the vertex streams. Static GPU data (textures) belongs in VRAM first, then in the QTM pool of the texture tier (section 6). If the PICA does not read QTM, QTM holds CPU-only data and this section is closed.

With the GX rework (prebuilt PICA command lists per cached display list) the per-frame CPU-written data shrinks to the record, the uniform values and the lists of the frame's new or changed display lists. The prebuilt lists are static GPU-read data: linear memory, or VRAM if the benchmark shows the GPU reading command lists from VRAM (not known to work; test it before planning on it).

## 5. Hot code in QTM

**Can the application run code from QTM?** Not known. The ExHeader mapping is a static mapping with read/write permission; the mapping descriptor has only a read-only flag, so execute permission cannot be asked for there. It would have to be set at run time:

- `svcControlMemory(MEMOP_PROT)` takes read and write only.
- `svcControlProcessMemory(MEMOP_PROT, R+X)` is what homebrew JITs use on heap pages under Luma3DS (which opens every SVC to every title). Whether the kernel accepts it for a static mapping is not documented.

The probe now tests exactly this (`port3ds/probe`, lines `exec heap page` and `exec QTM page`): it asks for R+X with both calls, on a heap page as the control and on the last page of QTM, and calls a two-instruction function there only if `svcQueryMemory` then reports execute permission. In Azahar both calls are refused for both pages (`svcControlMemory` 0xE0E01BEE, `svcControlProcessMemory` 0xFFFF8001: Azahar does not take the current-process handle there), so the function is not called. That says nothing about the console.

**Is it worth it?** The hottest functions by `pc_sample.py` (game, render and audio threads, the three scenes together, 817 busy samples):

| Functions | Share of busy samples | Code size |
|---|---|---|
| top 10: `gx_call_list`, `GPUCMD_Add`, `plat_gpu_set_state`, `hitCheckVecFilter`, `salPcProcessPb`, `memcpy`, `draw_from_reader`, `C_MTXConcat`, `fetch1`, `animPoseMain` | 52% | 44 KiB |
| top 20 | 74% | 93 KiB |
| top 30 | 84% | 120 KiB |
| top 45 | 92% | 151 KiB |

So 150 KiB of code is 90% of the time. It would fit QTM many times over, but:

- That much code and its data fit the 2 MiB L2 cache, and code is read-only, so it is not written back. RAM speed matters for it only on an L2 miss.
- QTM at `0x1E800000` is 488 MiB from the image at `0x00100000`, far beyond the 32 MiB reach of a `BL`. Every call between moved and unmoved code goes through a veneer (an indirect jump), and the hot functions call `memcpy`, libctru and each other across that boundary thousands of times a frame.
- It needs a second load region in the link, a copy at boot, cache flushes, and crash-report and profiler support for the second code range.
- The locality gain that is available without QTM is cheaper: order the hot functions together in `.text` (the build already uses `-ffunction-sections`), so they share pages and L2 sets.

**Decision: not built.** It is unverified that it can work, and the expected gain is small against the veneer cost. Revisit only if (a) the probe's `exec QTM page` line says `call ok` on the console and (b) the benchmark shows code fetch from QTM clearly faster than from FCRAM on an L2 miss. The switch would be `qtmcode`.

## 6. VRAM

### How VRAM is used today

| Use | Bytes |
|---|---|
| EFB colour, 512x1024 RGBA8 (`gpu.c` `TARGET_W`/`TARGET_H`) | 2048 KiB |
| EFB depth, 512x1024 D24S8 | 2048 KiB |
| screen target, 240x400 RGB8 | 281 KiB |
| copy scratch target | 256 KiB |
| free for copy targets (`GXCopyTex`) | about 1.4 MiB (the boot log's `gpu: VRAM after the EFB...` line) |

The picture drawn is 480x608 of the 512x1024 target: 1.14 of each 2 MiB. All game textures are in linear FCRAM; only copy targets use the free VRAM.

### Texture formats today

`gx_tex.c` decodes every GX texture (I4, I8, IA4, IA8, RGB565, RGB5A3, RGBA8, CMPR, C4/C8/C14 through their TLUT) to RGBA8 and then picks the PICA format from the **content**, not from the GX format (`pick_format`):

| Content of level 0 | PICA format | Bytes per texel |
|---|---|---|
| gray (R = G = B), any alpha | LA8 | 2 |
| opaque colour | RGB565 | 2 |
| colour with alpha 0 or 255 only | RGBA5551 | 2 |
| anything else | RGBA8 | 4 |

Sides are padded to powers of two by nearest resampling. RGB565 and RGBA5551 already drop colour bits of 8-bit sources (CMPR's interpolated colours, RGBA8, palettes), so "exact" is not today's bar for those two.

Bytes per scene, from `vramstats=60` at frame 900 (build #484; bound = the textures bound in a frame, each counted once; live = every texture alive):

| Scene | Textures bound / live | KB bound / live | RGBA5551 | RGB565 | LA8 | RGBA8 |
|---|---|---|---|---|---|---|
| gor_01 (story 30) | 182 / 226 | **3510** / 3833 | 1871 / 2011 | 1316 / 1489 | 243 / 253 | 80 / 80 |
| battle (gon_02) | 87 / 135 | **1852** / 3604 | 1314 / 1798 | 458 / 1436 | 64 / 354 | 15 / 16 |
| aaa_00 | 63 / 90 | **1721** / 1877 | 891 / 963 | 806 / 890 | 8 / 8 | 16 / 16 |

VRAM free at boot is 1510 KB (largest block 1024 KB). What this says:

- **A scene's bound textures do not fit today.** With the 512 KB reserve the tier holds 960 KB: 27% of gor_01's bound bytes, about half in the other two scenes. After the EFB change (about 3.1 MiB free, 2.6 for the tier) the battle and aaa_00 fit whole and gor_01 fits to three quarters.
- **The exact compact formats help little here.** Half or more of every scene is RGBA5551 (cut-outs: colour with one-bit alpha), which has no smaller exact format, and a third is RGB565. Only the LA8 part (8 to 350 KB) can shrink to L8, L4 or LA4. RGBA8 is already rare.
- **The large saving is ETC1/ETC1A4** for the RGB565 and RGBA5551 textures that come from CMPR (4 bits a texel instead of 16; ETC1A4 for the cut-outs at 8), and that is the lossy path that needs the visual check. How much of the two formats comes from CMPR is not counted yet: `texcensus` counts uploads by GX format, not bytes; add bytes by GX format there before deciding.

### Compact formats (for the GX agent, `gx_tex.c`)

Exact mappings by content, each checked per texture by converting back and comparing:

| Content | Today | Compact | Saving |
|---|---|---|---|
| gray, opaque (I4, I8 sources, gray palettes) | LA8, 2 | **L8**, 1; **L4**, 0.5 when every value is a multiple of 17 (all I4 sources) | 2x to 4x |
| gray with alpha where both are 4-bit exact (IA4 sources) | LA8, 2 | **LA4**, 1 | 2x |
| constant colour, varying alpha (font and mask textures) | LA8 or RGBA8 | **A8** or **A4** when the colour is white (the TEV sees the same value); other constant colours stay | 2x to 8x |
| colour with alpha, all channels 4-bit exact | RGBA8, 4 | **RGBA4**, 2 | 2x |
| RGB5A3 with 3-bit alpha | RGBA8, 4 | stays: 3-bit alpha levels (0, 36, 73, ...) are not 4-bit values | none |
| CMPR | RGB565 or RGBA5551, 2 | **ETC1** (0.5) or **ETC1A4** (1) only behind a switch with a visual check: it is a lossy re-encode and needs an encoder at load time | 2x to 4x |

Needed: `PLAT_TEXFMT_L8/A8/LA4/L4/A4/RGBA4` in `plat/gpu.h`, cases in `tile_level()` and `level_bytes()`, and the `fmt == RGBA8 ? 4 : 2` byte counts (`gpu.c` in three places, `gx_tex.c` in two) replaced by a per-format table. The 4-bit formats pack two texels per byte in the tiled order. Mip chains work as today. The check is the `determ` shot comparison plus `texverify`.

### The VRAM tier (`port3ds/plat/vramtex.c`, switch `vramtex=1`, default off)

- **Candidates.** A texture created in linear memory, at most `vramtexmax` KiB (256), alive for 30 frames and bound in 8 of them. A texture the game rewrites is freed and created again by `gx_tex.c` on every change, so it never reaches that age and stays linear. Copy targets are never candidates.
- **Promotion.** After a frame is queued, the hottest candidates bound in that frame (binds per frame, smoothed) are copied linear to VRAM by `GX_TextureCopy` (at most 4 textures and `vramtexrate` KiB, 256, per frame) and the texture's data pointer is swapped. The linear copy is kept.
- **Eviction.** Because the linear copy is kept, eviction is a pointer swap. Textures not bound for 120 frames make room. The VRAM of an evicted texture is reused 3 frames later, when no queued frame can still sample it.
- **Copy targets win.** The tier leaves `vramtexreserve` KiB (512) free. When a VRAM allocation of the renderer fails, the tier evicts everything, returns its VRAM and pauses for 600 frames; that one target takes the existing linear fallback.
- **No fragmentation.** The tier takes one block per VRAM bank and sub-allocates inside, so small textures never split the heap the targets use.
- **Hooks.** It wraps citro3d at link time (`--wrap` of `C3D_TexInitWithParams`, `C3D_TexBind`, `C3D_TexDelete`, `C3D_FrameEnd`), so `gpu.c` is untouched. The direct calls that should replace the wraps once the GX rework lands:
  1. `plat_gpu_tex_create` and `plat_gpu_tex_create_mip`, after the flush: `vt_add(&t->tex)`;
  2. `apply_state`, before `C3D_TexBind(u, t)`: `vt_use(u, t)`;
  3. `tex_alloc_slot` and `reap_targets`, before `C3D_TexDelete(&t->tex)`: `vt_forget(&t->tex, 1)`;
  4. `render_record`, after `C3D_FrameEnd(0)`: `vt_frame()`; and in `plat_gpu_tex_create_target` when `C3D_TexInitVRAM` fails: set the pressure flag.
  Rule for the renderer: nothing writes a non-target texture's `data` after it was created.
- **Limits of the wrap version.** A copy target that fell back to linear memory is recognised by the failed VRAM allocation just before it, so the tier is off with `vramfail=1`. The promotion copy waits for the GPU inside the render thread's `C3D_FrameEnd`, so `render_us` includes it while textures are being promoted.
- **Ranking.** "Bytes sampled per frame" cannot be counted: the PICA has no counter for it. The tier ranks by binds per frame, and `vramstats` reports bound bytes as the upper bound.
- **Known weak points, to tune once the console says the tier is worth having.** (a) Ranking by binds favours many small textures (gor_01: 50 textures in 950 KB); bytes moved per VRAM byte are the same for any fully read texture, so this costs nothing in bytes, only in copies. (b) After a scene change the old scene's textures hold the VRAM until they have been unbound for 120 frames: in the battle run at frame 840 the tier's 959 KB held 66 textures of which only 39 (243 KB) were bound, and it reached 654 of 1852 bound KB from VRAM by frame 900. Evicting by heat as well as by age fixes that. (c) The tier's block is rounded down to 64 KiB and taken from one bank: 960 of the 998 KB the reserve allows.

### The QTM pool of the texture tier (switch `texqtm=1`, branch `qtmtex`, default off)

The tier of `vramtex.c` gets one more arena, the QTM left after the placements (`plat_qtm_texpool`, `memplace.c`). Promotion is as with `vramtable=1`: any texture bound in the last 60 frames (and in 2 of them) is a candidate, ranked by smoothed binds times size; each takes the first arena with room, the VRAM arenas first and the QTM pool last. A QTM promotion is a CPU `memcpy` of the linear copy plus `GSPGPU_FlushDataCache` on the render thread (at most 256 KiB a frame), not a GPU copy; the linear copy stays, so eviction (cold for 120 frames) is the same data pointer swap, and a freed QTM block is reused when the GPU fence passes (or 3 frames). A VRAM allocation failure of the renderer (pressure) leaves the QTM pool alone. `texqtm=1` alone gives a QTM-only tier (no VRAM arenas); with `vramtex=1` or `vramtable=1` both pools exist. `vramstats=N` prints a `textier:` line a window: live textures and KB in VRAM, QTM and linear, bound KB per frame by place, promoted and evicted; `texfmtlog` has the place column `lin / vram / qtm`; `texbw` splits its bytes the same way. `place=gx_record:heap` gives the pool about 2 MiB.

### The EFB as 512x608 (approved; for the GX agent)

The PICA samples only power-of-two textures, and the EFB is sampled as a texture by `present()`, by every EFB copy (`copy_pass`) and by stereo (the depth view and the snapshot rows). An exact 480x608 target could not be bound by any of them, and a power-of-two copy for them is 2 MiB, more than the change frees. So:

- **Target:** 512x608, colour RGBA8 and depth D24S8: 2 x 1216 KiB = 2432 KiB instead of 4096. **Frees 1664 KiB (1.625 MiB).** (480x608 would free 152 KiB more and lose direct sampling.)
- **View:** `s_efb_tex` stays a 512x1024 texture view at the colour buffer's address. Its rows past 608 are other VRAM and are never sampled: every sampler uses rows inside the picture. A texel's v shifts by a constant: memory row r of the 608-row target is memory row r of the view, and viewport pixel y of the target is memory row 607 - y, so it is sampled at v = (y + 416) / 1024 where a 1024-row target has y / 1024 (416 = 1024 - 608). `stereo.c`'s depth view is the same.
- **Changes in `gpu.c`:** `TARGET_H` 1024 to 608 for the target, a separate view height 1024; `REGION_H` 800 to 608 and `EFB_X_OFFSET` 96 to 0 (the picture fills the target); the uv of `copy_pass` and `present` get the +416 rows; `present` draws the quad over the middle 304 of the 400 screen columns and clears the screen target to black first (the bars are EFB rows today); the tile index math of `GXPeekARGB`, the shots and the depth readback (`TARGET_H - 1 - ty`, the display transfers' `GX_BUFFER_DIM(TARGET_W, TARGET_H)`) uses 608.
- **Changes in `stereo.c`:** its own `TARGET_H`/`REGION_H`; the snapshot copy's first tile row and row count; the mesh uv (`ty / TARGET_H`); `s_snap` can then be 512x608 in VRAM with the same view trick (row 10 of the census).
- **Tests:** `determ` shots identical before and after in `gor_01`, a `gon_02` battle, `aaa_00`, the pause menu; `gputest` (orientation and the bars); the EFB-copy effects (`fx=indirect`, the START menu in `gor_01`, `eff_splash`'s `GXPeekARGB`); `vramfail=1` (strip copies) against the VRAM path, 0 differing bytes; `gxdepthshot`; `stereoforce=1` shots against the earlier ones; the boot log's VRAM line (expect about 3.0 MiB free).
- **Azahar check first:** Azahar's rasterizer cache sees a 512x1024 texture that overlaps a 512x608 render target and whatever VRAM follows it. It may refuse to treat the target as that texture's source, or read the tail from emulated memory every frame (slow). Test it before anything else with one EFB copy and the present; if Azahar cannot do it, the view can be 512x608 rows of a 512x1024 texture only on the console and Azahar needs a copy path behind a switch.
- **Console check:** the picture itself (the view trick is standard on the PICA, but this port has not used it).
- **Built (switch `efb608=1`, default 0; runtime, no compile option).** `gpu.c` keeps `TARGET_H`, `REGION_H`, `EFB_X_OFFSET` as runtime values and adds `VIEW_H` 1024 / `VIEW_V0` (= 1024 - target rows); `stereo.c` gets `target_h`/`region_h` through `StereoInit`; the snapshot `s_snap` stays 512x1024 in linear memory. The screen targets are cleared to black once at creation (the quad no longer covers the bars; an extra black quad broke the present in Azahar). Measured in Azahar: boot VRAM line 1510 KB free, largest block 1024 KB (0) against 3174 KB free, largest block 1856 KB (1). `side_test parlor_tube` passes with 1. Azahar reads the 1024-row view of the 608-row target correctly (EFB copies and present work).
- **Not byte-identical.** Shots (EFB 608x480) of `efb608=0` and `1` differ in 13 to 125 isolated pixels per frame (gor_01, battle, pik_00; aaa_00 0 differ in mono): single-pixel triangle-edge ties and +-1 steps, because the clip coordinates are normalised by `REGION_H` (800 against 608) and round differently. The pause menu differs in 660 pixels, mostly the last EFB column x = 607: the bilinear copy there blends the bar row in mode 0, and clamps to the edge in mode 1. With `stereoforce=1` the eye images (240x400) differ in 2000 to 2500 pixels of 72960, almost all by a few levels (the 2x2 average of the same edge noise), at most 103 above 8 levels.
- **Console test items:** (a) sampling the 608-row target through the 1024-row view must stay in VRAM bounds on hardware: rows 608..1023 of the view are the 416 rows after the colour buffer (a bilinear sample at EFB column 0 of a scaled copy reads half a texel into them; Azahar returns black there); (b) picture, bars black on both screens, stereo eyes; (c) `vramstats` and a scene with a big copy target.

### The packed EFB (switch `efbpack`, branch `vrampack`, 2026-11-30)

The better version of efb608. efb608's differences came from changing the coordinates (the EFB at target row 0 instead
of 96, a 608-row target, the view's +416 rows): the same triangle edges round differently. efbpack keeps every
coordinate of the 512x1024 layout (viewport, scissor, texel v, present quad) and changes only which memory exists.

- **Rows.** Viewport y = EFB x + 96; memory row = 1023 - y. Used rows: EFB rows 96..703, plus row 95 and 704 (the
  bilinear copies at EFB x = 0 and 607 read half a texel there; black, as in mode 0). Rounded to tiles: viewport rows
  88..711 = memory rows 312..935 = 624 rows. Allocated: colour 624 x 2 KB = 1248 KB; depth 936 KB (D24, `efbpack=2`)
  or 1248 KB (D24S8, `efbpack=1`). The 2 MB colour view and 1.5 MB depth view are declared to the GPU with the
  allocations inside them; the rest of each view is free VRAM, never accessed.
- **Guarantees that nothing outside the rows is touched.** Draws: the scissor clamps to rows 88..711 (`s_clip_y0/y1`;
  was 0..800) in `scissor_rect` and `scissor_rect_n` (both paths). Clears (no scissor): the rect is clamped to EFB
  x < 616. Present: the same quad, scissored to screen rows 48..351 (the picture); the bars stay as cleared (black, as
  mode 0's bar rows). Copies sample rows 95..704 only. Captures (`shots`, `gxdepthshot`) transfer rows 312..935 only.
  Stereo: the snapshot copies rows 312..935, the depth grid and the warp sample inside the picture. Initial fill:
  `C3D_SyncMemoryFill` of the allocations only (`C3D_RenderTargetClear` would fill the whole view).
- **Placement** (first fit; every address checked, any surprise falls back to 0): bank A: [colour view rows 0..311,
  624 KB free][colour 1248 KB][view rows 936..1023, 176 KB free][screen 281 KB][free 743 KB]; bank B: [depth][free
  2136 KB (D24) / 1824 KB]. The screen target is outside the colour view; depth's view starts in bank A's free tail.
- **Copy scratch** shares the screen target's memory (it is used only before the present; the stereo tail never
  holds a copy). After a strip copy the screen target is cleared again (one PSC fill, only on frames with a strip copy).
- **Stencil**: unused (no stencil test anywhere), so `efbpack=2` uses D24. The stereo depth grid then views depth as
  RGB8 (R = bits 16-23) instead of RGBA8; `read_grid` takes `word >> 8`. `gxdepthshot` writes the same words.

VRAM free at boot (Azahar log line): 0: 1510 KB (largest 1024); efbpack=1: about 3366 KB; efbpack=2: 3678 KB (largest
2112 KB: a 1024x512 RGBA8 copy target fits). A HUD `vramSpaceFree` reading on the console should match.

### Resolution mode and the VRAM table (2026-12-03)

Owner goal: the game's hot GPU data (EFB, textures) in fast memory like the GameCube's 3 MB of it, and none of it in
FCRAM. Decision: in `resmode=4` "Performance" the EFB is 400x304 and the VRAM it frees goes to the texture tier; the
mode can change at run time (Options "Resolution"), so the table is laid for a change.

- **Zones, not blocks.** `efb_pack_create` (gpu.c) takes two zones once: the colour zone in bank A (the window's rows and
  the view rows behind them: 1424 KB for GC Native) and the depth zone at the start of bank B (936 KB), and the screen
  target behind the colour zone. A resolution mode lays its EFB rows at the start of the zones (`efb_layout`,
  `efb_bind`: the mode's window rows, its view rows before them). The rest of each zone is a texture arena of the
  table (tier blocks 0 and 1, memplace.c `vt_efb_rows`). GC Native fills the colour zone but 176 KB of view rows; the
  depth zone entirely. Every mode's views are checked against the VRAM bounds, the other buffer and the screen
  (`efb_layout`); a mode that does not fit the zones is refused at run time. The zones are GC Native's, or GC Wide's
  when the game booted in it (its 800 window rows need 1600 + 1200 KB, then no other mode fits and GC Wide from or to
  another boot mode applies after Reboot Game).
- **Table, GC Native** (Azahar, stereo master on, `[VRAM]` lines of the build): EFB colour 1248 KB at A 624; depth 936 KB
  at B 0; screen 281 KB at A 2048; copy targets 2112 KB at B 936; stereo right eye 281 KB at A 0, depth grid 60 KB at A
  281; texture tier 176 (rest of the colour zone, A 1872) + 736 (A 2329) + 272 (A 341) = **1184 KB**.
- **Table, Performance** (EFB 512x528 allocated, 400x304 drawn): EFB colour **816 KB** at A 624; depth **612 KB** at B 0;
  the same fixed rows; texture tier 608 (rest of the colour zone, A 1440) + 324 (rest of the depth zone, B 612) + 736 + 272
  = **1940 KB**. 756 KB more than GC Native. EFB and tier together are 3368 KB of the 6 MB, all in VRAM.
- **Against the table before this change** (same Azahar scene): GC Native tier 704 + 256 + 128 = 1088 KB; Performance
  1408 + 320 + 64 + 64 = 1856 KB. The boot-time Performance table was already small; this change keeps it at that size
  while the mode can change, and the hole search (`vt_largest`) now steps by 16 KB instead of 64 KB, which gives +96 KB (GC
  Native) and +84 KB (Performance). The two tiers beside the EFB are different arenas for vramtex.c (up to
  `PLAT_VT_TIER_MAX` = 6); a texture is at most 256 KB (1024 KB with `vramtabledyn`), so the 608 KB and 324 KB arenas
  hold what one 1.4 MB arena held.
- **Run-time change** (`resmode_apply`, gpu.c, at the end of `plat_gpu_frame_end`, the recording thread): `plat_gpu_sync`;
  `res_set` (every size and the clip window); `plat_vtable_build` again (the EFB rows and the first two tier blocks,
  the table logged once more); `plat_vt_tier_changed` (vramtex.c: every arena that is not as the table has it gives its
  textures back to the linear copies, epoch bump, as the copy-target take-back of `vramtabledyn`); `plat_gpu_sync`;
  `efb_bind` (the EFB target's framebuffer is set again in place, the rows cleared); `efb_tex_set`; stereo frees its
  resources (their sizes follow the EFB, `stereo_geometry`); `plat_gpu_one_reset` for the three `gxone` classes (the
  pixel blocks hold the viewport and scissor words); `s_ns_synced = 0`; the screen target is cleared. Nothing is allocated
  after boot. The GX layer is not told: a change between a wide and a narrow mode shows the old projection for the
  frames until the game sets its camera again (TTYD does it every frame).
- **Test hook** `resmodeflip=F1,F2,..` (Debug mode): flips GC Native <-> Performance at those game frames (after the
  warp with `warprel`).

- **Azahar gates** (dev CIA, `determ_ab`-style shots every 5 game frames from 50 to 195 after the warp, `seed=1`, 6 runs):
  - `resmode=0`, old build against new: pik_00 30 of 30 identical; gor_01 the 10 shots before the first flip (50..95) and the
    8 after the return to GC Native (140..175) identical to the old build (a run with `resmodeflip=97,137,177`).
  - A run that booted in Performance and flipped 4 -> 0 -> 4 -> 0 before the warp (3 flips, no crash, table logged each
    time, `vramtex: ... 2 arenas given back`) ended in a GC Native picture byte-identical to the old build's (30 of 30).
  - **Cached gxsubmit blocks** (found by the 0 -> 4 flip in steady native frames, which first drew the old geometry in
    shots 100..135 and 180..195): the head block (frame buffer address, viewport), present block and clear blocks
    (`s_nsb`) were captured once. `resmode_apply` now sets `s_ns_bok = 0`. Re-run on the merged tree (port3ds 34cdd284,
    stereo default off), gor_01 `resmode=0 resmodeflip=97,137,177`: geometry right, the GC Native phases (50..95,
    140..175) 18 of 18 identical to the old build, the Performance phases (100..135, 180..195) differ from the old
    `resmode=4` shots in about 180 of 291840 pixels (max channel sum 69), the same pixels in every shot. Leaving
    Performance is identical; entering it from GC Native is not yet, cause not found (3 runs). So **entering Performance
    at run time applies after Reboot Game** (`resmode_fits`); the switch `resmodeflip` still allows it for tests.
  - **Boot in Performance**, new against old build, gor_01 `resmode=4 vramstats=60`: 30 of 30 identical.
  - `textier` (gor_01, 60-frame windows), Performance old -> new: tier 1856 -> 2292 KB (the merge turned stereo off by
    default, so its 341 KB left the table); frame 480: bound per frame linear 1213 -> 1125 KB, VRAM 1239 -> 1370 KB, QTM
    260 -> 216 KB, no room 101 -> 76; frame 540 (new): linear 832 KB. GC Native tier with stereo off: 1536 KB.

### EFB format findings (investigate only)

- **Colour must keep alpha.** The game writes destination alpha and blends with it: `shadowdrv.c:1397-1410` and `battle_stage.c:801-819` set `GXSetAlphaUpdate(GX_TRUE)` and then `GXSetBlendMode(GX_BM_BLEND, GX_BL_DSTALPHA, GX_BL_INVDSTALPHA, ...)`. RGBA copy targets read EFB alpha too. RGB8 would break shadows and battle stages.
- **Stencil is unused** (no stencil test in `gpu.c` or `stereo.c`). D24S8 is used because the depth buffer is read back and viewed as a 4-byte format (display transfers as RGBA8, stereo's depth texture).
- **16-bit depth** would save 608 KiB (after the EFB change) but cuts depth precision by 256. The game asks for 24-bit Z (`GX_PF_RGBA6_Z24`), and the decal and z-fighting acceptance tests of the shader path (`vsh_accept.py`) were tuned against 24 bits. It also changes every depth readback and the stereo depth view. To judge it: run `vsh_accept.py` and the galleries with a D16 target behind a switch. Not done; no default change.

### Other VRAM candidates

After the EFB change about 3.0 MiB is free. Claims on it, in the order the census suggests: copy targets (up to 1 MiB at times), hot textures (1 to 2 MiB with compact formats), the stereo snapshot (1.19 MiB, only with the slider up), the top framebuffers (576 KiB). They do not all fit: textures and the stereo snapshot can share (the tier yields under pressure), the framebuffers are last.

## 7. Budget of the 2 MiB of QTM

The split this plan would move to (the log and the dead reservations already left), each line conditional on its console result:

| Use | KiB | Condition |
|---|---|---|
| `gx record` | 1024 | stays if `place=gx_record:heap` is not faster |
| `log` | 0 (moved to the heap, 2026-12-02) | cold |
| `gx state`, `audio state` | 0 (removed, 2026-12-02) | |
| texture pool | the rest (1024; 2048 without `gx record`) | `texqtm=1`, console A/B pending |
| `gx index` | 768 | only if the PICA reads QTM and the A/B gains |
| `gx ring` | up to 512 with a small `gxthreadkb` | only with `gxthread=2`, if its A/B gains |
| hot code | 256 | only if section 5's two conditions hold |
| free | the rest | |

With the GX rework the record shrinks and the ring may go away; redo this table then.

## 8. What is implemented

| Item | Where | Default |
|---|---|---|
| `gx index` placement (the records' index arenas) | `plat/memplace.c`, `plat/gpu.c` (one allocation line) | linear, as before |
| `gx ring` placement (the `gxthread` record ring) | `game/gx/gx_rec.c` (one allocation line) | heap, as before |
| `place=` accepts a placement registered after boot | `plat/memplace.c` | |
| `plat_place_info`, `[MEMMAP] place_<name>` lines, and `datasample.py` naming them | `plat/memplace.c`, `game/memmap_dump.c`, `tools/port3ds/datasample.py` | |
| VRAM texture tier | `plat/vramtex.c`, four `--wrap`s in `port3ds/CMakeLists.txt` | off (`vramtex=1`) |
| Texture and command-buffer census | `vramstats=N` | off |
| Probe: execute permission on a heap page and on QTM | `port3ds/probe/source/main.c` | |

Not built, with the reason: hot code in QTM (section 5), a QTM stack (section 2), the EFB change, compact formats, framebuffers and the stereo snapshot in VRAM (the GX agent's files; designs above).

## 9. A/B method and the console test list

Method: one switch per run, the same scene and frame window, `gxthreadstats=60` (game busy, render and GPU time per frame; cheap) and `vramstats=60`. Compare the averages of the windows from frame 1141 to 1501, three runs each (the console's run-to-run noise is not known yet; the first pair of identical runs gives it). Scenes: `map=gor_01 story=30`, `map=gon_02 story=30 battle=1 btlauto=perfect`, `map=aaa_00`. All runs are the CIA (QTM mapped) through `devupdate`.

Run these **after the benchmark CIA**, and skip what its numbers already rule out:

| # | Question | Switches (added to the scene and `gxthreadstats=60 vramstats=60`) | Read |
|---|---|---|---|
| 0 | Probe | `ttyd_probe.cia`: lines `GPU QTM->lin`, `GPU lin->QTM`, `memcpy ...QTM`, `exec heap page`, `exec QTM page` | does the PICA reach QTM; can QTM be executable |
| 1 | Baseline and noise | none, twice | `game us: busy`, `render`, the HUD's fps |
| 2 | Is QTM worth it at all | `noqtm` | busy and render against 1 |
| 3 | The record alone | `place=gx_record:heap` | as 2 |
| 4 | The log alone | `place=log:heap` | as 2 (expected: no difference) |
| 5 | Textures in VRAM | `vramtex=1` | render and GPU time; the `vramstats` line (bound KB from VRAM against linear, pressure 0); the picture |
| 6 | Tier size | `vramtex=1 vramtexreserve=256`, `vramtex=1 vramtexmax=512` | as 5 |
| 7 | Copy targets under the tier | `vramtex=1` with `fx=indirect` and the START menu in `gor_01` | no `gpu: no VRAM` line after the first; `target pressure` count |
| 8 | Index arenas in QTM (only if test 0 says the PICA reads QTM) | `qtmgpu place=gx_index:qtm` | the picture first, then busy and render |
| 9 | The GX ring in QTM | `gxthread=2 gxthreadkb=256` against the same with `place=gx_ring:qtm` | busy, translator time |
| 10 | Data sampling with real addresses | `memmap`, and `pc_sample.py --pid <PID> --port 4000 --data --memmap <log> --interval 20 --duration 60` (Rosalina) | the ranking of section 2 at 50 Hz instead of 2 Hz |

A result is kept only if it is outside the noise of test 1 in at least two scenes.

## 10. Azahar results (correctness only)

Each run: the CIA in Azahar, `determ shots=1 shotfrom=900 shotmax=3 vramstats=60 gxthreadstats=60`, the three shots (frames 900 to 902) compared byte for byte with the default run of the same scene. Runs need `--long 150` (frame 900 of gor_01 is past 60 s in Azahar); two runs timed out under machine load at frame 780 to 841 and passed when repeated.

| Run | Switches | Result |
|---|---|---|
| Default | gor_01, battle, aaa_00 | reference; `[MEM]` lines as before plus `gx index ... in LINEAR` |
| VRAM tier | `vramtex=1`, gor_01 | 3/3 identical; 50 textures, 950 KB sampled from VRAM per frame (of 3510 bound) |
| VRAM tier | `vramtex=1`, battle | 3/3 identical; 654 KB of 1852 from VRAM at frame 900 |
| VRAM tier | `vramtex=1`, aaa_00 | 3/3 identical (a still scene: the three frames are equal) |
| Ring in QTM | `gxthread=2 gxthreadkb=256 place=gx_ring:qtm`, gor_01 | `placed gx ring 262144 bytes in QTM (forced)`; 3/3 identical to the default; the same with the ring in the heap |
| Index arenas in QTM | `qtmgpu place=log:heap,gx_state:heap,audio_state:heap,gx_index:qtm`, gor_01 | placed as asked; 3/3 identical (Azahar's GPU reads indices from QTM) |
| Record in the heap | `place=gx_record:heap`, gor_01 | 3/3 identical |
| Memory map | `memmap` | `[MEMMAP] place_gx_record 0x1e800000 0x1e900000` and the other placements |
| Probe | `ttyd_probe.cia` | runs to `PROBE DONE`; `exec` lines as in section 5 |

Counted in these runs: citro3d's command buffer is 151/1000 of its 1 MiB half per record in gor_01, about 155 KB (census row 6).

**Not exercised:** the tier's pressure path (a copy target failing to get VRAM). `fx=indirect` made no EFB copy in the frames shot (`0 copies`, `target pressure 0`), so eviction of everything and the pause are untested; console test 7 or an Azahar run of a scene with a large copy target covers it. No timing in these runs means anything.

Branch `qtmtex` (2026-12-02): `determ_ab.py` gor_01, D against `texqtm=1 vramtable=1 vramstats=60 texfmtlog=60`, shots 185 to 190: 6 of 6 identical. By then (the `textier` line at frame 480) 17 textures (1024 KB, the pool full) were in QTM and 52 (1083 KB) in VRAM, 169 linear, and the `texfmtlog` place column showed `qtm`. Azahar's GPU reads textures from QTM correctly. Speed is a console question (`tools/port3ds/console_session/qtmtex.json`).
