# core3test: ARM11 core 3 and MPCore watchdog tests

Test plan S7.0 to S7.3 of `ARM9_WATCHDOG_DESIGN.md` (section 7) and the MPCore watchdog test of section 3, as a standalone CIA. It is not the game and holds no game assets.

- Source: `libs/ctr-devkit/core3test/` (`main.c`, `core3test.rsf`, `tests.txt`).
- Title ID `000400000FD88D00`, product code `CTR-N-CDKC`.
- Build: `tools/port3ds/build.sh libs/ctr-devkit/core3test`. Output: `build/3ds/core3test/core3test.cia` and `core3test.3dsx`.

## WARNING: MP.W

`MP.W` arms the MPCore watchdog in watchdog mode and never services it. **It may hard-reset the console** (or stop one core). It is never in the default list. It runs only when `tests.txt` has the exact, case-sensitive line `MP.W=YES` (the id `MP.W` alone does nothing). Any line that contains `#` is ignored, so `# MP.W=YES` and `MP.W=YES # x` do not run it. Add the line only when you want that result. The log line `MP.W armed` is written (and fsynced) before the arming write.

## Install

Use one of:

- FBI: copy `core3test.cia` to the SD card and install it from FBI (`tools/port3ds/fbi_install.py` pushes a CIA to FBI over the network).
- devupdate tooling of the repo (`libs/ctr-devkit/devupdate/devupdate.py`) needs a running devupdate server; core3test has none, so use FBI.

The CIA needs Luma3DS (for S7.3 and MP.W) and a New 3DS (cores 2 and 3). Run it from the HOME menu. It ends in HOME by itself after about 8 s.

## Choose the tests

Create `sdmc:/3ds/core3test/tests.txt` with test ids separated by spaces, commas or lines. If the file is missing, the app writes the default:

```
S7.0 S7.1 S7.2 S7.3
```

The app runs the listed tests in this fixed order of risk: S7.0, S7.1, S7.2, S7.3, MP.W. Unknown ids are logged and ignored.

## Log

`sdmc:/3ds/core3test/log.txt`. Every line is written with `fflush` and `fsync`, so a crash or reset leaves everything up to the last line. The file is appended (each run starts with `==== core3test <build> ====`). The bottom screen shows the same lines, cut to 39 characters.

## Tests

| Id | What | Expected / what to read |
|---|---|---|
| S7.0 | Read only. Model, Luma version, kernel, `APT_GetAppCpuTimeLimit`, own process ideal processor and affinity, own thread list, then `svcGetProcessList`, and for each process `svcOpenProcess`, `svcGetThreadList`, and per thread `svcOpenThread`, `svcGetThreadIdealProcessor`, `svcGetThreadAffinityMask`, priority. Last 4 lines: threads and pids per core. | An application process may be refused by `OpenProcess` (error code logged per pid). `core3:` line lists the pids with a thread whose ideal processor is 3 (design doc expects `qtm`, `spi`). Needs the SVC list entries in `core3test.rsf` (the CIA installs if the loader accepts them). |
| S7.1 | `svcCreateThread` with processor 3. | `rc D9001BEA`. If it succeeds, the line `S7.1 SUCCEEDED` follows, then 2 s of a counting loop with `iterations`, entry core and the cores seen. |
| S7.2 | Thread on core 2, then `svcSetThreadAffinityMask` (two mask encodings: bitmask `0x08`, byte array `0,0,0,1`) and `svcSetThreadIdealProcessor(3)`. Logs each result, ideal and affinity before and after, and the cores the thread ran on after 300 ms. | `MOVE TO CORE 3 WORKS` only if the mask of cores seen contains core 3. A stubbed SVC returns success with no move: the read-back and "cores seen" show it. |
| S7.3 | Read only, needs Luma and `svcBackdoor`. For cores 0, 1, 2 (thread there) and 3 (only if S7.2's move works), dumps in kernel mode: MPIDR, private timer 0x600 to 0x60C, watchdog 0x620 to 0x630 (load, counter, control, interrupt status, reset status). Kernel VA `0x97E00000` (Luma `MPCORE_REGS_BASE`). No writes. | The `reset status` word of the last boot; whether cores 2/3 left the watchdog disabled. A bad read in kernel mode would be a Luma exception dump and reboot; the log then ends at the line before. Core 1's block is the kernel timer: do not read it as free. |
| MP.W | Destructive. Moves a thread to core 3 (else uses core 2), logs `MP.W armed`, writes load `0x00F00000` and control `0xFF09` (enable, watchdog mode, prescaler 255), then logs the counter, control, status every 2 s for 90 s, without servicing. If still alive, disarms with the disable sequence (`0x12345678`, `0x87654321`) and logs the registers. | (a) console reboots after about 10 to 30 s: the output is wired to a reset. The next run's log ends at the last `MP.W t+` line. (b) one core stops or the system freezes: wired to the core only. (c) no reset in 90 s: not wired; the status register shows it. |

## Expected result lines (examples)

```
S7.1 svcCreateThread(processor 3): rc D9001BEA (expected D9001BEA)
S7.2 svcCreateThread(processor 2): rc 00000000
S7.2 result: no move to core 3
S7.3 c2: backdoor rc 00000000, ran on core 2
S7.3 c2 watchdog load 00000000 count 00000000 ctrl 00000000 istat 00000000 rstat 00000000
```

The thread code runs as raw SVC threads (no libc inside) so it does not need libctru thread setup.

## Notes

- The SVC mask in `core3test.rsf` adds `GetProcessAffinityMask` (4), `GetThreadAffinityMask` (13), `SetThreadAffinityMask` (14), `SetThreadIdealProcessor` (16), `OpenProcess` (51), `OpenThread` (52), `GetProcessList` (101), `GetThreadList` (102) to the qtmbench set (which has `Backdoor` 123). makerom takes the number, not the key name.
- Build result of this commit: compile and CIA packaging ok. Not run on a console.
