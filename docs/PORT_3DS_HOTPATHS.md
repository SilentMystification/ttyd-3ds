# New 3DS hot paths: method-level breakdown (2026-12-04)

Purpose: a ranking of the expensive functions and hot paths of the current build, per thread, as a starting point for ARM11 work (16 KB L1 I and D, 2 MB L2, FCRAM about 168 cycles, L2 27, L1 4; the core 2 PMU run showed IPC 0.336 and 32% data-dependency stalls). Nothing in the source was changed for this document.

## 1. Method and limits

| Item | Value |
|---|---|
| Tool | `tools/port3ds/pc_sample.py`, Azahar route only (`run_azahar.py --gdb`), `--interval 200 --data`, switches `map=<map> story=30 fastboot seed=1 vsync=0 wdog=900 framemark=700 memmap` |
| Start | After "frame 700 reached" (the warp has settled) |
| gor_01 | 147 stops in 50.4 s (2 940 thread samples, 2.9 Hz). Game thread 130 busy stops, gxback 122 busy stops, render 5 busy stops. Build: the dev ELF of HEAD `39273960`. |
| pik_00 | 166 stops in 56.6 s (3 320 thread samples). Game thread 153 busy stops, gxback 135, render 8. Build: the dev ELF after the merge of `gxnofence` (see the warning below). |
| Precision | A share of a function is +-4 points (95%) for 10% and +-2 points for 3%. Treat anything under 2% (3 stops) as noise. The tables show the 24 largest only. |
| Data mode | Worked (233 and 236 memory samples, 7 to 8% of the thread samples; the rest were blocked in a service call or non-memory instructions). Too sparse for a per-structure ranking; used here only to confirm the points marked "data" below. |

Warning on builds: another session merged `gxnofence` (and later `gameprof`) into `port3ds` and rebuilt `build/3ds/game-dev` between my two runs. The gor_01 run is the build the task named (`39273960`). The pik_00 run is one merge later (frame-end barrier removed, `gxnofence`); the other differences since `39273960` are in the profiler and in files that do not change the hot paths below. The "both maps" lines add the two runs and are a ranking, not a measurement. Function and line names in the notes come from the source of `39273960`; the sampler's `file:line` of a hot PC is inlining-affected and is not repeated here except where it explains a result.

Azahar has no cache model. The ranking is by instructions executed (and by where Azahar's timing puts the guest), not by cache misses. The console PMU per scope will come from the separate `gameprof` tool; the cache and stall claims in section 4 are therefore reasoning from the structure sizes, to be confirmed by `gameprof`. The estimate "ms/frame" is the busy share times the console thread busy time (game 22.3 ms including a 1.4 ms frame-end wait, gxback 19.2 ms, render about 2.5 ms of the 1 to 4 ms range). Azahar's timing is not the console's: a function with a different cost per instruction (a divide, a cache miss) is mis-weighted.

Thread identification (the sampler prints raw thread numbers): game = the thread with the game code on core 0; `gxback` = the thread in `dec_main` (core 2); render = the thread that calls `gspSubmitGxCommand`; audio (musyx DSP, 46 to 59% busy in Azahar) and the log writer (`newRow`, `consoleDrawChar`, caused by the `memmap` switch and the file log) are not part of the table.

### Two cautions that change how to read the numbers

1. The gxback thread spins. After a run of events `dec_main` polls the write index up to `s_spin` = 4096 times (each poll is a SEQ_CST load, which on ARMv6 is a load plus a barrier) before it sleeps, and the busy counter `s_d_busy` includes that time. The data mode confirms it: the loads of `s_pub` (gor_01) and `s_spin` (pik_00) at `dec_main` are the poll. `dec_main` is 19.0% of the gxback samples in gor_01 and 7.8% in pik_00; most of that is the poll. So part of the console's 19.2 ms for gxback is waiting, not decoding (an estimate from the sampler: 1 to 3.5 ms of it). Core 2 is the critical thread, so this does not make the frame slower, but the 19.2 ms is not all work, and the spin traffic on the shared index line competes with the game thread's stores to the same line.
2. The render thread is almost always asleep in Azahar (13 busy stops out of 313; nearly all in `svcSendSyncRequest` from `gspSubmitGxCommand`). On the console it costs 1 to 4 ms because the real GSP service calls and the command-buffer flush are slow there. Nothing in the Azahar sample ranks code inside it; use `gameprof` for the render thread.

## 2. Game thread (core 0)

Console: 22.3 ms busy per frame, of which 1.4 ms is the frame-end wait. Azahar showed 7.8% (pik_00) and 6.9% (gor_01) of stops waiting in `svcArbitrateAddress*` (ring full or waiting on core 2: `gx_split_copy_disp`, `switch_away`).

### Hot paths (both maps)

| Group | Self % of busy | ms/frame |
|---|---|---|
| GX setters / state event emit | 23.7 | 5.28 |
| Map / draw / model game code | 21.2 | 4.73 |
| libc memory / string | 12.0 | 2.68 |
| Hit / collision | 9.2 | 2.05 |
| List call / immediate emit (game side of gx_split) | 7.8 | 1.73 |
| Matrix and vector math | 7.4 | 1.65 |
| Other | 0.4 | 0.08 |
| (waits, not in the busy share above: svcArbitrateAddressNoTimeout, svcArbitrateAddress) | n=30 | - |

How the groups were formed: "GX setters / state event emit" is the GX library side on the game thread (the setters, `state_event_i` copying the changed state words into the ring, the baked-state deltas of `gx_ret_apply`, the layout memo `apply_layout`); "Map / draw / model game code" is the game's own display code (`mapDisp`, `renderProc`, `shadowDisp`, `animSetMaterial_TextureMemo`, `portAnimPoseMainBody`'s copy); the libc line is `memcpy`/`memcmp`/`strcmp`, whose callers cannot be named because those routines use LR as scratch (by source: the layout/material memo compares, the 48-byte matrix compare in `mac_apply`, state copies, and `strcmp` of `mapGetMapObj` and the `memmap` probe).

### gor_01 (build `39273960`), 130 busy stops

| Function | Self n | Self % | Incl % | ms/frame (self) | Top callers | Where |
|---|---|---|---|---|---|---|
| `state_event_i` | 16 | 12.3 | 12.3 | 2.74 | (leaf, LR scratch) | gx_split.c:1356 (discriminator 2) |
| `memcmp` | 11 | 8.5 | 8.5 | 1.89 | (leaf, LR scratch) | strtoul.c:? |
| `hitCheckVecFilter_impl` | 9 | 6.9 | 6.9 | 1.54 | hitCheckVecFilter_impl | hitdrv.c:1368 |
| `memcpy_as4` | 8 | 6.2 | 6.2 | 1.37 | portAnimPoseMainBody | system.c:1445 |
| `memcpy` | 5 | 3.8 | 3.8 | 0.86 | (leaf, LR scratch) | strstr.c:? |
| `shadowDisp` | 4 | 3.1 | 3.1 | 0.69 | shadowDisp | shadowdrv.c:1569 |
| `mapDisp` | 4 | 3.1 | 4.6 | 0.69 | mapDisp | mapdrv.c:3750 (discriminator 1) |
| `GXLoadPosMtxImm` | 3 | 2.3 | 2.3 | 0.51 | _mapDispMapObj, renderProc.isra.0 | gx_state.c:512 (discriminator 45) |
| `gx_ret_apply` | 3 | 2.3 | 2.3 | 0.51 | (leaf, LR scratch) | gx_ret.c:293 |
| `lightCheckCharaLight` | 3 | 2.3 | 2.3 | 0.51 | lightCheckCharaLight | lightdrv.c:341 (discriminator 1) |
| `load_pos_mtx_fast` | 3 | 2.3 | 2.3 | 0.51 | (leaf, LR scratch) | gx_state.c:1932 (discriminator 3) |
| `pushGXModelMtx_TransformNode__` | 3 | 2.3 | 2.3 | 0.51 | pushGXModelMtx_TransformNode__ | animdrv.c:5630 |
| `GXInitTexObjLOD` | 2 | 1.5 | 1.5 | 0.34 | iconGX, TEXGetGXTexObjFromPalette | gx_tex.c:1997 |
| `PSMTX44MultVec` | 2 | 1.5 | 1.5 | 0.34 | mapDisp | mtx_sdk.c:15 |
| `_mapDispMapObj` | 2 | 1.5 | 3.8 | 0.34 | _mapDispMapObj | mapdrv.c:3003 |
| `load_tex_obj_fast` | 2 | 1.5 | 1.5 | 0.34 | animSetMaterial_TextureMemo | gx_state.c:1681 |
| `mapGetMapObj` | 2 | 1.5 | 1.5 | 0.34 | mapGetMapObj | mapdrv.c:5407 (discriminator 2) |
| `apply_layout` | 2 | 1.5 | 1.5 | 0.34 | (leaf, LR scratch) | gx_memo.c:89 (discriminator 3) |
| `strcmp` | 2 | 1.5 | 1.5 | 0.34 | (leaf, LR scratch) | memmap_dump.c:67 (discriminator 2) |
| `gx_imm_spans` | 2 | 1.5 | 1.5 | 0.34 | (leaf, LR scratch) | gx_pipe.c:615 (discriminator 2) |
| `dispProc.isra.0` | 2 | 1.5 | 1.5 | 0.34 | dispProc.isra.0 | animdrv.c:7054 |
| `C_MTXInvXpose` | 2 | 1.5 | 1.5 | 0.34 | renderProc.isra.0 | mtx_sdk.c:158 |
| `nmapDrawParts` | 2 | 1.5 | 2.3 | 0.34 | _mapDispMapObj, nmapObjOutside.isra.0 | mapdrv.c:2576 |
| `animSetMaterial_TextureMemo` | 2 | 1.5 | 3.8 | 0.34 | animSetMaterial_TextureMemo | animdrv.c:6198 |

Groups, gor_01:

| Group | Self % of busy | ms/frame |
|---|---|---|
| GX setters / state event emit | 28.5 | 6.35 |
| Map / draw / model game code | 26.2 | 5.83 |
| libc memory / string | 13.8 | 3.09 |
| Hit / collision | 6.9 | 1.54 |
| Matrix and vector math | 4.6 | 1.03 |
| List call / immediate emit (game side of gx_split) | 4.6 | 1.03 |
| Other | 0.8 | 0.17 |
| (waits, not in the busy share above: svcArbitrateAddressNoTimeout, svcArbitrateAddress) | n=17 | - |

### pik_00 (build after `gxnofence`), 153 busy stops

| Function | Self n | Self % | Incl % | ms/frame (self) | Top callers | Where |
|---|---|---|---|---|---|---|
| `hitCheckVecFilter_impl` | 17 | 11.1 | 12.4 | 2.48 | hitCheckVecFilter_impl | hitdrv.c:1376 |
| `state_event_i` | 10 | 6.5 | 6.5 | 1.46 | (leaf, LR scratch) | gx_split.c:1363 (discriminator 2) |
| `memcpy` | 7 | 4.6 | 4.6 | 1.02 | (leaf, LR scratch) | ??:? |
| `memcmp` | 7 | 4.6 | 4.6 | 1.02 | (leaf, LR scratch) | ??:? |
| `gx_ret_apply` | 6 | 3.9 | 3.9 | 0.87 | (leaf, LR scratch) | gx_ret_delta.h:104 |
| `nmapObjOutside.isra.0` | 6 | 3.9 | 4.6 | 0.87 | nmapObjOutside.isra.0 | gx_cull.h:42 |
| `gx_imm_spans` | 6 | 3.9 | 3.9 | 0.87 | (leaf, LR scratch) | gx_pipe.c:861 |
| `mapDisp` | 4 | 2.6 | 4.6 | 0.58 | mapDisp | mapdrv.c:3810 (discriminator 2) |
| `apply_layout` | 4 | 2.6 | 2.6 | 0.58 | (leaf, LR scratch) | gx_memo.c:163 |
| `lightGetCharaAmbient` | 3 | 2.0 | 2.0 | 0.44 | (leaf, LR scratch) | lightdrv.c:323 (discriminator 2) |
| `ring_commit` | 3 | 2.0 | 2.0 | 0.44 | gx_split_call_close | gx_split.c:713 |
| `GXSetViewport` | 3 | 2.0 | 2.6 | 0.44 | gx_wide_update, projShadowEnd.constprop.0 | gx_state.c:900 |
| `PSMTX44MultVec` | 3 | 2.0 | 2.0 | 0.44 | mapDisp | mtx_sdk.c:1771 |
| `dispDraw` | 3 | 2.0 | 3.3 | 0.44 | camDraw | dispdrv.c:114 (discriminator 2) |
| `gx_dlcache_run_lists` | 3 | 2.0 | 2.0 | 0.44 | gx_perf_frame_no | gx_dlcache.c:2198 (discriminator 2) |
| `nmapDrawParts` | 3 | 2.0 | 3.3 | 0.44 | (leaf, LR scratch) | mapdrv.c:2831 |
| `C_MTXInvXpose` | 2 | 1.3 | 1.3 | 0.29 | renderProc.isra.0 | mtx_sdk.c:231 |
| `mapSetMaterialLight` | 2 | 1.3 | 1.3 | 0.29 | renderProc.isra.0 | mapdrv.c:5056 (discriminator 1) |
| `portFsort` | 2 | 1.3 | 1.3 | 0.29 | portFsort | system.c:701 (discriminator 1) |
| `gx_split_imm_i.part.0` | 2 | 1.3 | 2.0 | 0.29 | gx_split_imm_i.part.0 | gx_split.c:1495 |
| `strcmp` | 2 | 1.3 | 1.3 | 0.29 | (leaf, LR scratch) | msl.c:64 |
| `load_pos_mtx_fast` | 2 | 1.3 | 2.0 | 0.29 | (leaf, LR scratch) | gx_state.c:635 (discriminator 2) |
| `PSVECSubtract` | 2 | 1.3 | 1.3 | 0.29 | hitCheckVecFilter_impl | mtx_sdk.c:1776 |
| `bat_same_state` | 2 | 1.3 | 0.0 | 0.29 | (leaf, LR scratch) | gx_dlcache.c:1326 (discriminator 1) |

Groups, pik_00:

| Group | Self % of busy | ms/frame |
|---|---|---|
| GX setters / state event emit | 19.6 | 4.37 |
| Map / draw / model game code | 17.0 | 3.79 |
| Hit / collision | 11.1 | 2.48 |
| libc memory / string | 10.5 | 2.33 |
| List call / immediate emit (game side of gx_split) | 10.5 | 2.33 |
| Matrix and vector math | 9.8 | 2.19 |
| (waits, not in the busy share above: svcArbitrateAddressNoTimeout) | n=13 | - |

### Both maps, 283 busy stops (the ranking used in section 4)

| Function | Self n | Self % | Incl % | ms/frame (self) | Top callers | Where |
|---|---|---|---|---|---|---|
| `state_event_i` | 26 | 9.2 | 9.2 | 2.05 | (leaf, LR scratch) | gx_split.c:1356 (discriminator 2) |
| `hitCheckVecFilter_impl` | 26 | 9.2 | 9.9 | 2.05 | hitCheckVecFilter_impl | hitdrv.c:1368 |
| `memcmp` | 18 | 6.4 | 6.4 | 1.42 | (leaf, LR scratch) | strtoul.c:? |
| `memcpy` | 12 | 4.2 | 4.2 | 0.95 | (leaf, LR scratch) | strstr.c:? |
| `memcpy_as4` | 9 | 3.2 | 2.8 | 0.71 | portAnimPoseMainBody | system.c:1445 |
| `gx_ret_apply` | 9 | 3.2 | 3.2 | 0.71 | (leaf, LR scratch) | gx_ret.c:293 |
| `mapDisp` | 8 | 2.8 | 4.6 | 0.63 | mapDisp | mapdrv.c:3750 (discriminator 1) |
| `gx_imm_spans` | 8 | 2.8 | 2.8 | 0.63 | (leaf, LR scratch) | gx_pipe.c:615 (discriminator 2) |
| `nmapObjOutside.isra.0` | 7 | 2.5 | 3.2 | 0.55 | nmapObjOutside.isra.0 | gx_cull.h:42 |
| `apply_layout` | 6 | 2.1 | 2.1 | 0.47 | (leaf, LR scratch) | gx_memo.c:89 (discriminator 3) |
| `load_pos_mtx_fast` | 5 | 1.8 | 2.1 | 0.39 | (leaf, LR scratch) | gx_state.c:1932 (discriminator 3) |
| `pushGXModelMtx_TransformNode__` | 5 | 1.8 | 2.8 | 0.39 | pushGXModelMtx_TransformNode__, dispProc.isra.0 | animdrv.c:5630 |
| `PSMTX44MultVec` | 5 | 1.8 | 1.8 | 0.39 | mapDisp | mtx_sdk.c:15 |
| `nmapDrawParts` | 5 | 1.8 | 2.8 | 0.39 | _mapDispMapObj, nmapObjOutside.isra.0 | mapdrv.c:2576 |
| `shadowDisp` | 4 | 1.4 | 1.4 | 0.32 | shadowDisp | shadowdrv.c:1569 |
| `strcmp` | 4 | 1.4 | 1.4 | 0.32 | (leaf, LR scratch) | memmap_dump.c:67 (discriminator 2) |
| `C_MTXInvXpose` | 4 | 1.4 | 1.4 | 0.32 | renderProc.isra.0 | mtx_sdk.c:158 |
| `gx_dlcache_run_lists` | 4 | 1.4 | 1.1 | 0.32 | gx_perf_frame_no | gx_bigmem.h:15 |
| `GXLoadPosMtxImm` | 3 | 1.1 | 1.1 | 0.24 | _mapDispMapObj, renderProc.isra.0 | gx_state.c:512 (discriminator 45) |
| `lightCheckCharaLight` | 3 | 1.1 | 1.1 | 0.24 | lightCheckCharaLight | lightdrv.c:341 (discriminator 1) |
| `lightGetCharaAmbient` | 3 | 1.1 | 1.1 | 0.24 | (leaf, LR scratch) | lightdrv.c:323 (discriminator 2) |
| `ring_commit` | 3 | 1.1 | 1.1 | 0.24 | gx_split_call_close | gx_split.c:713 |
| `GXSetViewport` | 3 | 1.1 | 1.4 | 0.24 | gx_wide_update, projShadowEnd.constprop.0 | gx_state.c:900 |
| `dispDraw` | 3 | 1.1 | 1.8 | 0.24 | camDraw | dispdrv.c:114 (discriminator 2) |

## 3. gxback decode thread (core 2)

Console: 19.2 ms busy per frame (including the spin, see above). The thread reads the event ring the game thread writes, rebuilds the GX state, decides the shader and uniforms, converts immediate vertices, and draws into the PICA command lists (`plat_gpu_*`, `oh_*`). Its callers are not visible: almost every function is entered by `dec_one` through inlining or tail calls, so the "top callers" column is thin.

### Hot paths (both maps)

| Group | Self % of busy | ms/frame |
|---|---|---|
| Uniform / vertex-shader constants path | 28.8 | 5.53 |
| Decode loop / state decode | 22.2 | 4.26 |
| Draw record / chunk / batch | 19.8 | 3.81 |
| libc memory / string | 11.3 | 2.17 |
| Textures | 6.2 | 1.20 |
| State rebuild / PICA state | 6.2 | 1.20 |
| Other | 1.9 | 0.37 |
| (waits, not in the busy share above: svcArbitrateAddress, svcArbitrateAddressNoTimeout) | n=56 | - |

"Uniform / vertex-shader constants path" = `vsh_state_dirty` and its parts (`vsh_part_tex`, `vsh_part_color`, `vsh_part_clip`), `plat_gpu_vsh_const`, `vsh_const_rows_m`, `vunif_u`, `group_for`, `oh_rows_v`. "Draw record / chunk / batch" = `gx_draw_vsh`, `oh_draw`, `plat_gpu_chunk_draw`, `gx_draw_batch_begin`, `plat_gpu_stream_*`, `gx_draw_indexed_fl`. "Decode loop" includes the spin of `dec_main` and `dec_state` (copy of the state words into the decode side's mirror).

### gor_01 (build `39273960`), 122 busy stops

| Function | Self n | Self % | Incl % | ms/frame (self) | Top callers | Where |
|---|---|---|---|---|---|---|
| `dec_main` | 28 | 23.0 | 23.0 | 4.41 | gx_draw_imm_fl | gx_split.c:1465 |
| `vsh_state_dirty` | 9 | 7.4 | 7.4 | 1.42 | gx_split_wd_slow | gx_draw.c:2820 |
| `memcpy` | 9 | 7.4 | 7.4 | 1.42 | (leaf, LR scratch) | strstr.c:? |
| `group_for` | 5 | 4.1 | 4.1 | 0.79 | (leaf, LR scratch) | gx_vsh.c:248 |
| `gx_tex_frame_end` | 4 | 3.3 | 3.3 | 0.63 | find_def.part.0 | gx_tex.c:2453 |
| `gx_imm_convert_plan` | 4 | 3.3 | 3.3 | 0.63 | (leaf, LR scratch) | gx_pipe.c:383 |
| `handle_for_impl` | 4 | 3.3 | 3.3 | 0.63 | (leaf, LR scratch) | gx_tex.c:1222 |
| `vsh_const_rows_m` | 4 | 3.3 | 4.1 | 0.63 | oh_const, plat_gpu_vsh_const_d | gpu.c:3467 |
| `vunif_u.part.0` | 3 | 2.5 | 2.5 | 0.47 | vsh_const_rows_m | - |
| `build_dirty` | 3 | 2.5 | 2.5 | 0.47 | tex_units_from | gx_draw.c:1023 |
| `plat_gpu_vsh_const` | 3 | 2.5 | 3.3 | 0.47 | (leaf, LR scratch) | gpu.c:1496 (discriminator 2) |
| `oh_draw.part.0` | 3 | 2.5 | 4.1 | 0.47 | plat_gpu_vsh_drawl | gpu.c:4371 |
| `gx_draw_vsh` | 3 | 2.5 | 4.1 | 0.47 | rec_for, gx_draw_vsh | gx_draw.c:3755 |
| `LightLock_Unlock` | 2 | 1.6 | 1.6 | 0.31 | one_put.constprop.0, gx_vsh_imm_commit | - |
| `gx_vsh_route` | 2 | 1.6 | 1.6 | 0.31 | rec_for | gx_vsh.c:884 |
| `plat_gpu_imm_end` | 2 | 1.6 | 2.5 | 0.31 | (leaf, LR scratch) | gpu.c:4474 |
| `plat_gpu_vsh_const_d` | 2 | 1.6 | 2.5 | 0.31 | (leaf, LR scratch) | gpu.c:1413 |
| `oh_rows_v` | 2 | 1.6 | 1.6 | 0.31 | plat_gpu_imm_end, oh_unif_flush | gpu.c:5932 (discriminator 2) |
| `dec_state` | 2 | 1.6 | 1.6 | 0.31 | (leaf, LR scratch) | gx_split.c:278 |
| `ensure_state` | 2 | 1.6 | 1.6 | 0.31 | ensure_state, gx_split_wd_slow | gx_draw.c:799 |
| `plat_gpu_chunk_draw` | 2 | 1.6 | 1.6 | 0.31 | (leaf, LR scratch) | gpu.c:6411 |
| `gx_draw_indexed_fl` | 2 | 1.6 | 1.6 | 0.31 | gx_vsh_imm_commit | gx_draw.c:3547 |
| `w_nanim` | 2 | 1.6 | 1.6 | 0.31 | (leaf, LR scratch) | gx_misc.c:413 |
| `memcmp` | 2 | 1.6 | 0.0 | 0.31 | (leaf, LR scratch) | ??:? |

### pik_00 (build after `gxnofence`), 135 busy stops

| Function | Self n | Self % | Incl % | ms/frame (self) | Top callers | Where |
|---|---|---|---|---|---|---|
| `memcpy` | 14 | 10.4 | 10.4 | 1.99 | (leaf, LR scratch) | ??:? |
| `dec_main` | 13 | 9.6 | 10.4 | 1.85 | gx_draw_imm_fl | gx_split.c:1112 (discriminator 3) |
| `gx_imm_convert_plan` | 11 | 8.1 | 8.1 | 1.56 | (leaf, LR scratch) | gx_pipe.c:658 |
| `vunif_u.part.0` | 9 | 6.7 | 6.7 | 1.28 | vsh_const_rows_m | gpu.c:3311 (discriminator 4) |
| `plat_gpu_vsh_const` | 9 | 6.7 | 7.4 | 1.28 | gx_draw_vsh | gpu.c:1412 (discriminator 2) |
| `vsh_state_dirty` | 8 | 5.9 | 5.9 | 1.14 | gx_split_wd_slow | gx_draw.c:2801 |
| `dec_state` | 7 | 5.2 | 5.2 | 1.00 | dec_one | gx_split.c:774 |
| `gx_tex_frame_end` | 5 | 3.7 | 3.7 | 0.71 | find_def.part.0 | gx_tex.c:1761 (discriminator 2) |
| `plat_gpu_stream_uncommit` | 4 | 3.0 | 3.0 | 0.57 | (leaf, LR scratch) | gpu.c:1279 |
| `plat_gpu_chunk_draw` | 4 | 3.0 | 3.0 | 0.57 | plat_gpu_chunk_draw | gpu.c:6341 |
| `group_for` | 4 | 3.0 | 3.0 | 0.57 | (leaf, LR scratch) | gx_vsh.c:1096 |
| `gx_draw_batch_begin` | 3 | 2.2 | 3.0 | 0.43 | (leaf, LR scratch) | gx_draw.c:3742 (discriminator 4) |
| `plat_gpu_stream_commit` | 3 | 2.2 | 2.2 | 0.43 | (leaf, LR scratch) | gpu.c:1277 |
| `dec_one` | 3 | 2.2 | 3.7 | 0.43 | dec_main, gx_split_wd_slow | gx_split.c:950 |
| `one_put.constprop.0` | 2 | 1.5 | 1.5 | 0.28 | oh_state_one.constprop.0, one_put.constprop.0 | gpu.c:5331 |
| `memcmp` | 2 | 1.5 | 1.5 | 0.28 | (leaf, LR scratch) | ??:? |
| `ensure_state` | 2 | 1.5 | 1.5 | 0.28 | gx_split_wd_slow, gx_draw_vsh | gx_draw.c:2202 (discriminator 2) |
| `plat_gpu_vsh_const_d` | 2 | 1.5 | 1.5 | 0.28 | (leaf, LR scratch) | gpu.c:1399 |
| `memset` | 2 | 1.5 | 1.5 | 0.28 | (leaf, LR scratch) | ??:? |
| `bat_close_w` | 2 | 1.5 | 1.5 | 0.28 | gx_perf_frame_no, bat_close_w | gx_dlcache.c:1565 (discriminator 1) |
| `oh_rows_v` | 2 | 1.5 | 2.2 | 0.28 | plat_gpu_imm_end, oh_unif_flush | gpu.c:4494 |
| `build_dirty` | 2 | 1.5 | 2.2 | 0.28 | (leaf, LR scratch) | gx_draw.c:1119 |
| `handle_for_impl` | 2 | 1.5 | 1.5 | 0.28 | (leaf, LR scratch) | gx_tex.c:2214 (discriminator 1) |
| `gx_draw_indexed_fl` | 1 | 0.7 | 0.0 | 0.14 | gx_draw_indexed_fl | gx_draw.c:3634 |

### Both maps, 257 busy stops (the ranking used in section 4)

| Function | Self n | Self % | Incl % | ms/frame (self) | Top callers | Where |
|---|---|---|---|---|---|---|
| `dec_main` | 41 | 16.0 | 16.3 | 3.06 | gx_draw_imm_fl | gx_split.c:1465 |
| `memcpy` | 23 | 8.9 | 8.9 | 1.72 | (leaf, LR scratch) | strstr.c:? |
| `vsh_state_dirty` | 17 | 6.6 | 6.6 | 1.27 | gx_split_wd_slow | gx_draw.c:2820 |
| `gx_imm_convert_plan` | 15 | 5.8 | 5.8 | 1.12 | (leaf, LR scratch) | gx_pipe.c:383 |
| `vunif_u.part.0` | 12 | 4.7 | 4.7 | 0.90 | vsh_const_rows_m | - |
| `plat_gpu_vsh_const` | 12 | 4.7 | 5.4 | 0.90 | gx_draw_vsh | gpu.c:1496 (discriminator 2) |
| `group_for` | 9 | 3.5 | 3.5 | 0.67 | (leaf, LR scratch) | gx_vsh.c:248 |
| `gx_tex_frame_end` | 9 | 3.5 | 3.5 | 0.67 | find_def.part.0 | gx_tex.c:2453 |
| `dec_state` | 9 | 3.5 | 3.5 | 0.67 | dec_one | gx_split.c:278 |
| `handle_for_impl` | 6 | 2.3 | 2.3 | 0.45 | (leaf, LR scratch) | gx_tex.c:1222 |
| `plat_gpu_chunk_draw` | 6 | 2.3 | 2.3 | 0.45 | plat_gpu_chunk_draw | gpu.c:6411 |
| `vsh_const_rows_m` | 5 | 1.9 | 3.9 | 0.37 | oh_const, plat_gpu_vsh_const_d | gpu.c:3467 |
| `build_dirty` | 5 | 1.9 | 2.3 | 0.37 | tex_units_from | gx_draw.c:1023 |
| `plat_gpu_stream_uncommit` | 5 | 1.9 | 1.6 | 0.37 | (leaf, LR scratch) | gpu.c:10784 |
| `oh_draw.part.0` | 4 | 1.6 | 1.9 | 0.30 | plat_gpu_vsh_drawl | gpu.c:4371 |
| `gx_draw_vsh` | 4 | 1.6 | 3.1 | 0.30 | rec_for, gx_draw_vsh | gx_draw.c:3755 |
| `plat_gpu_vsh_const_d` | 4 | 1.6 | 1.9 | 0.30 | (leaf, LR scratch) | gpu.c:1413 |
| `oh_rows_v` | 4 | 1.6 | 1.9 | 0.30 | plat_gpu_imm_end, oh_unif_flush | gpu.c:5932 (discriminator 2) |
| `ensure_state` | 4 | 1.6 | 1.6 | 0.30 | gx_split_wd_slow, ensure_state | gx_draw.c:799 |
| `memcmp` | 4 | 1.6 | 0.8 | 0.30 | (leaf, LR scratch) | ??:? |
| `gx_draw_batch_begin` | 4 | 1.6 | 1.6 | 0.30 | (leaf, LR scratch) | gx_draw.c:250 |
| `gx_draw_indexed_fl` | 3 | 1.2 | 0.8 | 0.22 | gx_vsh_imm_commit, gx_draw_indexed_fl | gx_draw.c:3547 |
| `plat_gpu_stream_commit` | 3 | 1.2 | 1.2 | 0.22 | (leaf, LR scratch) | gpu.c:1277 |
| `dec_one` | 3 | 1.2 | 1.9 | 0.22 | dec_main, gx_split_wd_slow | gx_split.c:950 |

## 4. Render thread

Both maps, 13 busy stops: 12 in `svcSendSyncRequest` (called from `gspSubmitGxCommand`) and 1 in `svcFlushProcessDataCache` (`rec_clean`). The thread waits in `LightEvent_Wait` the rest of the time (96.6% of its stops in gor_01). That is all Azahar can say; the console's 1 to 4 ms is the GSP service round trip (`GSPGPU_*` command submission and the data-cache flush of each record), which Azahar does as a function call. Per console measurement, not here: `gameprof`.

## 5. Hardware-fit notes: top 10 game-thread functions

Sizes below come from the struct definitions in the source. A 3DS L1 line is 32 bytes. `gx` is the game thread's GxState: 5 060 bytes (158 lines, a third of the 16 KB L1 D); `gx_split_w` is the decode side's mirror of the same layout (5 060 bytes); both are in the program's .bss, which is FCRAM. "Core 1" says whether the work could move to core 1 (80% free; the alarm, arq and card threads only).

1. **`state_event_i`** (gx_split.c; 9.2% of busy, about 2.0 ms/frame; 12% on gor_01). Called at each state boundary (before a draw or list call that follows setters). It walks the set bits of `gx_wsum` (two u32 words, 64 groups of 32 words), reads the per-group change mask `gx_wm[i]` (160 bytes), clears it, builds runs of changed words (`ctz` loops, one divide-free pass) and copies the changed words of `gx` into the ring with a word loop (`d[i] = g[i]`, 4 bytes per iteration, no `ldm`/`stm`), then writes 8 header words. Data: `gx` words (FCRAM, read; lines recently written by the setters, so mostly L1 hits), the ring (FCRAM, write; new lines, each write allocates a line unless the page is marked write-through/no-allocate), `gx_wm` and `gx_wsum` (hot, L1). No syscall, no divide, no double. The sampler shows the hottest PC in the copy loop. Candidates: (a) copy runs with `ldm`/`stm` of 4 to 8 words (the run is 1 to 32 words) instead of a word loop; (b) write the ring with a write-combining store path or `pld`/prefetch of the next ring lines so the store allocates in the background; (c) mark state words at setter time into a ready-made run list (the setter knows the word) so `state_event_i` has no ctz scan; (d) skip the event for setters that write a value already in `gx` (a compare in the setter against `gx`, already in L1, is cheaper than sending the word). Core 1: no (it is the producer; moving it adds a hop).
2. **`hitCheckVecFilter_impl`** (hitdrv.c; 9.2%, 2.0 ms; 11% on pik_00; the hottest game-code function). It walks the active collision list through `entry->nextActive` (linked list, pointer chase, one cache miss per entry: the entry is 0xD0+ bytes and the test reads `centerWorld`/`radius` at 0xC0 to 0xCC and `nextActive` further on, so two or three lines per entry), the callback through a function pointer, then the per-triangle loop reads `HitBox` (32 bytes, one half line, sequential) before the 84-byte `HitVector` (3 lines). The sphere reject is already squared (no sqrt) and the boxes cull most triangles; the leftover cost is the entry walk. Candidates: (a) keep a packed array of {centre, radius, flags, pointer} (24 bytes, struct of arrays) of the active entries, rebuilt when `hitReCalcMatrix` changes it, and run the sphere test over it with sequential loads and no pointer chase, calling into the entry only for the survivors; (b) `pld` the next entry; (c) hoist `reach` and the ray's `endPos` into registers (already local). Core 1: the packed array and the world-space boxes (`hitBoxSet`: min/max, `sqrtf` and one divide per triangle on every recalculation) could be rebuilt on core 1 the frame after a matrix changes if the game tolerates one frame of delay for moving collision; static map collision (most of it) could be built at load. The query itself must stay on core 0 (the game reads the result at once).
3. **`memcmp`** (libc, 6.4%, 1.4 ms; callers unknown by LR). By source the hot callers are the material and layout memos in gx_memo.c (`same_tev`, `same_chan`, `same_tex`: compares of `gx.tev` up to 16 stages, `gx.chan`, `gx.amb`, `gx.mat`, the fog block, `gx.tex_map`, `tex_mtx` ... a few hundred bytes per call), `apply_layout` (vtx_desc, 26 bytes), and `mac_apply` (48 bytes of matrix, 12 bytes of colour). newlib's `memcmp` is a byte loop unless both arguments are word aligned (not checked in the linked build). Candidates: replace with a word-wise `gx_mem_equal` (already used in gx_draw.c, `words_equal` in gx_state.c) on 4-byte aligned blocks, which is 4 to 8 times fewer instructions; give the snapshot structs 32-byte alignment so `ldm` works; for `same_*`, compare a version counter first and the contents only when the version moved. Core 1: no.
4. **`memcpy`** (libc, 4.2%, 0.95 ms; callers unknown). By source: snapshots in the memos (`snap_*`), `memcpy(d, iw, 48)`, and index copies into records. Same remedy as `memcmp`: fixed-size inline copies (`ldm`/`stm` of 12 words for the 48-byte matrix) instead of a libc call with its entry and tail branches. Core 1: no.
5. **`memcpy_as4`** (system.c; 3.2%, 0.7 ms; 6.2% on gor_01; all calls from `portAnimPoseMainBody`). The port's C version is a one-word loop (`ldr`/`str` plus a counter): about 3 instructions per word, no unrolling, no `ldm`. The count is the pose-node size (bone matrices, tens of words per call, FCRAM to FCRAM, mostly L2 hits after the first frame). Candidates: an `ldm`/`stm` loop of 8 words (the source and the destination are 4-byte aligned by contract), or remove the copy (let the consumer read the source). A cheap fix with a clear gain. Core 1: no (the copy feeds the next function at once).
6. **`gx_ret_apply`** (gx_ret.c, with `gxrd_apply` from gx_ret_delta.h; 3.2%, 0.7 ms). Replays a baked state delta: for each run, one header word, then per word a mask and a value (`n = (o & ~mask) | value`), a compare with the old word and, in the `_m` variant, an indirect call `mark(index)` for every word that changed. Data: the delta stream (an arena in FCRAM, read once per call, sequential, 8 bytes per word, so two words per cache line pair), and `gx` (5 060 bytes, random runs). Candidates: store the delta as run + packed values with the masks folded when a whole word is written (most are), skipping the read of the old word for those; replace the `mark` function pointer with an inline write of the bit into `gx_wm`/`gx_wsum` (no call, no register spill); prefetch the next run header. Core 1: no (needed before the next setter).
7. **`mapDisp` with `nmapObjOutside`, `PSMTX44MultVec`, `_mapDispMapObj`, `mapGetMapObj`** (mapdrv.c, gx_cull.h; 2.8% + 2.5% + 1.8% + ...). The per-object loop: `PSMTXConcat` of the camera and the model matrix (3x4 by 3x4, 36 madds), the bounding-box cull (`gx_cull_box_outside` projects all 8 corners with a 3x4 transform, a `fabsf` sum, six compares: about 150 flops per object, floats not doubles), then `mapGetMapObj` which `strcmp`s names (a string compare per lookup). Data: `MapObj` array (FCRAM), flag word first (a pointer-chased entry), the camera matrices (hot). Candidates: test the 8 corners by the 6 planes in object space (transform the six planes once per frame into object space: 6 dot products against the box centre and extent, 4 mults each, instead of 8 corner transforms); cache the `strcmp` result in the object (pointer to the resolved entry) or compare an interned id; early-out by distance. VFPv2 on the ARM11 takes 1 flop per cycle only in scalar mode, so cutting flops by 4 here matters. Core 1: the plane transform and a per-object visible flag could be computed on core 1 for the frame before (camera movement is small), but a stale flag changes what is drawn, so it needs the exact test after as a fallback; not a clean fit.
8. **`gx_imm_spans`** (gx_pipe.c; 2.8%, 0.6 ms; 3.6% on pik_00). For an immediate draw with indexed vertex attributes it scans the index slots to find the min and max index per array (a loop of 16-bit loads at a stride), then sizes the span to copy to the ring (`bytes = (hi - lo) * stride`). Data: the pipe slots written by the game just before (L1 hits, 4 bytes per slot), no FCRAM miss; the loop is a dependent compare chain (`lo`, `hi` with conditional moves). Candidates: do the min/max while the game's pipe slot is written (one extra compare per slot in the writer, no second pass), or unroll by 4 with two independent min/max accumulators. Core 1: no.
9. **`apply_layout`** (gx_memo.c; 2.1%, 0.5 ms). On every material/layout memo hit it checks `vtx_desc` (26 bytes via `memcmp`) and loops over 3 to 6 attributes comparing `GxAttrFmt` and the array base and stride, writing only when changed. Data: `gx.vtx_desc`, `gx.vat[0]` (up to 26 attributes x 3 bytes), `gx.array_base[]`/`array_stride[]` (L1 hits after the first call). Candidates: keep a per-call-site key (the pointer set `key[]` plus count) and skip the whole function when it equals the last key and nothing wrote the layout since (a version compare, one load); the `memcmp` becomes a 7-word compare. Core 1: no.
10. **`load_pos_mtx_fast` and `GXLoadPosMtxImm`** (gx_state.c; 1.8% + 1.1%). Copies a 3x4 float matrix into `gx.pos_mtx[i]` after a 12-word compare (`words_equal` as an `ld32` xor loop) and marks the words. Data: `gx.pos_mtx` (up to 10 matrices x 48 bytes = 480 bytes inside `gx`), a division `id / 3` per call (a compile-time multiply by 0xAAAB, not a real divide). Candidates: `ldm` 12 words to 12 registers is not available (r0-r12 only, 13 regs), so compare in two halves of 6 words with `ldm`; skip the compare when the caller just built the matrix (the caller knows it changed); fold the mark into the compare. Core 1: no.

## 6. Hardware-fit notes: top 10 gxback functions

Core 2 note: the decode thread's working set is `gx_split_w` (5 060 bytes), `s_vsh_const` (464 bytes), the kept uniform rows (`VUnif`, 3 100 bytes: `unif` and `val`, 96 rows x 16 bytes each, plus bit sets), `s_plans` (6 336 bytes of immediate plans), `s_vg` (3 100 bytes), the ring and the command lists; the code is 30 KB for the hot path after c2size, twice the 16 KB L1 I (the `.text@0x381000` data samples are `dec_main`'s literal pool and jump table, read through the data side).

1. **`dec_main`** (gx_split.c; 16.0% of busy, 3.1 ms by the share; gor_01 19%, pik_00 8%). The event loop. Per event it calls `dec_next` (a switch on the event header: a computed branch, an indirect jump table in .text), `load_sc` of the write index (a barrier), and the release store of the read index every `s_pub` events. The spin: `while ((w = load_sc(&s_wr_pub)) == s_rd && ++k < s_spin)` with `s_spin` = 4096, each iteration one SEQ_CST load (load plus `mcr p15` barrier on ARMv6), one load of `s_spin` (.data) and a compare. The data mode confirms the poll (17 and 9 samples on `s_pub`/`s_spin`). The write index line is stored by core 0 at each event commit: each store invalidates the line in core 2's L1, so the poll misses to L2/SCU on every change (the round trip is the latency of every event). Candidates: (a) poll with a plain (non-barrier) volatile load and one barrier after the loop exits (the barrier per poll costs several tens of cycles on ARM11 (an estimate, not measured)); (b) cut `s_spin` or make it adaptive: it was set for the case that the game thread writes "soon", but 4096 barrier polls are about 100 to 150 us; (c) check that `s_wr_pub` and `s_rd_pub` are on separate 32-byte lines (not verified here; false sharing between the producer and the consumer index would double the traffic); (d) have the game thread signal only when the thread sleeps (`s_sleeping` already exists). Core 1: no, but `wfe`-style waiting via `svcSleepThread` on core 2 would give core 2's time to the render thread at once.
2. **`memcpy`** (libc, 8.9%, 1.7 ms). By source: `dec_state` copies the state words from the ring into `gx_split_w` (a word loop, not libc), `rec_put` copies the 464-byte uniform block into the record (`*d = *c`) and again into the last-block cache (`s_last_vconst = *c`, two copies of 464 bytes), `vsh_part_tex` copies two 16-byte matrix rows per texgen unit, and the record writers copy index spans. Each 464-byte copy is 15 lines of read and write; the destination lines are new (stream or record memory): write allocate, so about 30 line fills at L2/FCRAM latency per copy. Candidates: when the id equals the last id, return before any copy (see item 6); write the record copy with `stm` of 8 words and skip the second copy by keeping a pointer to the record instead of a copy; compare-then-copy by part (already done for `nmapfast`). Core 1: the uniform block build and the copy into the record could be prepared on core 1 (see item 3).
3. **`vsh_state_dirty`** (gx_draw.c; 6.6%, 1.3 ms; 6.1% and 4.8%). On a clip, texrow, texgen or colour change it rebuilds the shader constants in `s_vw` (a 464-byte block): `vsh_part_tex` does `memset(c->tex, 0, ...)`, `memset(c->tgsrc, ...)` and a per-texgen-unit `memcpy` of three matrix rows (`matrix_rows(tg->mtx)`), `vsh_part_color`, `vsh_part_clip` (the 4x4 clip rows from the projection and the position matrix: a matrix multiply, 64 madds), then `vsh_const_sync` compares each part against `s_vsh_const` (`gx_mem_equal`) and copies it. The sampler's hot PC sits in the texgen/`tgsrc` code of `vsh_part_tex`. Data: `GXW.texgen[]` and `GXW.tex_mtx[]` (`gx_split_w`, L1 mostly), `s_vw` and `s_vsh_const` (464 bytes each, 15 lines; the data mode shows `s_vsh_const` among the top structures in both maps), no syscall, no divide. Candidates: build only what changed (the dirty bits are already split into parts C, T, P; split part T further per texgen unit, and skip the `memset` when the previous block was already zero for those rows); the clip part is a pure function of (projection version, position matrix id): cache by the pair; make `s_vw` and `s_vsh_const` 32-byte aligned and compare as 8-word `ldm` blocks. Core 1: yes, as a pre-stage: the block is a pure function of GX state words, and the game thread could publish (projection, matrix) ids so a core 1 worker prepares the 464-byte block keyed by id before core 2 gets to the event. Needs a hand-off by id and a miss path on core 2, so it is a design item, not a patch.
4. **`gx_imm_convert_plan`** (gx_pipe.c; 5.8%, 1.1 ms; 6.6% on pik_00). Converts the immediate primitives' pipe slots into PICA vertex layout: first a fill loop (`nf` template words copied into every vertex, `__builtin_memcpy` of 4 bytes in a double loop, `for v for i`), then per step a loop over vertices converting each component (`slot_comp`: a switch on type with `u8`/`s8`/`u16`/`s16` to float multiplies, `f32` copied as bits); indexed steps read `base + idx * stride` (a dependent load: index from the slot, then the attribute from the array in FCRAM; 1402 vertices per frame in gor_01, 369 primitives). Candidates: swap the fill loop to write whole template vertices (a 16-word `stm` per vertex when `nf` is large) and have the steps overwrite their words; specialise the commonest plans (position f32 x3 indexed, colour u8 x4, tex f32 x2) as straight-line code instead of a switch per component; `pld` the indexed arrays by first index (lo..hi is already known from `gx_imm_spans`). Core 1: yes, a good fit: the conversion reads game memory (arrays, immutable during the frame) and writes the ring's vertex region; split the primitive list in halves and let core 1 do half, with a counter the decode thread waits on at the draw. Cost: one atomic and a wait, only worth it for primitives above a size.
5. **`vunif_u` and `vsh_const_rows_m`** (gpu.c; 4.7% + 1.9%, 1.1 ms together). `vunif_u` is the per-row uniform write: four `pica_f24_val` conversions (bit manipulation of the exponent and mantissa, 6 to 8 instructions each, no divide), a compare of the four words against the kept row (`u->unif[id]`, 16 bytes, one line half), a store to both the kept row and the direct `val` row, and a pending bit. `vsh_const_rows_m` calls it for up to 9 texrows, 3 tgsrc, 2 colour and 10 post rows per changed part, and for the light block (up to 5 rows per light x 8 lights). Data: `VUnif` rows are 96 x 16 bytes in two parallel arrays (`unif`, the kept row, and `val`, the {w,z,y,x} row for the GPU), plus the pend/valid bit sets: each changed row touches two different lines. Candidates: merge `unif` and `val` into one array of 32-byte entries so each row is one line (the compare and the store hit one line); convert to f24 once per block part (and cache that) instead of per row at every apply; pack the `pend` bits so the flush walks bits (already). Core 1: yes with item 3: the conversion f32 to f24 of a block is pure and could be done there so core 2 only compares and stores words.
6. **`plat_gpu_vsh_const`** (gpu.c; 4.7%, 0.9 ms). Called once per changed shader-constant block. Before it looks at the block id it scans `c->clip` (16 words) and `c->tex` through `flags` (about 100 words) with `vsh_words_bad` (an exponent test per word, `s_finite_on`), even when `id` equals `s_last_vconst_id` and the call then returns at once. Data: 464 bytes read (15 lines) per call, hot only if the block was just built. This is a clear waste: move the id check ahead of the scan, so a repeated id costs one compare and a load. (The comment in the function says the scan was added for the `gpufinite` A/B; the switch is default on.) With a changed id the scan is needed once. Candidate: check `id != 0 && id == s_last_vconst_id` first; fold the scan into the f24 conversion that `vunif_u` does anyway (a NaN or huge exponent is visible in `pica_f24_val`). Core 1: the scan could run where the block is built (item 3).
7. **`group_for`** (gx_vsh.c; 3.5%, 0.7 ms; samples in the segment allocator `seg_alloc` that it inlines). Finds room for a stream range: a loop over `s_nseg` segments (up to `MAX_SEGS`), per segment a loop over its free runs, then a bump allocation; when no segment fits it calls `plat_gpu_stream_alloc`, `memset`s a `Seg` and updates budgets. Data: `s_seg[]` records and run arrays (small, L1), `memmove` of run entries when a run empties. Candidates: keep a "current segment" hint per stride and try its bump first (the common case is probably a bump on the last segment; today the loop starts at segment 0 and walks every earlier run list); keep the free runs in a per-segment sorted vector with a first-fit hint. Core 1: yes, the segment trim/free side (`seg_trim_l`, frees held 3 frames) can run on core 1; the allocation itself must stay in decode order.
8. **`gx_tex_frame_end` / `handle_for_impl`** (gx_tex.c; 3.5% + 2.3%; the sampler's symbol for the first is unreliable here, since the sampled PCs fall in the texture lookup `handle_for_impl` and its inlined hash and trust code). `handle_for_impl` looks up the texture object in `s_cache` (a hash table), with a 256-entry direct-mapped front cache (`FAST_SIZE`, texfast) keyed by image pointer, size, format and TLUT; a hit is validated by the copy-registry generation and a trust epoch, otherwise it hashes the image (`hash_bytes` over the image bytes: a full pass over the texture in FCRAM, the one real memory-bound loop here). Data: cache entries (40 to 60 bytes, hash probe = one miss), `GxTexObj` (game memory). Candidates: make the front cache the only path on a hit and make its entries one 32-byte line; take `hash_bytes` off the decode thread (it is already prefetched by the pre-upload workers `PreTex`; check which core they run on and move them to core 1); skip the per-frame trust revalidation when the memory-stable generation has not changed. Core 1: yes, hashing and the pre-upload decode.
9. **`dec_state`** (gx_split.c; 3.5%, 0.7 ms). Applies a state event: for each run in the event, `w[at + k] = src[k]` from the ring into `gx_split_w`, with a header decode per run and the dirty marking for the decode side (`gx_dirty`, `gx_wm`). Data: ring words (written by core 0 a short time before, so they are in the SCU/L2, not in core 2's L1: a miss per ring line at L2 cost, 27 cycles, with no prefetch), `gx_split_w` (5 060 bytes). Candidates: `pld` the ring ahead of the read pointer by two lines (the decode thread reads the ring strictly sequentially, so the hardware has no stride prefetcher on ARM11 but `pld` works); copy with `ldm`/`stm`. Core 1: no.
10. **`plat_gpu_chunk_draw` with `plat_gpu_stream_uncommit/commit`, `oh_draw`, `gx_draw_vsh`, `gx_draw_batch_begin`** (gpu.c, gx_draw.c; 2.3% + 1.9% + 1.2% + 1.6% + 1.6%). The draw record path: write the PICA draw commands (register writes into the linear command list, one store per register, pipelined, no read-back), take and release the stream lock (`LightLock_Lock`/`Unlock` per commit: a syscall-free fast path when uncontended, but an `ldrex`/`strex` pair and a barrier each), and `svcFlushProcessDataCache`/`GSPGPU_FlushDataCache` through `rec_clean` on the render side. Data: command list memory (linear FCRAM, written sequentially: write allocate, flushed to memory before the GPU reads: 32-byte lines, one flush per record). Candidates: take the stream lock once per batch instead of per commit (the lock is uncontended on the draw path; `plat_gpu_stream_commit` and `uncommit` each lock and barrier); write command words with `stm` (4 to 8 words per instruction); batch the cache flush to one range per record. Core 1: the flush of finished records (`rec_clean`-style work) could be given to core 1 so the render thread only submits.

## 7. What to do first (ranked by estimated gain per effort)

1. `plat_gpu_vsh_const`: the id check ahead of the scan (section 6, item 6). Small edit, about 0.5 to 0.9 ms of core 2 if the repeat rate is high (repeats are most calls: `gx_draw_vsh` sends the block for each draw, and the id changes only when the block does).
2. `dec_main` spin poll: non-barrier poll, then one barrier (item 1). The cost is an estimate of 1 to 3.5 ms of the 19.2 ms by the sampler's share, and it is the only item that also frees core 2 time for the render thread and for the second half of the decode work.
3. `memcmp`/`memcpy`/`memcpy_as4` on the game thread (items 3, 4, 5): word-wise inline versions. About 2 to 3 ms of 22.3 in the shares, a part of it reachable; low risk.
4. `hitCheckVecFilter_impl`: packed sphere array for the entry walk (item 2), 1 to 2 ms on maps with many collision entries (pik_00, gor_01).
5. `vsh_state_dirty` with `vunif_u`: per-unit partial rebuild and one-line uniform rows (core 2, 2 ms together), and the pre-stage on core 1 as the larger step.
6. `gx_imm_convert_plan` split to core 1 for large primitives (about 1 ms of core 2).

Not covered by this sampling: cache-miss attribution (needs `gameprof`), the render thread's code, the audio thread, and the GPU. Raw sampler output: kept outside the repository (scratchpad); to reproduce, run the two commands in section 1 with the switches shown.
