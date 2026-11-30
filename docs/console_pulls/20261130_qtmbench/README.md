# qtmbench on the New 3DS, 2026-11-30

Full run (`QTMBENCH DONE`, 62 s, 1138 records), qtmbench build 2026-11-25 23:57:40, Luma 13.5.0, kernel 2.58-0.
`results.txt` has every table; `log.txt` every record; `results.json` stays in `build/qtmbench/20261130-160018/`.

## CPU memory

| Item | Core 0 | Core 1 (80 % limit) | Core 2 |
|---|---|---|---|
| Load latency L1 / L2 / DRAM 8 MB (ns) | 5 / 34 / 197 | 5 / 42 / 250 | 5 / 34 / 211 |
| Load latency 2 MB: heap / QTM (ns) | 59 / 36 | 73 / 47 | 76 / 36 |
| Write STM 1 MB: heap / QTM (MB/s) | 797 / 1173 | 698 / 956 | 813 / 1163 |
| memcpy (newlib) / LDM-STM copy 1 MB (MB/s) | 449 / 602 | 385 / 457 | 460 / 573 |

Two cores reading at once (`conc`): heap+heap 541+541 MB/s on one buffer but 403+404 on two buffers; QTM+QTM 824+824.

## GPU memory (one pass, us; lower is better)

| Test | linear (FCRAM) | QTM | VRAM |
|---|---|---|---|
| texture read (`tex_rep`) | 6545 | 4163 | 4151 |
| render target (`rendertarget_rep`) | 16680 | 7206 | 4144 |
| TextureCopy dst / DisplayTransfer dst | 2911 / 872 | 1994 / 585 | 1106 / 310 |
| vertex / index read | 19140 / 25480 | 19110 / 25480 | 19110 / 25490 |
| command list | 521 | 522 | 519 |

## Contention (slowdown of the victim)

| Victim | GPU tex in linear | GPU vtx in linear | DMA linear>linear | core 2 heap | GPU tex/vtx in QTM or VRAM | core 2 QTM | NDSP |
|---|---|---|---|---|---|---|---|
| core 0 heap read 4 MB | 1.34x | 1.64x | 1.51x | 1.38x | 1.01x | 1.08x | 1.01x |
| core 0 heap latency 4 MB | 1.50x | 1.87x | 1.63x | 1.89x | 1.01x | 1.22x | 1.02x |
| core 0 QTM read 2 MB | 1.01x | 1.01x | 1.01x | 1.11x | 1.02-1.05x | 1.00x | 1.01x |
| GPU texture in linear | | | | 1.60x (cores 0+2 heap) | | 1.01x (cores 0+2 QTM) | 1.00x |

## Cache maintenance (core 0, us)

| 2 MB | GSPGPU_FlushDataCache | svcFlushProcessDataCache | svcStoreProcessDataCache | svcInvalidateProcessDataCache |
|---|---|---|---|---|
| heap/linear, clean | 1715 | 1290-1358 | 23-25 | 1287-1294 |
| QTM, dirty | 2115 | 1026 | 24 | - |

## Findings for the port

1. **GPU data in linear (FCRAM) slows the CPU 1.3-1.9x** while the GPU reads it; GPU data in QTM or VRAM costs the CPU nothing. Textures, vertex streams, index buffers and render targets read every frame belong in VRAM or QTM, not in linear.
2. **Textures and render targets are ~1.6x / 2.3-4x slower for the GPU in linear** than in VRAM. VRAM (6 MB) is the first choice, QTM second.
3. **Vertex/index fetch time is the same in all memories** (fetch-bound, not bus-bound): placement for vertex data is about CPU contention (finding 1), not GPU speed.
4. **Cache: use svcStoreProcessDataCache (clean) before the GPU reads**, never a flush: 24 us vs 1.0-2.1 ms for 2 MB. GSPGPU_FlushDataCache is the slowest.
5. **CPU heap traffic on core 2 slows core 0 1.4-1.9x**; QTM traffic on core 2 1.1-1.2x. Data streamed by the core-2 jobs/render thread is better in QTM.
6. **newlib memcpy is ~25 % slower than an LDM/STM copy**; core 1 is 15-25 % slower in every test.
7. **Memory fill into linear or QTM gives wrong pixels** (`fill_dst` MISMATCH, 262,144 bad pixels); into VRAM it is correct. Use the PSC fill only on VRAM targets.
8. **Coherency check `gpu_wr_inval_cpu_rd`: 100 % stale** in linear and QTM: after a GPU write and an invalidate, the CPU still read old data. Either the test or the invalidate sequence is wrong; any CPU readback of GPU output (GXPeekARGB, copies the game reads) must be checked against this.
9. Only 2 MB of QTM is mapped for the app (0x1E800000); the next 6 MB (0x1EA00000) is free/unmapped.
