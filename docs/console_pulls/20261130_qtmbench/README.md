# qtmbench on the New 3DS, pulled 2026-11-30

`results.txt` is the last complete results file on the console (qtmbench build 2026-11-25 23:57:40, Luma 13.5.0, kernel 2.58-0).
It has the cpu_bw, cpu_lat, cpu_rand, cpu_xcopy and perf sections; the contention and GPU sections are empty.
The run in progress at the pull (log.txt) ended at cpu_bw/memcpy/qtm/c1; a game CIA install through the
qtmbench updater (relaunch) a few minutes later likely ended it.

## Main numbers

| Item | Core 0 | Core 1 (80 % limit) | Core 2 |
|---|---|---|---|
| L1-D size seen | 16 KB | 16 KB | 32 KB |
| L2 seen (heap) | 1 MB, 2 MB slower | same | same |
| Load latency L1 / L2 / DRAM 8 MB (ns) | 5 / 34 / 197 | 5 / 42 / 250 | 5 / 34 / 211 |
| Load latency 2 MB: heap / QTM (ns) | 59 / 36 | 73 / 47 | 76 / 36 |
| Read LDM, 8 MB heap (MB/s) | 516 | 411 | 521 |
| Write STM 1 MB: heap / QTM (MB/s) | 797 / 1173 | 698 / 956 | 813 / 1163 |
| memset 1 MB: heap / QTM (MB/s) | 820 / 1207 | 682 / 992 | 818 / 1228 |
| memcpy (newlib) 1 MB (MB/s) | 449 | 385 | 460 |
| copy LDM/STM 1 MB (MB/s) | 602 | 457 | 573 |
| Random write 8 MB (ns) | 307 | 379 | 315 |
| svcGetSystemTick | 0.272 us | | |

## What this means for the port

- QTM: writes are ~1.45x faster than heap/linear; reads are equal up to 1 MB and ~25 % faster at 2 MB (no L2 eviction cost).
  CPU-written GPU data (command lists, vertex streams, uniform rows) belongs in QTM.
- newlib memcpy is ~25 % slower than an LDM/STM copy at every size: use an LDM/STM copy for bulk copies.
- Core 1 is 15-25 % slower in every test (the 80 % time limit).
- Core 2 shows a 32 KB L1-D hit range versus 16 KB on cores 0 and 1 (to be explained; possibly fewer other threads evicting lines).
- Beyond 2 MB (the L2) every core falls to ~500 MB/s reads and ~200 ns per random load.
