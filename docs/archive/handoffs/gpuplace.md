# HANDOFF: wip/gpuplace (GPU buffer placement and cache cleaning)

Branch `wip/gpuplace`, based on `port3ds` at a5373b9a (qtmbench console run 2026-11-30). Local only, not pushed.
Code and compile check only: no Azahar run, no console run.

## Commits

| Commit | Content |
|---|---|
| 3e0f34cb | gpustore, gpuclean, gpuplace, peekinval switches; memplace VRAM tier, reservations, last resort, fallback counts; vramtex on memplace with fence-guarded frees; ExHeader SVC 0x52-0x54; qtmbench coherency test fix |
| (this commit) | hw_baseline.py configs gpustore/gpuclean/gpuplace/gpuplacek/gpuall; this HANDOFF |

## Compile status

- `tools/port3ds/build.sh --dev --no-cia` (game, US): OK. No warnings in the changed files. Image end 0x00b61d90 (limit 0x01000000).
- `tools/port3ds/build.sh --dev --no-cia libs/ctr-devkit` (qtmbench): OK, qtmbench.cia built.
- `src/` is not changed (the GameCube matching build is not affected).
- The release CIA (LTO) is not built. The planner's batch build makes it.

## Switches (all default 0; at 0 the code path is the one before this branch)

| Switch | Effect | Files |
|---|---|---|
| `gpustore=1` | CPU-written buffers that the GPU only reads are cleaned with `svcStoreProcessDataCache` (L1 write-back, lines stay valid) instead of `GSPGPU_FlushDataCache` (an IPC to GSP that also invalidates). Invalidates before CPU reads of GPU output are not changed. | gpu.c, stereo.c |
| `gpuclean=1` | Implies gpustore=1. citro3d's `C3D_FrameEnd(0)` flushes the WHOLE linear heap (32 MiB) through GSP before every record (checked in the disassembly of libcitro3d.a: `GSPGPU_FlushDataCache(__ctru_linear_heap, __ctru_linear_heap_size)` unless the flags have `GX_CMDLIST_FLUSH`). gpuclean replaces it with one `svcStoreProcessDataCache` over the linear heap, then `C3D_FrameEnd(GX_CMDLIST_FLUSH)`, so GSP flushes only the last command list. The record's own cleans of buffers in the linear heap are skipped. Buffers outside the heap (QTM placements) keep their cleans. | gpu.c (`frame_end`) |
| `gpuplace=1` | Tier policy in memplace (the owner requirement of 2026-11-30, tier table below). It implies `qtmgpu`. | memplace.c, gpu.c, vramtex.c |
| `peekinval=1` | `plat_gpu_peek_argb` (GXPeekARGB) invalidates the 32-byte line of the pixel before the CPU reads the EFB in VRAM. | gpu.c |

`place=` still works with gpuplace and wins over the policy (a forced tier is tried first). `place=<name>:vram` is accepted only for `PLAT_PF_GPU_ONLY` placements once the VRAM tier is open.

The ExHeader (`port3ds/rsf/ttyd.rsf`) now allows SVC 0x52/0x53/0x54 (Invalidate/Store/FlushProcessDataCache). The numbers are from the libctru disassembly and agree with qtmbench.rsf, which ran on the console. Without these SVCs in the ExHeader the kernel kills the process at the first call. The 3dsx assumes that Luma's SVC access patch lets them through (not verified). In Azahar, if HLE does not implement these SVCs, it logs them. There is no cache in Azahar, so the picture must not change.

## 1. Audit: every buffer the GPU reads or writes

The sizes are from the code. "Per frame" is measured where a doc says so (gor_01, docs/archive/PORT_3DS_QTM.md), else estimate or not measured.

| Buffer | Code | Size | Memory today | Writer (core) | CPU writes per frame | GPU access | Placement under gpuplace |
|---|---|---|---|---|---|---|---|
| Record vertex arenas (CPU path) | gpu.c `plat_gpu_init`: `s_rec[i].verts = linearAlloc` | 2 x 96K vertices x 40 B = 2 x 3.75 MiB | linear | recording thread (core 0; core 2 with gxthread) | the CPU-path vertices (1.4 K immediate in gor_01, about 56 KB: estimate) | vertex fetch | linear (too large for QTM; follow-up below) |
| Index arenas `gx index` | gpu.c `plat_gpu_init`, memplace PLAT_PLACE_GX_INDEX | 2 x 384 KiB | linear (placement) | core 0 / core 2 | 50-150 KB (estimate) | index fetch | QTM > LINEAR, priority 0 |
| Vertex/index streams of the shader path | `plat_gpu_stream_alloc` (gpu.c), callers gx_vsh.c segments, imm chunks (8 x 16384 vertices), gx_dlcache.c batch index pool (gxbatchkb, 512 KB) | segments within a 6 MiB budget; imm chunks are allocated on demand | linear (`linearMemAlign`, reaped by frame) | game thread (core 0) | cached lists: only when first cached; immediate streams every frame (not measured) | vertex/index fetch | linear (dynamic pool; follow-up below) |
| gxone class blocks | gpu.c `one_init`: `s_one_st[c].mem = linearMemAlign` | 88 + 128 + 96 = 312 KB | linear (heap if no room) | game thread | only new ids | **none**: COPY mode, the CPU copies them into the record words | not changed (the GPU does not read them: they could be heap) |
| Chunk store `gx chunks` | gpu.c `ck_init` placement | 256 KB (gxchunkkb) | linear (placement, flagged GPU_READ) | game thread | only new chunks | **none**: COPY mode (memcpy into the frame list, gpu.c `memcpy(w, s_ck.mem + h->off, ...)`) | not changed |
| Frame list `gx frame list` (gxchunk) | gpu.c `oh_init` placement | 2 x gxonehopkb = 2 x 512 KiB | linear (placement) | game thread (core 0) | the frame's command words (not measured; gxonehopkb is the cap) | command lists (`GX_ProcessCommandList`) | reserved at boot (plat_gpu_place_manifest) when gxchunk is set: QTM > LINEAR > HEAP, priority 1 |
| citro3d command buffer | `C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 8)` in gpu.c, allocated by citro3d | 2 MiB (two halves) | linear | render thread | 155 KB in gor_01 (counted, vramstats) | command lists | linear (citro3d allocates it; follow-up below) |
| texdt staging arena | gpu.c `plat_gpu_xfer_mode`: `linearMemAlign` | 256-1024 KB (texdtarena, default 512) | linear | texture decoders (core 0 / core 2) | texture uploads only | DisplayTransfer source | linear |
| Game textures | `C3D_TexInit` (gpu.c `plat_gpu_tex_create*`) | per texture | linear | game thread | uploads only | texture fetch | vramtex: hot textures copied to the VRAM tier |
| Copy targets (EFB copies the game samples) | gpu.c `plat_gpu_tex_create_target` | per target | VRAM (`C3D_TexInitVRAM`); linear and filled through the VRAM scratch target when VRAM is full | GPU (render, transfer) | - | render target, texture fetch | unchanged: VRAM first, linear fallback (VRAM > linear); the targets use the reserve outside the VRAM tier |
| EFB colour + depth | gpu.c `C3D_RenderTargetCreate(512, 1024, RGBA8, D24S8)` | 2 MiB + 2 MiB | VRAM | GPU | - | render target | VRAM (fixed) |
| Screen target | gpu.c, 240x400 RGB8 | 281 KB | VRAM | GPU | - | render target, DisplayTransfer | VRAM (fixed) |
| Copy scratch | gpu.c `s_scratch_mem = vramAllocAt` | 256 KB | VRAM | GPU | - | render target | VRAM (fixed) |
| Stereo: right-eye target, depth target | stereo.c `C3D_RenderTargetCreate` | 281 KB + small | VRAM | GPU | - | render target | VRAM (fixed; made before the VRAM tier opens) |
| Stereo colour snapshot `s_snap` | stereo.c `C3D_TexInit` | 2 MiB | linear | GPU (transfer) | - | texture fetch | linear (does not fit the 1.5 MB of VRAM that is left) |
| Stereo mesh, indices, depth readback `s_dlin` | stereo.c `linearAlloc` | 2 x nverts x 40 B; indices; sw x sh x 4 | linear | render thread; GPU writes `s_dlin` | the mesh: every stereo frame | vertex/index fetch; transfer destination | linear |
| Bottom framebuffer, libctru framebuffers | libctru `gfxInitDefault` | 2 x (400x240 + 320x240) x 3 | linear | CPU (console text, menu) | menu/console only | LCD read | linear |
| Shot/readback buffers | gpu.c `capture_*`, `plat_gpu_tex_read`; stereo.c `shot_target` | up to 2 MiB | linear | GPU (transfer) | debug only | transfer destination | linear |

The VRAM budget is from the console log of 2026-11-30: 1510 KB free after the fixed targets, largest block 1024 KB. The CPU cannot write VRAM in the CIA (ExHeader `1f000000-1f5fffff:r`, qtmbench PTE AP=2). For this reason VRAM is not a tier for CPU-written data: the CPU-written streams are ranked QTM > LINEAR, not QTM > VRAM > LINEAR.

## 2. Tier table and fallback (gpuplace=1)

The ranks follow the benefit per byte measured on the console (README of 20261130_qtmbench). GPU reads from linear slow the CPU by 1.3-1.9x. GPU reads from QTM or VRAM cost the CPU 1.01x. In VRAM, textures are 1.6x faster for the GPU and render targets 2.3-4x faster. CPU writes to QTM are 1.45x faster.

| Class | Tier list | Priority | QTM bytes | Notes |
|---|---|---|---|---|
| gx index (GPU read, CPU written per frame) | QTM > LINEAR | 0 | 786432 | always |
| gx frame list (GPU command lists, CPU written per frame) | QTM > LINEAR > HEAP | 1 | 1048576 | only with gxchunk; reserved at boot, adopted by oh_init's register |
| gx record (CPU only, core 0 to core 2) | QTM > HEAP | 1000 | 1048576 | QTM only if room is left: yes without gxchunk (768 K + 1024 K = 1792 K of 2048 K), no with gxchunk (it goes to HEAP) |
| gx state, audio state (CPU only, unused reservations) | HEAP | 1001, 1002 | 0 | |
| log (CPU only) | HEAP | 1003 | 0 | moved without a debug-mode check: the debugmode branch is not merged into port3ds |
| game manifest placements without a GPU flag | their own list | own + 1000 | - | CPU-only data packs after all GPU data |
| vram textures (vramtex pool, PLAT_PF_GPU_ONLY) | VRAM | at registration | - | VRAM tier budget = VRAM free after the fixed targets (EFB, screen, scratch, stereo) minus vramtexreserve (512 KB for the copy targets) |
| copy targets | VRAM > linear (citro3d, unchanged) | - | - | the reserve is outside the tier budget |

Fallback rules:
- Each placement tries its tiers in order. A tier that is full or not allowed is skipped (one `[MEM]` warning line at placement, never per frame).
- Under gpuplace, when no listed tier has room, the placement takes the last resort: LINEAR if a GPU flag is set, else HEAP. It is logged as "last resort". It is not a fatal error.
- A `PLAT_PF_GPU_ONLY` placement (VRAM pool) with no room stays unplaced (NULL), and its owner keeps its own fallback: vramtex leaves the textures in linear. `plat_place_retry` tries VRAM again later.
- Without QTM (a 3dsx, or `noqtm`), gx index and frame list go to LINEAR and the record to HEAP. The picture is the same.
- `plat_memplace_report` (logged once at boot under gpuplace) prints every placement with its tier, ", fallback" when it did not get its first tier, and one line `[MEM] fallbacks: gpu-only a/b, gpu c/d, cpu-shared e/f, other g/h; QTM x of y, VRAM x of y bytes`.
- The vramtex stats line (`vramstats=N`) has a new counter `no room N`: promotions that found no VRAM. `target pressure` counts the copy-target allocations that failed.
- Dynamic pool (vramtex): on target pressure all textures go back to linear (pointer swap) and the block is released. Under gpuplace the release goes through `plat_place_release`, and `plat_place_retry` places the block again when the next promotion needs it. VRAM that an eviction or delete frees is reused only when the GPU fence passes the last record submitted at the time of the free: `plat_gpu_done_seq() >= plat_gpu_submit_seq()` of that time, instead of 3 frames. Nothing is copied between tiers except by vramtex (the linear copy is always kept), so there is no =2 verify mode. vramtex is a pointer swap with the linear data kept.

## 3. VRAM and the PSC memory fill

- PSC memory fill (`GX_MemoryFill`) in the port: only through `C3D_RenderTargetClear` at gpu.c `plat_gpu_init` (`s_efb`, `s_screen`) and stereo.c:129 (`s_right`). All three are `C3D_RenderTargetCreate` targets in VRAM. No fill targets linear or QTM: **no bug**. The linear copy-target fallback is cleared with memset and a flush (gpu.c `plat_gpu_tex_create_target`), not with the PSC.
- Render and copy targets are already VRAM first (`C3D_TexInitVRAM`, fallback linear through the scratch target). Hot textures: vramtex (switch `vramtex=1`). Under gpuplace, the vramtex pool is the memplace VRAM tier.
- `efb608` is not changed.

## 4. Cache maintenance sites changed (all through `plat_gpu_clean` / `tex_clean`; GSP flush when gpustore=0)

| Site (function) | Before | gpustore=1 | gpuclean=1 |
|---|---|---|---|
| gpu.c `stream_flush_dirty` (streams, recording thread with gxflushrender=0 or gxsync) | GSPGPU_FlushDataCache per range | svc store | skipped for ranges in the linear heap |
| gpu.c record start (render thread): stream dirty ranges | GSP flush | svc store | skipped in the heap |
| gpu.c record start: vertex arena `r->verts` | GSP flush | svc store | skipped (linear) |
| gpu.c record start: index arena `r->idx` | GSP flush | svc store | only when outside the heap (QTM) |
| gpu.c record start: frame list `r->ow` outside linear | GSP flush | svc store | svc store |
| gpu.c `plat_gpu_tex_create`, `plat_gpu_tex_create_end`, `plat_gpu_tex_create_xfer` (CPU tiling fallback) | C3D_TexFlush | svc store of all levels | same |
| gpu.c `plat_gpu_tex_create_mip` | GSP flush | svc store | same |
| gpu.c `plat_gpu_stage_flush` (texdt staging) | GSP flush | svc store | same |
| gpu.c `dt_issue` CPU tiling when the GX queue is full | GSP flush | svc store | same |
| stereo.c mesh (both eyes, every stereo frame) | GSP flush | svc store | same |
| gpu.c `frame_end` (both C3D_FrameEnd calls: the record end and the copy-strip restart) | C3D_FrameEnd(0): GSP flush of the whole linear heap | unchanged | svc store of the linear heap + C3D_FrameEnd(GX_CMDLIST_FLUSH) |

Not changed: every invalidate before a CPU read of GPU output (gpu.c `plat_gpu_tex_read`, `capture_depth`, `capture_efb`, texdt verify, stereo.c `read_grid`, `shot_target`). The one-time init flushes are not changed (gpu.c copy-target init, blank texture; stereo.c snapshot and indices). menu.c `present_bottom` is not changed (paused path).

Timing: under gpuclean the gxdirect stats line (with `gxthreadstats=N`; gxdirect is on by default) now ends with `heap stores N, X us each`, and reports `svc store` or `GSP flush`. The cost of a 32 MiB store is not measured. qtmbench measured up to 2 MiB: 12-25 us clean, up to 70 us dirty. The time stays flat with the size, which agrees with a whole-L1 clean (the L2 is write-through), but it is not proven for 32 MiB.

Open risk (check on the console): the cache operations of the ARM11 MPCore by MVA are not broadcast to the other cores. The record's stores run on the render thread, but the game thread (core 0) wrote the data. Today's GSP flush runs in GSP's thread, not on the writer's core either, and the picture is correct. So the kernel's process cache operations must reach the other cores (or the lines are already gone). gpu.c's comment at `plat_gpu_stage_flush` says the opposite. If gpustore or gpuclean shows a wrong picture on the console, the cause is this, and the A/B is `gpustore=1 gxflushrender=0` (the stream stores then run on the writer thread).

## 5. Coherency (qtmbench `gpu_wr_inval_cpu_rd` 100 % stale)

The **test** is wrong, not the sequence. The GPU writer in `coh_one` was `GX_MemoryFill` (PSC) into linear/QTM, and the PSC fill does not write correct data outside VRAM (gpu_check `fill_dst` MISMATCH, 262,144 bad pixels in linear and QTM). The log says so: `gpu_wr_cpu_rd_noinval ... (the fill did not reach memory)`. Fix (libs/ctr-devkit/qtmbench/source/gpu.c `coh_one`): the PSC fills the VRAM region, then a TextureCopy VRAM -> linear/QTM is the GPU write. To confirm, run qtmbench again with `only=coherency` (below).

The port's CPU readbacks of GPU output:
- `plat_gpu_tex_read`, `capture_efb`, `capture_depth`, stereo `shot_target`: a DisplayTransfer into linear with an invalidate before and after the transfer. The sequence is correct (the invalidate after the GPU write is the one that matters).
- stereo `read_grid`: invalidate of `s_dlin` before the read. Correct if the transfer that writes it is done (that sequence was not changed here).
- texdt verify: an invalidate after the fence. Correct.
- **GXPeekARGB (`plat_gpu_peek_argb`)**: the CPU reads the EFB in VRAM directly, with **no invalidate**. VRAM is mapped cacheable (qtmbench pte: inner WB-WA). A second peek in the same 32-byte line after the GPU drew again can read the old pixel. Fix behind `peekinval=1` (gpu.c `plat_gpu_peek_argb`). Default off, because it can change what the game reads (from stale to correct).

## 6. QTM: can more than 2 MiB be mapped?

No. The facts:
- The map test's `qtm+2M ... base=1EA00000 size=600000 state=free` is the unmapped virtual gap between the QTM mapping (ends 0x1EA00000) and VRAM's virtual address (0x1F000000). It is 6 MiB of free address space, not 6 MiB of free QTM RAM.
- QTM physical RAM is 4 MiB at PA 0x1F000000. port3ds/rsf/ttyd.rsf (header comment) and memplace.c: offsets 0x200000-0x37FFFF belong to the qtm service and the kernel (the last 128 KiB to the kernel), and mapping more crashed the qtm sysmodule. Retail titles map 2 MiB.
- The mapping is static (ExHeader `MemoryMapping 1e800000-1e9fffff`), not made with svcControlMemory. qtmbench `alias_map qtm` (svcControlMemory MAP of a QTM page) returned E0E01BF5 (invalid address/state), and `prot_to_r qtm` also returned E0E01BF5. The application cannot remap or extend it at run time.

## 7. Measurement runs for the planner

Build the CIA (LTO) of this branch (QTM needs the CIA; the 3dsx has no QTM).

Identity in Azahar (byte-identical shots is the goal for every switch):

    tools/port3ds/determ_ab.py --a "" --b "gpustore=1" --scenes gor_01,battle
    tools/port3ds/determ_ab.py --a "" --b "gpuclean=1" --scenes gor_01,battle
    tools/port3ds/determ_ab.py --a "" --b "gpuplace=1" --scenes gor_01,battle
    tools/port3ds/determ_ab.py --a "gxone=1 gxchunk=1" --b "gxone=1 gxchunk=1 gpuplace=1" --scenes gor_01,battle
    tools/port3ds/determ_ab.py --a "vramtex=1" --b "vramtex=1 gpuplace=1" --scenes gor_01,battle
    tools/port3ds/determ_ab.py --a "" --b "peekinval=1" --scenes gor_01,battle

In Azahar the cache switches can only show that nothing breaks (no caches). The frame list in QTM as a command list (`gpuplacek`) is new in Azahar: if it fails there, it says nothing about the console. Azahar's GPU did read the index arena from QTM (PORT_3DS_QTM.md section 10).

In the logs, check: `[MEM] placed ...` lines, `[MEM] fallbacks:`, `[MEM] gx frame list: takes its reservation`, `[MEM] VRAM tier open`, `vramtex: tier block ... (memplace)`, `gpu: cleans before GPU reads by svcStoreProcessDataCache`.

Console (owner go needed; dry run first):

    N3DS_IP=192.168.8.221 tools/port3ds/hw_baseline.py --dry-run --scenes gor_01,hei_01 --configs D,gpustore,gpuclean,gpuplace,K,gpuplacek,vramtex,gpuall
    N3DS_IP=192.168.8.221 tools/port3ds/hw_baseline.py --scenes gor_01,hei_01 --configs D,gpustore,gpuclean,gpuplace,K,gpuplacek,vramtex,gpuall

Compare frame ms, core-0 busy and render ms against D (and gpuplacek against K). In the run logs, read the gxdirect line `heap stores N, X us each` (gpuclean, gpuall). The picture on the console must be checked too: at least one `determ shots=1 shotfrom=780 shotmax=6` run per switch set, compared with D's shots, before any of these switches becomes a default.

qtmbench coherency re-run (the fixed test; console, owner go):

    tools/port3ds/build.sh libs/ctr-devkit
    N3DS_IP=192.168.8.221 tools/port3ds/qtm_bench.py run --switches "only=coherency"

Expected: `gpu_wr_inval_cpu_rd` 0 % stale and `gpu_wr_cpu_rd_noinval` > 0 % (the stale lines without an invalidate) in linear and QTM.

## Not done / follow-ups

- citro3d command buffer (2 MiB linear, 155 KB/frame) to QTM: citro3d allocates it inside C3D_Init. Moving it needs `GPUCMD_SetBuffer` or the context's cmdBuf fields (offsets only from the disassembly). Not done. The QTM space for it exists only if the gx record goes to HEAP.
- Record vertex arenas (2 x 3.75 MiB) and immediate stream chunks: too large for QTM as sized today. A QTM tier for the immediate streams needs a smaller ring and a fallback to linear when it is full. Not done.
- gxone class blocks and the chunk store are CPU-only (COPY mode) but take linear memory and the chunk store is flagged GPU_READ. Not changed. They could be HEAP.
- The stereo snapshot (2 MiB, GPU write + texture read in linear) does not fit the VRAM that is left (1510 KB). efb608 would free 1664 KB, but efb608 is not byte-identical (owner question 1e).
- memplace is not locked: the late registrations (vramtex on the render thread, gx ring) are not expected to run at the same time. This is the same as before.
- With `gpufence=0`, the fence-guarded vramtex frees under gpuplace wait for `s_gpu_done_seq`. If the fence does not advance, the zombie list fills and evictions stop. The picture stays correct (the textures stay in VRAM or linear), but the tier stops adapting.
