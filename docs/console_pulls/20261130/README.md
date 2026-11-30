# Console pull 2026-11-30 (New 3DS, FTP read-only)

Pulled from `sdmc:/3ds/ttyd/` over FTP (port 5000). Nothing was pushed to the console.
The GPU hang command dump `gpuhang/hang_f887_r888.bin` (373,720 bytes) stays local in
`build/console_pull/20261130_1551/` (it holds game vertex/index data).

## What the console holds

- Installed build: #560 `4f6e13f1` (2026-11-26, "CPU-drawn crash screen, GPU hang dump").
  None of the later work (new defaults, core split, D2, native GX steps 0-4, debug mode) is on it.
- **No frame-time capture.** No `bench`, `bgreport` or HUD stats file exists. The logs carry
  only audio fill (2.6-8.6 % busy) and memory lines. The perf numbers in the plans are still Azahar-only.
- `options.txt`: quality=1, texfilter=1, stereo3d=0.

## probe.txt (hardware probe)

| Item | Value |
|---|---|
| Model | New 3DS, speedup requested |
| APPLICATION region | 126,976 KiB, all used; linear free 31,193 KiB |
| svcGetSystemTick | 0.297 us per call (~240 cycles) |
| memcpy heap->heap / heap->linear | 446.8 / 465.4 MB/s |
| 10 M LCG steps, core 0 / 1 / 2 | 112.1 / 141.5 / 112.0 ms |
| QTM in the probe | not mapped (the game maps it at 0x1E800000 itself) |

Core 1 at its 80 % limit runs 1.26x slower than cores 0 and 2. 10 M LCG steps in 112 ms
is ~9 cycles per step at 804 MHz: the clock is at full speed.

## latest.log (build #560, no switches)

- Boot, QTM placement (1,638,400 of 2,097,152 bytes), maps aaa_00 -> gor_10 -> aaa_00 -> muj_20 -> sys_01 -> gor_10.
- VRAM short for 1024x512 copy targets (filled through the scratch target; known, efb608 addresses it).
- `TEV: 8 GX stages -> 6 PICA stages approximated` in gor_10.
- End: sleep (lid closed), then watchdog "no frame for 60 s" at frame 6089. Render state idle
  (busy 0, rec 5570 / done 5569). This is a sleep that the watchdog counted, not a GPU hang;
  `svcGetThreadContext` failed for every thread (f8c007f4) and the crash handler timed out.

## previous.log (build #560, `gpuprobe probefresh probeselftest`)

Ran to dmo_00, opened the menu, HOME, system close. No probe result lines in the log.

## gpuhang/hang_f887_r888.txt

The gor_01 GPU hang at frame 887: 93,430 command words, render phase 1, busy 1, done 887,
waiting for 888. Same hang as the open bisect item (gpudrawcut).

## crash.txt (history)

Older builds: ARQInit "no DMA thread" (#154), watchdog 10 s (#156), "GX: no texture memory for a
608x480 texture" in dmo_00 (#461, #467, linear free 4,064 KiB), watchdog 10 s and 60 s.

## Follow-ups

1. Install a current build and capture frame times (`bench` / HUD stats) on the console: needs the owner's go.
2. Watchdog: suspend its count while the app sleeps (lid closed), so a sleep is not reported as a crash.
3. Crash handler: `svcGetThreadContext` fails for every thread; read context another way or skip it, so the handler finishes in time.
