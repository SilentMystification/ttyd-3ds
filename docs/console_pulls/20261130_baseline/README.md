# First console frame times, 2026-11-30 (New 3DS, build #745 `457015be`, release CIA)

Tool: `tools/port3ds/hw_baseline.py --scenes gor_01,pik_00,battle --configs D,C3,K` (3 windows per cell). The run was stopped after pik_00 C3.

| Scene | Config | Frame ms | Core-0 busy ms | Render ms | Frame min-max |
|---|---|---|---|---|---|
| gor_01 | D | 17.3 | 9.2 | 5.1 | 16.7-17.8 |
| gor_01 | C3 | HANG (GPU, frame 856) | - | - | - |
| gor_01 | K | 17.5 | 11.7 | 2.6 | 16.7-18.4 |
| pik_00 | D | 17.2 | 9.0 | 3.8 | 16.7-18.1 |
| pik_00 | C3 | HANG (GPU, frame 835) | - | - | - |
| pik_00 K, battle D/C3/K | not run | | | | |

- D = defaults; C3 = D + `gxthread=2 gxpipeline=1`; K = D + `gxone=1 gxchunk=1`.
- **The console is far faster than Azahar.** Azahar C3 gor_01 core 0 was 22.6 ms; the console's D core 0 is 9.2 ms. The frame is at the 60 fps vsync line (16.7 ms) with misses up to 18.4 ms: the remaining gap is frame pacing / missed vblanks, not CPU time.
- **C3 hangs the GPU on the console** in both scenes (watchdog "no frame for 10 s", render phase 1, busy 1, last call frame_end). Keep `gxthread=2` off by default (owner-questions 15 is answered by this: do not flip).
- Azahar's ms are not a console proxy: Azahar's timing overstates CPU cost ~2.4x here. Future perf decisions need console numbers.
