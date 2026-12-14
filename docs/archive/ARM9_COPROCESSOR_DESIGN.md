# ARM9 debug coprocessor under Horizon: final design

Status 2026-12-04. Owner direction: a chainloaded FIRM (our Luma fork payload, `third_party/luma-watchdog`, START
payload `x_ctrdk.firm`) boots the normal Horizon NATIVE_FIRM, and our own ARM9 code stays alive beside Process9.
Most or all debug work moves from the ARM11 cores to the ARM9. The ARM9 internal RAM holds the debug data.
Not in scope: a bare-metal platform without Horizon.

Facts come from docs/archive/ARM9_DEBUGGER_REVIEW.md (V = verified with a source, T = to test on the console).

## 1. What the ARM9 can and cannot touch under NATIVE_FIRM

| Resource | ARM9 under Kernel9 MPU | Use for us |
|---|---|---|
| FCRAM 0x20000000-0x2FFFFFFF | read/write, no execute (V) | the ONLY shared channel with the game |
| ARM9 internal RAM 0x08000000 (1.5 MB on N3DS) | yes; free part unknown (T) | private history buffer, survives an ARM11 hang |
| ITCM 32 KB | yes (our stub at 0x01FF8xxx) (V) | hook code |
| DTCM | disabled by Kernel9 (V) | none |
| VRAM, AXI WRAM, DSP WRAM | not mapped by Kernel9 (V) | none |
| GPU/PICA registers, ARM11 MPCore registers, N3DS 0x1F000000 | no path (V) | none: the ARM9 cannot snapshot GPU or ARM11 CPU state |
| PXI FIFO | shared with Process9 and the pxi module; unknown ids panic Process9 (V) | none (a per-firmware Process9 patch: rejected) |
| SDMMC | owned by Process9 (V) | none while Horizon runs |
| Wi-Fi | ARM11 nwm (V) | none: network output stays on the ARM11 |
| MCU (I2C) | reachable, shared with Horizon | reboot only (reg 0x20); writes rate-limited |

Consequences:
1. Everything between the game and the ARM9 goes through FCRAM. The game must clean its data cache for the written
   range (ARM11 L1 + N3DS L2 write back); the ARM9 invalidates its own D-cache lines before it reads (T: Kernel9 FCRAM
   cacheability).
2. The ARM9 cannot write files and cannot use the network. Output paths: (a) the ARM11 copies ARM9 output out of an
   FCRAM out-ring and sends it (one low-priority thread on core 1, no formatting work); (b) after a hard hang, the
   Luma crash-dump area at FCRAM 0x25000000 (section 5).
3. The ARM9 sees memory, not CPU state. A hang record is the game's own data (heartbeats, flight recorder, last
   frame stage, GPU command-list pointers the game wrote), not ARM11 registers.

## 2. Where the ARM9 code runs

- Today: an absolute-jump hook at the Kernel9 IRQ handler entry into an ITCM stub (wdprobe). Dry-run build on the SD.
- Target: two entry points in the fork.
  - Tick (IRQ hook, every Kernel9 timer IRQ): bounded to a few microseconds. Heartbeat check, ring head check.
  - Idle (hook of the Kernel9 idle loop before its WFI, T: locate by pattern): the bulk work (ring drain, statistics,
    heap audit). It runs only when Process9 has nothing to do, so it never delays the game's SD reads, which go
    through Process9.
- The code lives in ARM9 internal RAM (size from the A0 measurement), the hook stubs in ITCM.

## 3. The channel: one FCRAM control block

The game (ctr-devkit client, MIT, game-agnostic) allocates one block in linear memory at start (linearAlloc, physical
address from osConvertVirtToPhys):

```
offset  field
0x00    magic[4]          128-bit random constant + its bitwise NOT (no false match)
0x20    version, size, own physical address (the ARM9 checks it = where it found the block)
0x40    heartbeat[4]      per-core counters (core 0 main loop, render, decode, audio)
0x60    stage[4]          last frame stage id per core
0x80    flags             debug on, arm9 actions allowed (dry / log / reset)
0xC0    arm9 status       ARM9 alive counter, version, history fill, last action, cycle budget used
0x100   in-ring header    physical address, size, head (game writes), tail (ARM9 writes)
0x140   out-ring header   same, ARM9 to game
```

- Discovery: the ARM9 scans the application FCRAM region at 4 KB steps for the magic once after each game start
  (about 30 000 reads: a few milliseconds of idle time). No PXI, no MCU register, no fixed address.
- Clear on exit: the exit controller (E8) zeroes the magic so the ARM9 stops watching before the process ends. A
  block with a stale heartbeat and no magic is never acted on.
- Debug mode off ([[debug-mode-master]]): the game allocates no block; the ARM9 finds nothing and does nothing.

## 4. Debug work that moves to the ARM9

| Today on ARM11 | After | ARM11 cost after |
|---|---|---|
| Hang watchdog: supervisor thread + heartbeat (wd.c) | ARM9 checks heartbeats every tick; works when all ARM11 cores hang | a counter store per frame |
| Log: vsnprintf on the calling thread + writer thread (SD, socket) | binary records `{tick, fmt address, up to 4 args}` (16-32 B) into the in-ring; the host formats with the ELF (strings never leave the ELF) | one ring write; one cache clean per frame |
| Flight recorder | ARM9 copies the in-ring into a large history in ARM9 RAM (target 512 KB-1 MB, from A0) | none |
| Frame statistics (fps, per-stage ms, histograms, A/B summaries) | game writes raw per-frame tick records; ARM9 builds the histograms and percentiles | none beyond the record |
| gameprof PMU windows | PMU reads stay on ARM11 (CP15, core-local); the aggregation moves to the ARM9 | the reads only |
| Heap audit | ARM9 scans guard words of linear-memory allocations listed in a table the game keeps in the block (T: which game arenas are linear) | table update per alloc |
| Crash report context | the ARM11 crash handler asks the ARM9 for the last N records through the out-ring | none |

What stays on the ARM11: the network and the devupdate server (Wi-Fi), PMU reads, the exit controller, the crash
handler's register dump (only the faulting core has its registers), GPU hang detection based on GSP state.

The ARM11 sender: one thread on core 1 at low priority copies finished bytes from the out-ring to the socket and to the
SD log. No formatting, no per-line work on core 0.

## 5. Hard hang: record, then reboot

1. Every core's heartbeat is stale for longer than the limit (game-set, default 3 s) and the block magic is present.
2. The ARM9 copies: control block, the last part of the history, and the game's own crash ring into FCRAM 0x25000000
   in the Luma dump format (magic 0xDEADC0DE 0xDEADCAFE, processor 9, type 0-3, totalSize = exact bytes, data as the
   additional-data section). Luma validates only magic + processor (V).
3. Reboot by MCU register 0x20 (FCRAM is kept over this reboot, V).
4. Stock Luma boot.firm finds the dump at boot, waits for the A key (no timeout), writes
   `luma/dumps/arm9/crash_dump_NNNNNNNN.dmp`, waits for a key, then powers off (V).
   - Attended: works now with stock boot.firm. The owner presses A twice.
   - Unattended: needs our fork as boot.firm with S1 (auto-continue). Deferred by the owner; still the only path.
5. PC side: `devupdate.py luma-dumps --parse` learns the forged-dump layout (our magic inside the data section) and
   decodes the history with the ELF.

## 6. Offload of game work to the ARM9 (the note's suggestions)

Verdict from the review (V): the ARM9 is about 6x slower per clock than one N3DS ARM11 core, with no FPU, a 4 KB
D-cache and the same FCRAM bus. Cores 1 and 3 are better targets for any frame work. No frame-time work moves to the
ARM9. Candidates are only work that is integer, not on the frame path, and memory-local:

- Asset decompression at load time (map change): game reads a file into FCRAM, ARM9 decompresses FCRAM to FCRAM with
  its window in ARM9 RAM, result through the out-ring. Value only if A6 shows ARM11 cores busy during loads.
- Background integer checks (save-data checksums, determinism hashes for A/B runs: frame state hash computed on the
  ARM9 from FCRAM, not on core 0).

Decision rule: A6 measures ARM9 throughput (memcpy MB/s, a Yaz0-class decoder MB/s, idle time left) on the console.
A candidate moves only if it frees ARM11 time on a measured busy path.

## 7. Stages (each console stage needs the owner's go; payload boot only, boot.firm stays stock)

| Stage | Content | Console test |
|---|---|---|
| A0 | Dry-run payload boot (on the SD now): handler words, plus new probes: free ARM9 RAM map, FCRAM cacheability bits from the Kernel9 MPU/CP15, ARM9 cycle rate against the ARM11 tick | owner boots start_x once |
| A1 | Arm the hook: tick + idle entries; control-block scan; ARM9 status counters written to the block; the game shows them in its debug overlay. No action on hangs | game runs normally for 10 min under the payload; HOME, sleep, exit gate |
| A2 | In-ring + history in ARM9 RAM; out-ring; ARM11 sender on core 1; devupdate `arm9 history` | flight recorder content matches the ARM11 log |
| A3 | Hang detection, dry (status only), then the dump + MCU reboot with the owner present | forced hang switch (existing gpuhang/watchdog paths) |
| A4 | Move debug users: binary log records, statistics, supervisor heartbeat to the ARM9; ARM11 text log stays as fallback when no ARM9 is found | core 0 ms with debug on vs off (target: no difference) |
| A5 | Heap audit of linear arenas | injected overrun found in the same frame |
| A6 | ARM9 throughput benchmark; offload decision per section 6 | numbers only |

Code placement: ARM9 side in the GPLv3 fork (`third_party/luma-watchdog`, renamed role "ctrdk-arm9"); the control-block
layout header and the ARM11 client in MIT `libs/ctr-devkit/arm9link/` (game-agnostic, [[portability-rule]]); the
game only calls the client.

## 7a. Two products, one boot: debugger and performance (owner 2026-12-04)

Owner: separate the debugger and the performance work (no3d, core 3, QTM reclaim, ARM9 offload) into two FIRMs that
work together. Limit: the console boots exactly one FIRM; a FIRM cannot add patches to a NATIVE_FIRM that another FIRM
already launched. So "two FIRMs" becomes one thin loader plus two separate modules:

- `ctrdk-loader` (x_ctrdk.firm, the Luma fork): Luma v13.5 plus a module loader and two hook dispatchers (Kernel9 IRQ
  tick, Kernel9 idle). It contains no debugger and no performance code.
- `debug.ctrdkmod` (sdmc:/luma/ctrdk/modules/): watchdog, flight recorder, statistics, heap audit, hang dump.
- `perf.ctrdkmod`: no3d patches (qtm stub via luma/sysmodules), core 3 and QTM reclaim, ARM9 offload work.
- Each module is a separate build with its own version: code blob + patch list + resource request (ARM9 RAM size,
  ITCM bytes, hook entries, control-block section id). The loader gives each module its own non-overlapping ranges
  from a fixed table and refuses a module whose request does not fit or whose patch patterns do not match. A
  refused module is logged; the console boots without it.
- Any combination boots: none, debug only, perf only, both. One flag file per module
  (`luma/ctrdk/debug`, `luma/ctrdk/perf`: off / dry / on).
- The game side: one control block with one section per module (section 3 grows a module table); the ctr-devkit
  client finds each module by its section and uses only the modules that answer.
- Test matrix per release: none / debug / perf / both, each with the exit gate.

## 7b. Owner decisions

- 2026-12-04: hang dump with stock boot.firm; the owner presses A (section 5 step 4, attended). S1 stays deferred.
- 2026-12-04: debugger and performance as separate modules that work together (7a).

## 8. Risks

- Process9 or Kernel9 patterns differ per firmware: the fork matches by pattern and refuses to hook on no match (the
  payload then boots plain Luma behaviour).
- A fault in our ARM9 code is an ARM9 exception: Luma dumps it and the console powers off. Dry-run first at each stage.
- ARM9 idle work delays an IRQ only if the hook runs too long: tick work stays bounded; the bulk runs only in idle.
- FCRAM bus: ring drain and scans read FCRAM; budget the idle work (bytes per ms) and measure the game frame time
  with and without (A4 target: no difference).
- The ARM9 reads a block a dead or new process left: the magic is cleared at exit and checked with its own physical
  address; a new game start triggers a new scan.
