# ARM9 A0 dry boot results, 2026-12-05

First real A0 dry boot of the ctrdk-wd payload (Luma v13.5 fork, `third_party/luma-watchdog`) on the N3DS.
Mode: dry. Nothing was patched. Build: `A0_VERIFIED` off. Design: `docs/ARM9_COPROCESSOR_DESIGN.md`.

Section 1 is the raw logs, copied unchanged. Section 2 is the analysis. Section 3 lists what changed in the code after this
boot and what the next dry boot will log.

## 1. Raw logs

### 1.1 `sdmc:/luma/watchdog_probe.log`

```
wdprobe: flag file found, 3 bytes, probe mode: DRY RUN (log only, nothing is patched)
wdprobe: hook mode: DRY RUN (log only, nothing is patched)
wdprobe: hook site at K9 0x08007B84, original word 0xE5A05004
wdprobe: orig K9 0x08007B54: E1200072 E92D0030 E59F1058 E3A00302
wdprobe: orig K9 0x08007B64: E5801018 E5801010 E5801020 E5801028
wdprobe: orig K9 0x08007B74: E5801000 E59F5050 E5801008 E1801C40
wdprobe: orig K9 0x08007B84: E5A05004
A0: survey start (dry run, read-only). K9 image 0x08006000, 90368 bytes (Luma's kernel9Size), section 2 566272 bytes, N3DS
A0 payload-time CP15 (Luma's own MPU, NOT Kernel9's; control bit0 MPU, bit2 dcache, bit12 icache):
A0 payload region 0: reg 0xFFFF001D base 0xFFFF0000 size 2^15 (32 KB) ENABLED writes 0 | dcache 1 icache 1 dbuf 1 | apD 3 apI 3
A0 payload region 1: reg 0xFFF0001B base 0xFFF00000 size 2^14 (16 KB) ENABLED writes 0 | dcache 0 icache 0 dbuf 0 | apD 3 apI 3
A0 payload region 2: reg 0x01FF801D base 0x01FF8000 size 2^15 (32 KB) ENABLED writes 0 | dcache 0 icache 0 dbuf 0 | apD 3 apI 3
A0 payload region 3: reg 0x08000027 base 0x08000000 size 2^20 (1024 KB) ENABLED writes 0 | dcache 1 icache 1 dbuf 1 | apD 3 apI 3
A0 payload region 4: reg 0x10000029 base 0x10000000 size 2^21 (2048 KB) ENABLED writes 0 | dcache 0 icache 0 dbuf 0 | apD 3 apI 3
A0 payload region 5: reg 0x20000035 base 0x20000000 size 2^27 (131072 KB) ENABLED writes 0 | dcache 1 icache 1 dbuf 1 | apD 3 apI 3
A0 payload region 6: reg 0x1FF00027 base 0x1FF00000 size 2^20 (1024 KB) ENABLED writes 0 | dcache 0 icache 0 dbuf 0 | apD 3 apI 3
A0 payload region 7: reg 0x1800002D base 0x18000000 size 2^23 (8192 KB) ENABLED writes 0 | dcache 0 icache 0 dbuf 0 | apD 3 apI 3
A0 payload: dcache bits 0x29 icache bits 0x29 dbuf bits 0x29 apD 0x33333333 apI 0x33333333 apDstd 0xFFFF apIstd 0xFFFF ctrl 0x0005307D have 0xFFFF
A0 payload: FCRAM start 0x20000000 -> region 5, dcache 1, icache 1, dbuf 1, data AP RW, instr AP RW
A0 payload: FCRAM end O3DS 0x27FFF000 -> region 5, dcache 1, icache 1, dbuf 1, data AP RW, instr AP RW
A0 payload: FCRAM end N3DS 0x2FFFF000 -> no region (access = abort)
A0 payload: ARM9 RAM 0x08000000 -> region 3, dcache 1, icache 1, dbuf 1, data AP RW, instr AP RW
A0 payload: ARM9 RAM 1 MB+ 0x08100000 -> no region (access = abort)
A0 payload: IO 0x10000000 -> region 4, dcache 0, icache 0, dbuf 0, data AP RW, instr AP RW
A0 payload: VRAM 0x18000000 -> region 7, dcache 0, icache 0, dbuf 0, data AP RW, instr AP RW
A0 payload: AXI WRAM 0x1FF80000 -> region 6, dcache 0, icache 0, dbuf 0, data AP RW, instr AP RW
A0 K9 0x0800A138 (+0x4138): mcr p15,0,r0,c6,c2,0 <- 0x08000025
A0 K9 0x0800A140 (+0x4140): mcr p15,0,r0,c6,c7,0 <- 0x08080021
A0 K9 0x0800A14C (+0x414C): mcr p15,0,r0,c5,c0,3 <- unresolved
A0 K9   words before: E59F002C EE060F17 EE150F70 E3C0020F
A0 K9 0x0800A154 (+0x4154): mcr p15,0,r0,c6,c5,0 <- 0x20000034
A0 K9 0x0801B2F4 (+0x152F4): mcr p15,0,r12,c2,c0,0 <- unresolved
A0 K9   words before: E78E1100 E2800001 E3500008 BAFFFFE2
A0 K9 0x0801B2F8 (+0x152F8): mcr p15,0,r4,c2,c0,1 <- unresolved
A0 K9   words before: E2800001 E3500008 BAFFFFE2 EE02CF10
A0 K9 0x0801B2FC (+0x152FC): mcr p15,0,r5,c3,c0,0 <- unresolved
A0 K9   words before: E3500008 BAFFFFE2 EE02CF10 EE024F30
A0 K9 0x0801B300 (+0x15300): mcr p15,0,r2,c5,c0,2 <- unresolved
A0 K9   words before: BAFFFFE2 EE02CF10 EE024F30 EE035F10
A0 K9 0x0801B304 (+0x15304): mcr p15,0,r3,c5,c0,3 <- unresolved
A0 K9   words before: EE02CF10 EE024F30 EE035F10 EE052F50
A0 K9 0x0801B30C (+0x1530C): mcr p15,0,r0,c6,c0,0 <- unresolved
A0 K9 0x0801B314 (+0x15314): mcr p15,0,r0,c6,c1,0 <- unresolved
A0 K9 0x0801B31C (+0x1531C): mcr p15,0,r0,c6,c2,0 <- unresolved
A0 K9 0x0801B324 (+0x15324): mcr p15,0,r0,c6,c3,0 <- unresolved
A0 K9 0x0801B32C (+0x1532C): mcr p15,0,r0,c6,c4,0 <- unresolved
A0 K9 0x0801B334 (+0x15334): mcr p15,0,r0,c6,c5,0 <- unresolved
A0 K9 0x0801B33C (+0x1533C): mcr p15,0,r0,c6,c6,0 <- unresolved
A0 K9 0x0801B344 (+0x15344): mcr p15,0,r0,c6,c7,0 <- unresolved
A0 K9 0x0801B354 (+0x15354): mcr p15,0,r1,c9,c1,0 <- 0x0000000A
A0 K9 0x0801B358 (+0x15358): mcr p15,0,r0,c9,c1,1 <- 0x00000020
A0 K9 0x0801B35C (+0x1535C): mcr p15,0,r2,c1,c0,0 <- 0x0004307D
A0 K9 0x0801B384 (+0x15384): mcr p15,0,r0,c1,c0,0 <- 0x00000078
A0 K9 CP15 MCR (opc1 0, c1/c2/c3/c5/c6/c9) found: 21, source value resolved: 7, logged: 21 (cap 40)
A0 K9 MPU model from the resolved values (last write wins; '?' = not resolved):
A0 K9 region 0: not seen
A0 K9 region 1: not seen
A0 K9 region 2: reg 0x08000025 base 0x08000000 size 2^19 (512 KB) ENABLED writes 1 | dcache ? icache ? dbuf ? | apD ? apI ?
A0 K9 region 3: not seen
A0 K9 region 4: not seen
A0 K9 region 5: reg 0x20000034 base 0x20000000 size 2^27 (131072 KB) disabled writes 1 | dcache ? icache ? dbuf ? | apD ? apI ?
A0 K9 region 6: not seen
A0 K9 region 7: reg 0x08080021 base 0x08080000 size 2^17 (128 KB) ENABLED writes 1 | dcache ? icache ? dbuf ? | apD ? apI ?
A0 K9: dcache bits 0x0 icache bits 0x0 dbuf bits 0x0 apD 0x00000000 apI 0x00000000 apDstd 0x0 apIstd 0x0 ctrl 0x00000078 have 0x80A4
A0 K9: FCRAM start 0x20000000 -> no region (access = abort)
A0 K9: FCRAM end O3DS 0x27FFF000 -> no region (access = abort)
A0 K9: FCRAM end N3DS 0x2FFFF000 -> no region (access = abort)
A0 K9: ARM9 RAM 0x08000000 -> region 2, dcache ?, icache ?, dbuf ?, data AP ?, instr AP ?
A0 K9: ARM9 RAM 1 MB+ 0x08100000 -> no region (access = abort)
A0 K9: IO 0x10000000 -> no region (access = abort)
A0 K9: VRAM 0x18000000 -> no region (access = abort)
A0 K9: AXI WRAM 0x1FF80000 -> no region (access = abort)
A0 K9 WFI (mcr p15,0,rX,c7,c0,4) hits: 2
A0 K9 WFI 0 at 0x08006B40 (+0xB40), Rt r5, backward branch within 8 words: YES (idle loop candidate)
A0 K9   context 0x08006B30: E5C80000 E5970000 EB0002A0 E1A00000
A0 K9   context 0x08006B40: EE075F90 EAFFFFFD 080194BC 08000040
A0 K9 WFI 1 at 0x0800A100 (+0x4100), Rt r4, backward branch within 8 words: YES (idle loop candidate)
A0 K9   context 0x0800A0F0: E59F6070 E3A00001 E5C60001 E3A04000
A0 K9   context 0x0800A100: EE074F90 E3A0000C EB000ECC E3500000
A0 FIRM: arm11Entry 0x1FFAF064 arm9Entry 0x0801B01C
A0 FIRM section 0: file offset 0x200, load address 0x1FF00000, size 0x35800, copy method 1
A0 FIRM section 1: file offset 0x35A00, load address 0x1FF80000, size 0x34000, copy method 1
A0 FIRM section 2: file offset 0x69A00, load address 0x08006000, size 0x8A400, copy method 0
A0 used: FIRM section 2 0x08006000-0x08090400
A0 used: below the Kernel9 load address 0x08000000-0x08006000 (vectors, Luma/boot, assumed in use)
A0 Process9 (NCCH at K9 section +0x16100): text 0x08028000 pages 1636 size 0x66390, ro 0x0808E390 pages 106 size 0x697C,
A0 Process9   data 0x08094D0C pages 14 size 0xD48, bss 0x8162C, stack 0x1000
A0 Process9 text 0x08028000-0x0868C000: outside the ARM9 RAM window or empty, not counted
A0 used: Process9 ro 0x0808E390-0x080F8390
A0 used: Process9 data 0x08094D0C-0x080A2D0C
A0 used: Process9 bss 0x080A2D0C-0x08124D0C
A0 used: Process9 stack (after bss, guess) 0x08124D0C-0x08125D0C
A0 candidate free: 0x08125D0C-0x0817FFFF (360 KB)
A0 candidate free total in 0x08000000-0x0817FFFF: 360 KB in 1 range(s). UNVERIFIED until A1: Kernel9 .bss/heap/stacks and Process9 heap are not in the used list.
A0 cpu rate: timer 0 or 1 is already running (cnt 0x0080 0x0084), not measured
A0: survey end
wdprobe: site K9 0x08007B84 now 0xE5805004: str r5, [r0, #+4]
wdprobe: b site->0x01FF8CF0: OUT OF RANGE, hook goes to the IRQ handler entry
wdprobe: K9 IRQ handler 0x08007700, real words:
wdprobe:   0x08007700: E24EE004 E1A0D000 E14F0000 E200001F
wdprobe:   0x08007710: E3500010 E1A0000D 1A00002C E59FD13C
wdprobe: displaced word 0 = 0xE24EE004, PC independent: yes
wdprobe: displaced word 1 = 0xE1A0D000, PC independent: yes
wdprobe: B/BL to handler+4: 0, literal words equal to handler+4: 0 (both must be 0)
wdprobe: word 0 is 'sub lr, lr, #4' (0xE24EE004, typical IRQ entry): yes
wdprobe: plan: handler words become 0xE51FF004 0x01FF8D10 (ldr pc,[pc,#-4] ; stub), entry jump target 0x01FF8D10
wdprobe: plan: trampoline at 0x01FF8CF0: E24EE004 E1A0D000 E51FF004 08007708 00000000 01FF8CF0, return jump target 0x08007708 (handler + 8)
wdprobe: stub at 0x01FF8D10
wdprobe: DRY RUN: nothing was patched (Kernel9 and ITCM are untouched). Put the word 'arm' in the flag file to install the hook.
```

### 1.2 `sdmc:/luma/ctrdk/loader.log`

```
ctrdk-loader 1.0, build UNVERIFIED (on mode refused, dry only), slot table ok
debug: mode dry, id 1 v0x10000, 13080 bytes code, RAM 0x08140000+0x246F0, entries init +0xC1C tick yes idle yes, budgets tick 50 us idle 100 us, 0 patches, CRC ok
perf: mode dry, id 2 v0x10000, 1572 bytes code, RAM 0x08170000+0x660, entries init +0x368 tick none idle yes, budgets tick 20 us idle 50 us, 0 patches, CRC ok
Kernel9 image 0x08006000, 90368 bytes; IRQ hook not installed
debug: dry run: parsed and checked, NOT loaded
perf: dry run: parsed and checked, NOT loaded
idle hook: 2 WFI word(s) in Kernel9, 2 with a loop around them
idle hook: NO usable site (code -2: -1 no loop WFI, -2 several, -3 no usable window, -4 second word is a jump target, -5 decode mismatch; refused windows 0x0)
no module is loaded; Kernel9 got no module patches
```

## 2. Analysis

### 2.1 What worked

- The payload started from the Luma chainloader picker and read the flag file. Dry mode was active. The IRQ hook plan is
  the same as in the earlier boots (handler `0x08007700`, trampoline in ITCM, hook site `0x08007B84`). Nothing was written.
- The loader found both modules, parsed them, and the CRC and slot checks passed (debug `0x08140000`+`0x246F0`, perf
  `0x08170000`+`0x660`). Both stayed "NOT loaded" because of dry mode.
- The survey ran to the end ("A0: survey end"). The log is about 9 KB.

### 2.2 Idle hook: refused, and why

Kernel9 holds 2 WFI words (`mcr p15,0,rX,c7,c0,4`).

| WFI | Address | Words after it | Meaning |
|---|---|---|---|
| 0 | `0x08006B40` (r5) | `EAFFFFFD` | `b` back to the WFI itself: a tight idle loop. This is the Kernel9 idle thread. |
| 1 | `0x0800A100` (r4) | `E3A0000C EB000ECC E3500000` | `mov r0,#0xC; bl ...; cmp r0,#0`: a sleep or power path. Not the idle loop. |

The old planner counted every WFI with any branch near it. Both counted, so it returned code -2 ("several").
The new rule: if several WFIs have a loop, take the one that is a tight self-loop (WFI, then an unconditional B whose
target is the WFI or up to 2 words before it). Refuse unless exactly one is tight. For WFI 0 the planner then uses
window 1 (WFI + B): the trampoline runs the WFI and jumps back to the WFI word, which is the hook entry again, so the
hook runs every idle pass. The jump-target and decode checks stay as before.

### 2.3 Kernel9 MPU model: what the log can and cannot say

Resolved: 7 of 21 MCRs. The 14 unresolved ones are the regions, the cache bits and the access bits, all written in one
code block at `0x0801B2F4`-`0x0801B344`. The words before the first MCR (`E78E1100 E2800001 E3500008 BAFFFFE2`) show
`str r1,[lr,r0,lsl#2]` / `add r0,r0,#1` / `cmp r0,#8` / `blt`: a loop of 8 that builds a table in memory. The MCRs then
read the table. A backward walk over a few words cannot resolve that.

The "K9" verdicts in section 1.1 (FCRAM `no region`, ARM9 RAM 1 MB+ `no region`, IO `no region`) are therefore NOT valid.
They come from 3 of 8 regions (2, 5, 7), taken from a different code block at `0x0800A138`-`0x0800A154`, and region 5 in
that block is written as disabled (`0x20000034`, bit 0 = 0). That block sits next to WFI 1 (a sleep or power path). It is
probably a reconfiguration, not the boot setup. We do not know. The two key questions are still open:

1. Is FCRAM `0x20000000`-`0x2FFFFFFF` accessible to the ARM9 under Kernel9, in which region, cacheable?
2. Is `0x08100000`-`0x0817FFFF` mapped under Kernel9?

Facts that are solid:

- Payload (Luma) MPU, read from CP15: region 3 is `0x08000000` size 1 MB, so the N3DS upper 512 KB of ARM9 RAM is NOT
  mapped by Luma (`0x08100000` aborts in the payload). Region 5 is `0x20000000` size 128 MB, cached: Luma maps only the
  O3DS FCRAM size. `0x28000000`-`0x2FFFFFFF` aborts in the payload. This is Luma's setup, not Kernel9's.
- Kernel9 TCM: `mcr c9,c1,0 <- 0x0A` (data TCM register) and `mcr c9,c1,1 <- 0x20` (instruction TCM register). Both
  resolved.
- Kernel9 control register writes: `0x0004307D` at `0x0801B35C` (MPU, data cache, instruction cache,
  high vectors, ITCM enabled) and `0x00000078` at `0x0801B384` (MPU and both caches off). Order and meaning of the
  second write are not known yet.

The A0 survey now runs a small ARM code emulator over the Kernel9 image (`src/wdprobe_emu.h`, host-tested). It starts at
the FIRM ARM9 entry `0x0801B01C`, which is 0x2D8 bytes before the region block. It resolves the table loop and records
every `mcr p15` it executes with its value. See section 3.

### 2.4 Free ARM9 RAM

Candidate: `0x08125D0C`-`0x0817FFFF` (360 KB). Still UNVERIFIED. The list of used ranges has: the FIRM section 2 image
(`0x08006000`-`0x08090400`), the area below it, Process9 ro, data, bss (`0x8162C` bytes) and a guessed stack. It does not
have Kernel9 bss, heap and stacks, and not the Process9 heap. These are runtime data and are invisible at payload time.
The planned slots lie inside the candidate: debug `0x08140000`-`0x0816FFFF`, perf `0x08170000`-`0x0817FFFF`.

Also open: whether `0x08100000`-`0x0817FFFF` is mapped for Kernel9 at all (section 2.3, question 2). A slot in
unmapped RAM would abort on the first access. Both questions must be answered before `A0_VERIFIED`.

Plan for runtime proof (A1, not implemented in this commit): see `third_party/luma-watchdog/README.md`, section
"Liveness check of the slots".

### 2.5 CPU rate

Not measured. "timer 0 or 1 is already running (cnt 0x0080 0x0084)": timer 0 runs at F/1 and timer 1 counts up from it.
That is a free-running 32 bit counter at 67.03 MHz, owned by someone else (probably Luma). The old code checked only
timers 0 and 1. The new code reads the control words of all four timers, uses timers 2 and 3 when both are stopped,
timers 0 and 1 when both are stopped, and otherwise reads a running F/1 + cascade pair without writing to it. It never
touches a running timer.

### 2.6 Payload name

The payload file is `<button>_ctrdk.firm`, for example `x_ctrdk.firm`. Luma matches `payloads/<button>_*.firm`. The
START button opens the chainloader picker. Holding X loads `x_*.firm` directly. (build.sh change in commit `115c4f95`.)

## 3. Changes after this boot

1. Idle planner: tight self-loop rule (section 2.2). Host tests: the real shape (a sleep-path WFI with a loop and a
   tight idle thread) chooses the tight one; two tight loops refuse; the jump-target check still runs on the chosen WFI.
2. A0 survey: emulates the Kernel9 boot code from the FIRM ARM9 entry (patch `0006`). Reports the full region model,
   the cache, buffer and access-permission values, and the FCRAM, ARM9 RAM 1 MB+, IO verdicts. MCRs the run did not
   reach are listed separately as "other" and are not part of the boot model.
3. CPU rate: timer pair choice (section 2.5).
4. Slot liveness: documented as A1 next step (README).

## 4. What the next dry boot logs (new lines)

```
A0 emu: Kernel9 code run on paper from the FIRM arm9 entry 0x0801B01C: <steps> steps, <n> bl skipped, <n> stores kept (<n> lost), stopped: <reason> at 0x<pc>
A0 emu: <n> mcr p15 executed (log holds <n>), <n> gave an MPU value
A0 emu mcr 0x0801B2F4: c2,c0,0 <- 0x<value>        (one line per mcr in c1/c2/c3/c5/c6/c9; "unknown (rN)" if the emulator lost the value)
A0 K9 boot MPU model from the emulated run (last write wins; '?' = not known):
A0 K9 boot region <0..7>: reg 0x<value> base 0x<..> size 2^<n> (<n> KB) ENABLED|disabled writes <n> | dcache <0|1|?> icache .. dbuf .. | apD <n> apI <n>
A0 K9 boot: FCRAM start 0x20000000 -> region <n>, dcache <c>, icache <c>, dbuf <c>, data AP <..>, instr AP <..>    (or: no region (access = abort))
A0 K9 boot: FCRAM end N3DS 0x2FFFF000 -> ...
A0 K9 boot: ARM9 RAM 1 MB+ 0x08100000 -> ...
A0 K9 CP15 MCR (opc1 0, c1/c2/c3/c5/c6/c9) in the image: 21, reached by the emulated run: <n>, others: <n> ...
A0 K9 other 0x0800A138 ...                          (the MCRs the run did not reach, as before)
A0 cpu rate: timer control 0x<t0> 0x<t1> 0x<t2> 0x<t3> (bit 7 = running)
A0 cpu rate: timers 2 and 3 are stopped, using them  (or the read-only / not measured variants)
A0 K9 WFI 0 at 0x08006B40 ..., tight self-loop (wfi; b wfi): YES (the idle thread)
A0 K9 WFI 1 at 0x0800A100 ..., tight self-loop (wfi; b wfi): no
```

In `loader.log`:

```
idle hook: 2 WFI word(s) in Kernel9, 2 with a loop around them, 1 tight self-loop(s) (wfi; b wfi)
idle hook: chosen WFI at K9 0x08006B40 (word 0xEE075F90, tight self-loop), window 1, entry words at 0x08006B40 become 0xE51FF004 0x<stub>, trampoline 3 words, return/jump target 0x08006B40
idle hook: NOT installed (build is not A0_VERIFIED)
```

If the emulator stops early (for example `conditional on unknown flags`), the MPU lines show `?` for what it could not know
and the `stopped:` line gives the address. Send that log back; the emulator can then be extended for the missing
instruction.
