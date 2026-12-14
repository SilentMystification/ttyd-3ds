# ARM9 A0 dry boot results, 2026-12-05

First real A0 dry boot of the ctrdk-wd payload (Luma v13.5 fork, `third_party/luma-watchdog`) on the N3DS.
Mode: dry. Nothing was patched. Build: `A0_VERIFIED` off. Design: `docs/archive/ARM9_COPROCESSOR_DESIGN.md`.

Section 7 (2026-12-06) is the latest: research, simplification, what boot 3 logs.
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

## 5. Boot 2 (2026-12-06): results, documented facts, decisions

Build under test: payload sha256 `a4f622da...` from `port3ds` HEAD `025e6313` (patches 0001-0006). Raw logs: `watchdog_probe.log` and `loader.log`
of that boot (kept outside the repo). Labels below: **PROVEN** = read from the boot log, or from a cited document or source line. **INFERRED** =
our reasoning from proven facts; not confirmed on the console.

### 5.1 What boot 2 showed (PROVEN, from the log)

- Idle hook planning works: `chosen WFI at K9 0x08006B40 ... tight self-loop`, `NOT installed (build is not A0_VERIFIED)`.
- Luma's payload MPU (CP15, at survey time): region 3 `0x08000027` = `0x08000000` size 1 MB. `0x08100000` has no region (a store there data-aborts).
- Emulator run 1 (entry `0x0801B01C`): 55 steps, stopped at a `bx` at `0x0801B0F4`. Run 2 (push at `0x0801B144`): 11 steps, stopped at a conditional
  with unknown flags at `0x0801B16C`. 0 MCRs reached, so the Kernel9 boot MPU model was empty (every verdict `no region` was a missing model, not a result).
- MPU writes outside the boot run: region 2 `0x08000025` (`0x08000000`, 512 KB), region 7 `0x08080021` (`0x08080000`, 128 KB), region 5 `0x20000034` (disabled).
- Timer control words: `0x00C1 0x00C1 0x0000 0x00C3`: timers 0, 1 and 3 run (bit 6 = IRQ enable; timers 0 and 1 prescaler F/64, timer 3 F/1024), timer 2 is stopped.
  No free pair, so the CPU rate was not measured.
- Process9 sections from the NCCH header: ro `0x0808E390`, data `0x08094D0C`, bss end `0x08124D0C`. So Process9 data and bss reach into `0x08100000+`.

### 5.2 Documented facts (PROVEN by source; researched before any code change)

All 3dbrew text was fetched on 2026-12-06 (raw wikitext of the pages named).

1. **Kernel9 MPU table.** 3dbrew, <https://www.3dbrew.org/wiki/Memory_layout>, section "ARM9 MPU Regions" / "NATIVE_FIRM/SAFE_MODE_FIRM ARM9 kernel":
   "The above is the MPU region settings setup by the ARM9-kernel in the crt0." Regions: 0 `0xFFFF0000` 32 KB; 1 `0x01FF8000` 32 KB; **2 `0x08000000`
   1 MB, `>=8.0.0-18`: 2 MB**, data RW/RW, instruction RO/RO (RO = executable); 3 `0x10000000` 128 KB; 4 `0x10100000` 512 KB; 5 `0x20000000`
   128 MB, `>=8.0.0-18`: 256 MB; 6 `0x08000000` 128 KB (privileged only); 7 `0x08020000` 32 KB (privileged only). "The New3DS ARM9-kernel MPU region settings are the
   same as the Old3DS MPU region settings for >=8.0.0-18." The cache bits are NOT documented for Kernel9 (only for Boot9).
   Also: "At the start of the Process9 function executed in kernel-mode via svc7b during firm-launching, it changes some MPU region settings. At the end of
   that function, before it uses the ARM9/ARM11 entrypoint fields, it disables MPU."
   No Kernel9 region covers AXI WRAM `0x1FF80000` (the TWL/AGB kernel table has a region 4 at `0x1FF00000`, the NATIVE_FIRM one has none).
2. **N3DS extra ARM9 RAM.** Same page, memory map: `0x08100000` size `0x80000`, "New3DS ARM9-only extension, only enabled when a certain CONFIG register is
   set." <https://www.3dbrew.org/wiki/CONFIG9_Registers>: `CFG9_EXTMEMCNT9` at `0x10000200`, New3DS only, used by Kernel9 (New3DS), bit 0 = extended ARM9
   memory shown (1) or hidden (0). <https://www.3dbrew.org/wiki/FIRM>, section "New3DS ARM9 kernel": "the New3DS ARM9-kernel writes 0x1 to REG_EXTMEMCNT9 in the crt0."
   Consequence: the extra RAM is hidden before Kernel9 starts and shown after its crt0. Corroboration from our own log: Process9's bss ends at `0x08124D0C`.
3. **Timers.** <https://www.3dbrew.org/wiki/TIMER_Registers>: 4 timers "run at a frequency of 67,027,964.0 Hz (i.e. exactly half the ARM9 clock frequency)"; both
   register rows say "Used by: Boot9, Kernel9". Which timers Kernel9 uses is not documented. So the ARM9 clock is 134.055928 MHz by documentation; a measurement
   only validates the loop model. Bits: 1-0 prescaler (F/1, F/64, F/256, F/1024), 2 count-up, 6 IRQ, 7 start.
4. **DTCM and ITCM.** Memory layout page: Data TCM at `0xFFF00000` "Enabled at the time Boot9 jumps to FIRM, however Kernel9+arm9loader disables it." ITCM
   `0x01FF8000` 32 KB; the bytes from `0x01FFB700` up hold boot ROM leftovers (RSA moduli, OTP, FIRM header, DSi keys). What Kernel9 itself keeps in ITCM is not documented.
5. **Luma3DS v13.5 source** (pinned commit `a50bf165`, checkout under `build/luma-watchdog/Luma3DS`):
   - `arm9/source/chainloader.c:48-50`: Luma copies all four FIRM sections with its own loop (`xmemcpy`); line 52 calls `disableMpuAndJumpToEntrypoints`.
     So section 3 is copied at payload time under Luma's MPU, and the MPU is switched off when Kernel9 is entered.
   - `arm9/source/start.s:79`: `ldr r3, =0x08000027 @ 08000000 1M | arm9 mem` (the same value our log read back from CP15). Luma maps ONLY 1 MB of ARM9 RAM.
   - `arm9/linker.ld`: payload main region `0x08006000-0x080F0000`, stack top `0x08100000`; ITCM slice `0x01FF8000-0x01FFB800`.
   - `arm9/source/arm9_exception_handlers.c:38-42`: Luma reads CFG9_EXTMEMCNT9 (`0x10000200`) and dumps `0x180000` bytes from `0x08000000` when bit 0 is set (else `0x100000`).
     Luma therefore treats `0x08100000-0x0817FFFF` as readable ARM9 memory once Kernel9 enabled it. (Luma does not use it for code.)
   - `arm9/source/utils.c:47-53`: Luma's chrono starts timer 0 (F/1) and timers 1-3 (count-up, `0x84`) when `startChrono` runs. The boot 1 values `0x80 0x84` were
     that chrono; the boot 2 values `0xC1 0xC1 0 0xC3` are not (they have IRQ bits).
6. **Prior art.** A web search (3dbrew, GBATEK memory map, the nesdev "3DS reverse engineering" thread) gave the same register and the same 512 KB window, and no
   example of resident ARM9 code in it. No GodMode9, boot9strap or arm9loaderhax source was read for this section, so absence of prior art is not proven.

### 5.3 Consequences

- **PROVEN: the planned delivery of the slots cannot work.** The slots `0x08140000` / `0x08170000` are above Luma's 1 MB MPU region, and the extra RAM is still hidden
  at payload time. The loader stages the images as FIRM section 3, which Luma copies at payload time (5.2, item 5). That copy would data-abort. The `on` mode
  was already refused (UNVERIFIED); an `A0_VERIFIED` build would have crashed at the chainloader copy. The loader now refuses such a slot (section 6).
- **PROVEN (documents): after Kernel9's crt0, `0x08100000-0x0817FFFF` is shown (N3DS) and covered by Kernel9 region 2** (2 MB, `>=8.0.0-18`; data RW, executable).
  **INFERRED:** the firmware on the console is `>=8.0.0-18` (Luma 13.5 supports only newer firmware); the emulated model of boot 3 checks it directly.
- **INFERRED: the late block at `0x0800A138-0x0800A154`** (region 2 = 512 KB, region 7 = 128 KB at `0x08080000`, region 5 disabled) is the firm-launch reconfigure that 3dbrew
  describes ("changes some MPU region settings ... disables MPU"). It is not the boot setup.
- **INFERRED: AXI WRAM is not mapped for Kernel9** (the table has no region). An AXI WRAM slot needs a region written by our own code, and all 8 regions are in use,
  so one would have to be replaced. That is the largest risk of all options.

### 5.4 Slot placement decision

| Option | Verdict | Why |
|---|---|---|
| `0x08140000` / `0x08170000` as FIRM section 3 | refused | outside Luma's MPU at copy time, RAM hidden then (PROVEN) |
| Free gap in `0x08000000-0x080FFFFF` | none | the used list covers `0x08006000-0x08125D0C` without a gap (FIRM section 2, Process9 ro/data/bss); `0x08000000-0x08006000` is vectors and Luma |
| AXI WRAM free range | rejected | no Kernel9 region (documented); the ARM11 kernel owns the range; needs a replaced MPU region |
| ITCM | only tiny code | `0x01FF97E0-0x01FFA800` = 4128 bytes free; `perf` (1572 bytes code, 0x660 RAM) would fit, `debug` (13 KB code, 150 KB RAM) cannot |
| DTCM | rejected | disabled by Kernel9 (documented) |
| **Extra RAM `0x08100000+`, copied at run time** | **chosen, UNVERIFIED** | mapped (region 2) and shown after the Kernel9 crt0 (documented); the image must be copied after that point |

Chosen design (NOT implemented as code in this commit; the loader refuses until it exists): keep the slot addresses, stage the module images in FCRAM
(Luma already reads the module files to `0x22000000+` and stages at `0x23000000`; Luma's region 5 covers `0x20000000-0x27FFFFFF`), and let the ITCM
dispatcher copy them on its FIRST tick, after it checked (a) `CFG9_EXTMEMCNT9 & 1` (N3DS), (b) with `mrc p15,0,rX,c6,cN,0` that one enabled region covers the whole
slot (the `wdMpuSpanRegion` rule that the loader log already uses), and before it cleans the D-cache and invalidates the I-cache for the slot. Risks, stated:
(1) the FCRAM staging area must survive until the first IRQ tick (the ARM11 kernel sets FCRAM up at the same time; `0x23000000` is only a guess, UNVERIFIED);
(2) the Kernel9 and Process9 heap use of `0x08125D0C-0x0817FFFF` is still unknown (the A1 canary plan in the README stands); (3) the copy runs in IRQ context (about 160 KB
for `debug`; a copy split over several ticks, or a smaller slot, is safer); (4) the cache bits of region 2 are known only from the emulated run.

### 5.5 Timer decision

- Documented (PROVEN): the timer clock is exactly half the ARM9 clock, so the ARM9 runs at 134.055928 MHz. The measurement only checks the 68-cycle loop model.
- Boot 2 (PROVEN): timer 2 is stopped; timers 0, 1, 3 run with IRQ enabled and no cascade bit. **The README assumption "timer 3 is free under Kernel9 and Process9" is
  contradicted at the time the survey ran**: timer 3 held `0xC3` (F/1024, IRQ). It is **INFERRED** that this is a leftover of a previous armed probe
  (`wdprobe` programs exactly `0x80|0x40|0x3 = 0xC3` on timer 3) or a Kernel9 setting; the log alone cannot tell. The new survey lines count literal words that point
  at each timer register in Kernel9 and in Process9 (`A0 timers:` lines); this separates "code uses it" from "left over". Owner: before boot 3 power the console off completely
  (not a soft reset), so no state of an earlier armed probe survives.
- Measurement now: if no pair is free, the first stopped timer (order 2, 3, 0, 1) is used ALONE at F/1. 800 iterations of the 68-cycle loop are 27200 ticks at
  134 MHz (54400 at 67 MHz), below the 65536 wrap of the 16 bit counter. Only that timer is written; its control word is restored; a running timer is never written.
  Reading running timer 0 (F/64) as a reference was rejected: one short loop is under half a tick of it.

### 5.6 Emulator: status and role

3dbrew documents the Kernel9 regions (5.2, item 1) but not the cache and access registers (c2, c3, c5), and not the exact firmware version on this console. The emulator is
therefore kept and now serves as a cross-check: each region the emulated run writes is compared with the documented table (line `A0 K9 boot vs documented table`: match,
old size, DIFFERS). New in the emulator (host-tested in `selftest/wdprobe_selftest.c`): `bx rN`, `mov pc,rN` and `ldr pc,[...]` are followed when the target is known;
a conditional instruction on unknown flags forks into two paths (a copy of the whole state, at most 8 paths; a repeat of the same pc on one path is forced to "false", so
polling loops end); each path has its own MPU model; the best path is reported, and the regions where all paths agree or conflict are listed. Loads from the FIRM
image and the `str r1,[lr,r0,lsl#2]` table loop were already supported; they are now tested together with `bx`. When a path stops, the log dumps the 16 words before the stop
address, and the 96 words around the first region write, as raw hex, so the code can be decoded by hand without another emulator change.
Host self-test: all checks pass (new: bx, ldr pc, mov pc follow; Thumb target stop; table read from the image; fork with two models and a conflict mask; polling loop;
path array full; documented-table match; span lookup; literal scan; 16 bit ticks). Not testable on the host: the real Kernel9 image (no firmware file in the repo); the effect on the real
code is the boot 3 log.

## 6. Changes after boot 2

1. `wdprobe_emu.h`: follow `bx` / `mov pc` / `ldr pc` with known targets; `wdEmuExplore` fork tree (5.6). `wdprobe_a0.h`: `wdDocK9Region`, `wdMpuDocMatch`,
   `wdMpuSpanRegion`, `wdFindWordRange`, `wdTicks16`.
2. Patch `0007` (`wdprobe.c`): the survey uses the fork tree and logs every path, the documented-table comparison and hex dumps; counts timer and `EXTMEMCNT9` literals;
   reads `CFG9_EXTMEMCNT9` (N3DS) and the ITCM headroom; measures the CPU rate with one stopped timer; log buffer 28000 bytes.
3. `ctrdk_loader.c`: logs per module the slot against Luma's payload MPU and the documented Kernel9 region 2; in `on` mode a slot outside the payload MPU is refused (`CTRDK_E_SLOT`).
   Dry mode (the default) is unchanged.

## 7. What boot 3 logs (new or changed lines)

```
A0 emu tree (from the FIRM arm9 entry 0x0801B01C): <n> path(s), <n> fork(s), <n> repeat(s) forced ..., best path <i> with <n> MPU values; regions all paths agree on: mask 0x.., conflicting: mask 0x..
A0 emu path <i>: <steps> steps, <n> bl skipped, <n> forks, <n> mcr p15, <n> MPU values, stopped: <reason> at 0x<pc> (word 0x<w>), last fork pc 0x<pc>
A0 dump stop 0x<addr>: w w w w                      (raw words before every path stop that is not the step limit)
A0 emu mcr / A0 K9 boot region <0..7> / A0 K9 boot: <point> -> ...    (as in section 4)
A0 K9 boot vs documented table (3dbrew ...): r0 match r1 match r2 match ... r7 match      (or: match(old size), DIFFERS, -)
A0 dump mpu block 0x<addr>: w w w w                 (96 words around the first c6 write: decode by hand if the emulator still falls short)
A0 timers: words 0x10003000-0x1000300F ...: <n> in Kernel9, <n> in Process9      (and per timer 2 and 3)
A0 ext mem: words 0x10000200 (CFG9_EXTMEMCNT9) in Kernel9: <n>; ... CFG9_EXTMEMCNT9 now ... = 0x<v>: extra ARM9 RAM is SHOWN|hidden
A0 ITCM: payload code/data/bss end at 0x01FF97E0, ... <n> bytes between
A0 cpu rate: no free pair; timer 2 is stopped: measuring with it alone (16 bit, F/1) ...
A0 cpu rate: timer 2 alone, 800 iterations of a 68-cycle ITCM loop took <t> <t> <t> ticks ...; best <t> (expect 27200 at 134 MHz, 54400 at 67 MHz)
A0 cpu rate: derived ARM9 clock <mhz> MHz ...
```

`loader.log` (dry mode):

```
slot reach: payload MPU (Luma) region 3 reg 0x08000027; CFG9_EXTMEMCNT9 now 0x<v> (...)
<module>: slot 0x08140000-0x...: payload MPU NO region (the staged copy would data-abort); documented Kernel9 region 2 ... covers it (data RW, exec)
```

What the owner must do for boot 3: (1) power the console OFF fully, then boot with the held button, so no timer state of an earlier armed probe is left; (2) run the dry
payload as before (flag files in dry mode, no `arm`); (3) copy `watchdog_probe.log` and `loader.log` back (the log can reach about 20 KB now). Nothing is installed and
`boot.firm` stays stock.

## 7. Simplification after boot 2 (2026-12-06, research first)

Branch `a9simple`, patch `0008`. Code only; no console was used. Marks: **PROVEN** = read in a source file or log (cited); **INFERRED** = our reasoning.
3dbrew.org returns HTTP 403 to our tools, so 3dbrew facts come from section 5.2 above (quoted from the earlier fetch) and from GitHub copies. Every source below was read through
the GitHub contents API on 2026-12-06 (`gh api repos/<owner>/<repo>/contents/<path>`).

### 7.1 Research: how other ARM9 code places itself, sets the MPU, uses timers, shares memory with the ARM11

| # | Fact | Source | Mark |
|---|---|---|---|
| R1 | GodMode9 (bare-metal ARM9 payload) links vectors at `0x08000000` (64 B), code at `0x08000040` (512 KB - 64), data/bss at `0x080A0000` (384 KB). The range `0x08080000` (128 KB) is marked "BootROM mirrors, don't touch!". Heap and stacks are in FCRAM. | `d0k3/GodMode9` `arm9/link.ld`; `arm9/source/system/memmap.h` (`__HEAP_ADDR`, `__STACK_TOP` from `__FCRAM0_ADDR`) | PROVEN |
| R2 | GodMode9 sets all 8 MPU regions itself: `0xFFFF001F` boot ROM, `0x3000801B` DTCM, `0x01FF801D` ITCM, `0x08000029` ARM9 RAM 2 MB, `0x10000029` IO 2 MB, `0x20000037` FCRAM 256 MB, **`0x1FF00027` "dsp / axi wram" 1 MB**, `0x1800002D` VRAM 8 MB. Cache bits `0b00101000` (regions 3, 5), write-buffer bits `0b10101000` (regions 3, 5, 7), so AXI WRAM (region 6) is uncached and unbuffered. Access permissions `0x11111115` (data) and `0x00505005` (instructions: execute only in ARM9 RAM, FCRAM, boot ROM). TCMs: `c9,c1,0 <- 0x3000800A`, `c9,c1,1 <- 0x00000024`. | `d0k3/GodMode9` `arm9/source/start.s` | PROVEN. It replaces the whole MPU; it does not show what a Kernel9-owned MPU allows. |
| R3 | boot9strap stage 2 (ARM9) links at `0x08000500`-`0x0807F000` with a 14 KB "Unused ITCM slice" (`0x07FF8000` in the mirror, stack at +0x2800): the same slice Luma copied. Its first stage (`boot9strap.s`) sets `c5,c0,2` and `c5,c0,3` to `0x33333333` (all regions RW) and parks the ARM9 copy of boot9/boot11 at `0x08080000` / `0x08090000`. | `SciresM/boot9strap` `stage2/arm9/linker.ld`, `boot9strap.s` | PROVEN |
| R4 | boot9strap uses **AXI WRAM as a polled one-word mailbox** between the ARM9 and the ARM11 core: the ARM9 loops on `ldr r1,[0x1FFC0000-4]` until the boot11 hook sets it, and later stores to the same word ("Ensure that b11 knows when we are ready"). The ARM11 code is loaded at `0x1FF80000`. Boot time only, before any kernel runs. | `SciresM/boot9strap` `boot9strap.s` (`b11_axi_addr equ 0x1FFC0000`, `wait_for_b11_exec`) | PROVEN (boot time). Under a running Horizon: INFERRED only. |
| R5 | GodMode9 shares ARM9/ARM11 data by a **pointer that travels over the PXI FIFO**: `ARM_InitSHMEM()` = `PXI_DoCMD(PXICMD_GET_SHMEM_ADDRESS)`; the shared struct is 2 KB of data plus HID state, compiler barrier on every access ("contents are extremely likely to change"). Where the ARM11 allocates it was not read (GM9 `arm11/` paths gave 404). | `d0k3/GodMode9` `common/shmem.h`, `common/pxi.h` | PROVEN for the mechanism; location NOT read |
| R6 | GodMode9 uses all four timers as one 64 bit counter: timer 0 at F/1, timers 1-3 count-up (`TIMER_COUNT_UP`), re-initialised when inconsistent. So the timers are free for bare-metal code; under Kernel9 the usage is still documented only as "Used by: Boot9, Kernel9" (section 5.2 item 3). | `d0k3/GodMode9` `arm9/source/common/timer.c` | PROVEN (GM9), INFERRED for Kernel9 |
| R7 | Luma (pinned v13.5) payload: `start.s:76-95` region 6 = `0x1FF00027`. Same shape as GM9 R2. | local clone `arm9/source/start.s` | PROVEN |

Not found: any open-source ARM9 code that stays resident under Kernel9 and edits its MPU. GodMode9 and boot9strap both run instead of Kernel9 or before it.
So the mailbox in Horizon (the `docs/archive/ARM9_CHANNEL_RESEARCH.md` design) has no direct prior art on the ARM9 side: INFERRED to work, needs the live regions (7.5).

What the research changes:
- R3 and Luma's linker script: the ITCM slice `0x01FF8000`-`0x01FFB800` is the conventional "free" ITCM area. Using the free part for `perf` is consistent with both (INFERRED: Kernel9 does not use it; documented only as "unknown", section 5.2 item 4).
- R2: AXI WRAM as an uncached RW region is a known-good ARM9 setting on real hardware (GM9, Luma). The risk is not the attribute, it is the Horizon ARM11 kernel's use of that memory (channel research F8).
- R4 and R5: a polled word in AXI WRAM is the pattern already used at boot; a pointer exchanged over PXI is the pattern used by GM9. Both stay compatible with the channel research (primary: polled AXI WRAM line; fallback: PXI_SYNC bytes).

### 7.2 What changed (patch `0008`, `ctrdk_api.h`, loader, `build.sh`)

1. **Boot-code emulator removed.** `src/wdprobe_emu.h`, `wdEmuExplore`, every `A0 emu` / `A0 K9 boot` / `A0 dump` survey line and their host tests are gone. The static MCR scan of the Kernel9 image stays (`A0 K9 mcr ...`, no emulation).
2. **Live Kernel9 registers instead.** `wdprobeIrqC` (ITCM) calls an always-inlined `wdLiveCapture` the first time the hook runs inside Kernel9 (IRQ context). It only executes `mrc p15` (c1; c6 regions 0-7; c2 data/instruction cacheable; c3 bufferable; c5 standard and extended access; c9 DTCM and ITCM) and plain loads (timer control words `0x10003002+4n`, `CFG9_EXTMEMCNT9` `0x10000200` byte, `PXI_SYNC` `0x10008000`, `PXI_CNT` `0x10008004`). It never reads `PXI_RECV` (a read pops the FIFO) and writes no register. It stores into 256 bytes at ITCM `0x01FFA700` (struct `WdLive`, magic written last). On every timer tick it also reads `PXI_SYNC` once to count value changes and takes one more sample after 100 ticks (1 s).
3. **Where the log comes from.** The ARM9 cannot write the SD card from the IRQ. The next payload run reads `0x01FFA700`; if the magic is valid it logs the snapshot, then clears the magic. Whether ITCM keeps its content across the reboot is **UNVERIFIED**; no snapshot is a normal result (`A0 live: no hook snapshot ...`). A power-off boot clears it for certain.
4. **Mailbox preparation (log only).** `wdMpuRepurpose` (host tested) classifies each live region: disabled (free), enclosed by a lower-numbered enabled region (dropping it keeps the range mapped: a candidate; expected for regions 6 and 7 inside region 2 if the live table matches the documented one), or not enclosed (not a candidate). The log prints this per region together with the access nibbles, and says whether AXI WRAM `0x1FF80000` is mapped by the live MPU. Nothing is repurposed.
5. **`perf` moved to ITCM.** Slot `0x01FF9A00`, size `0x700` (perf needs `0x660`). `ctrdkSlotsValid` accepts a 32 byte aligned ITCM slot below `0x01FFA700`. The loader adds the free ITCM range (`__itcm_end__` to `0x01FFA700`) to the free-range check, logs the ITCM slot against the documented Kernel9 **region 1**, and in `on` mode refuses any slot that no documented Kernel9 region covers. `build.sh` fails if `__itcm_end__` is above the perf slot base or the slot ends above the snapshot. `on` mode is still refused in every build without `A0_VERIFIED` (the dry default is unchanged). The `debug` slot (`0x08140000`) stays refused in `on` mode (outside Luma's payload MPU).

### 7.3 ITCM budget after

| Range | Bytes | Use |
|---|---|---|
| `0x01FF8000`-`0x01FF993F` | 6464 | payload image (code, data, bss); `__itcm_end__` = `0x01FF9940` (was `0x01FF97E0`: +352 bytes for the live capture and PXI watch) |
| `0x01FF9940`-`0x01FF99FF` | 192 | gap (payload growth room) |
| `0x01FF9A00`-`0x01FFA05F` | 1632 | `perf` (code 1572 + bss 60, `0x660`) |
| `0x01FFA060`-`0x01FFA0FF` | 160 | rest of the perf slot (`0x700`) |
| `0x01FFA100`-`0x01FFA6FF` | 1536 | free |
| `0x01FFA700`-`0x01FFA7FF` | 256 | live snapshot (`WdLive`) |
| `0x01FFA800`-`0x01FFB7FF` | 4096 | payload ITCM stack (unchanged) |

Free below the stack: 3776 bytes (was 4128). After `perf` and the snapshot, 1888 bytes remain unassigned (192 + 160 + 1536).

### 7.4 `debug` module size plan (not in `0x08100000+` until verified)

Measured (`debug.ctrdkmod`, ELF symbols): code **13080** bytes = `mod_idle` 6224, `mod_tick` 3356, `dbgMirror` 1608, `dbgOutPut` 952, `dbgAttach` 504, libgcc `__aeabi_uidiv` 276, `mod_init` 120, `memcpy` 36. RAM **149232** bytes = state `g` 136136 (history ring 131072 + bounce buffer `xfer` 4096 + fields), the rest is the image.
It cannot fit the free ITCM (1888 bytes today; 3520 if `perf` were dropped), and its ring cannot fit any ARM9 internal RAM known to be free. Plan, in this order:

1. **Keep dry, keep the slot unreachable.** `debug` is refused in `on` mode (outside the payload MPU) and no build sets `A0_VERIFIED`. Nothing about it changes until step 5.
2. **Remove the 128 KB history ring from the ARM9 side.** The ring only records what the game already sends; the ARM11 side (the game's reader of the `A9lBlock`) can keep the history in FCRAM or in its own memory. RAM drops from 149 KB to about 5 KB (bounce buffer 4 KB plus fields). ESTIMATE from the symbol sizes. The code that ships the ring out (`dbgOutPut`, 952 bytes, and its share of `mod_idle`) goes with it.
3. **Remove the divide.** `__aeabi_uidiv` (276 bytes) only serves conversion helpers; replace it with multiply-shift (the module already does that for ticks to microseconds). This also follows the owner rule of no divides on the ARM9.
4. **Split by what must run on the ARM9.** Must stay: the hang detector (heartbeat compare in `mod_tick`), the hang dump trigger, the heap guard reads. Can move to the ARM11 side: statistics formatting, history, slot sampling, `A9lBlock` bookkeeping beyond the mirror write. ESTIMATE: the ARM9 part is under 4 KB of code, which fits the free ITCM only if `perf` is dropped. Not measured: it needs a rewrite and a build.
5. **Placement of what remains.** First choice ITCM (no copy, documented region 1). If it stays larger than the free ITCM, the only other candidate is `0x08100000+`, which needs the run-time copy after Kernel9's crt0 (section 5.4), the region 2 coverage check from the live snapshot, and a canary boot (README "Liveness check of the slots"). Not implemented.

### 7.5 What dry boot 3 must log (verification only)

Boot 3 is a verification boot, not a discovery boot. Two steps:

1. **Dry boot (as before).** Expected: `A0 payload region ...` unchanged (region 3 `0x08000027`); `A0 live: no hook snapshot in ITCM 0x01FFA700 ...` (no hook ran); `A0 K9 mcr ...` static scan lines (no `A0 emu`, `A0 K9 boot`, `A0 dump` lines); `A0 ext mem`, `A0 timers`, `A0 ITCM: ... end at 0x01FF9940`; the cpu-rate lines; the WFI lines. In `loader.log`:
   ```
   perf: slot 0x01FF9A00-0x01FFA05F: payload MPU mapped; documented Kernel9 region 1 (3dbrew, 32 KB at 0x01FF8000, >=8.0.0-18) covers it (data RW, exec)
   debug: slot 0x08140000-...: payload MPU NO region (the staged copy would data-abort); documented Kernel9 region 2 (...) covers it
   perf: dry run: parsed and checked, NOT loaded
   ```
   This confirms the perf slot against Luma's payload MPU (a CP15 read, PROVEN by the log).
2. **Hook boot (owner decision, console only; flag file `arm`, no module flag).** The probe path (hook installed, LED probe) runs inside Kernel9, takes the snapshot at the first IRQ and counts `PXI_SYNC` changes for the session. A following boot (soft reboot first; a power cycle erases ITCM) logs from that snapshot:
   ```
   A0 live: snapshot found in ITCM, taken by the IRQ hook inside Kernel9 on a previous boot (c1 control 0x...)
   A0 live K9 region <0..7>: reg 0x... base 0x... size 2^n (... KB) ENABLED | dcache .. icache .. dbuf .. | apD .. apI ..
   A0 live K9 vs documented table (...): r0 match r1 match r2 match ... r7 match
   A0 live: TCM c9,c1,0 (DTCM) 0x... c9,c1,1 (ITCM) 0x...; timer control 0x.... x4; CFG9_EXTMEMCNT9 0x..
   A0 live: AXI WRAM 0x1FF80000 is NOT mapped by the live MPU
   A0 live mailbox: region <n> lies inside a lower region (candidate ...) | maps addresses no other region covers (NOT a candidate) | is disabled
   A0 live PXI: PXI_SYNC (0x10008000) at the first hook run 0x..., PXI_CNT 0x...; after 100 ticks 0x...; last 0x...; changes seen on N ticks: M
   ```
   Questions this answers (all INFERRED so far): is the live table the documented one (region 2, 2 MB, covers `0x08100000-0x0817FFFF`); are DTCM off and ITCM on after Kernel9 (c9 values, c1 bits 16 and 18); did `0x01FFA700` keep the snapshot (the `A0 live` line appearing at all proves ITCM survives the soft reboot); which region is a repurposing candidate for one uncached AXI WRAM line; do Process9 or `pxi` rewrite `PXI_SYNC` after boot (channel research T5).

## 8. Watchdog trip session (ARM9 heartbeat watchdog, patch 0009)

Branch `a9trip`, from `port3ds` 57c201eb. Code only: no console was used. Marks: **PROVEN** = read in a cited source file or document. **INFERRED** = our reasoning, not confirmed on the console. This session has one goal: show that the ARM9 reboots the console when the ARM11 game stops writing its heartbeat byte.

### 8.1 What was built

| Part | Where |
|---|---|
| ARM9 reader and trip, in the Kernel9 IRQ hook | `third_party/luma-watchdog/patches/0009-*.patch` (`wdprobe.c`, `linker.ld`), `src/wdhb.h` (state machine, `wd` flag parser), `src/wdprobe_a0.h` (`WdWd`, `WdTrip`, snapshot version 2) |
| Trip record read at the next payload boot | `wdTripReport()` in patch 0009, called at every payload boot after the SD card is mounted |
| Host test of the reader | `third_party/luma-watchdog/selftest/wdhb_selftest.c` (run by `build.sh`, 57 checks) |
| Game side: heartbeat writer | `port3ds/plat/a9hb.c` (switches `a9hb`, `a9hbstop`, `a9hbforce`) |

Only the flag word `wd` turns the watchdog on. Plain `arm` is unchanged. The `A0_VERIFIED` gate does not apply: it guards `on` mode of the ctrdk modules, not the probe hook. The gate was not changed.

### 8.2 Protocol (what the code does)

- The byte is the PXI_SYNC byte that the ARM11 sends to the ARM9. ARM11 side: PA `0x10163000`, bits 8-15. The game writes VA `0x90163001`. ARM9 side: bits 0-7 of `0x10008000`.
  - PROVEN: Luma's pxi sysmodule writes this byte as `*(vu8 *)(0x1EC63000 + 1)` (`sysmodules/pxi/source/PXI.h` lines 13-16). `0x1EC63000` is the kernel mapping of PA `0x10163000`.
  - PROVEN: Luma maps all physical memory below `0x30000000` at `PA | 0x80000000` for the ARM11 kernel (`k11_extension/source/main.c` lines 90-99, `docs/archive/ARM9_CHANNEL_RESEARCH.md` F4).
  - INFERRED: the game process may use that mapping (research T1, still open). The game checks it with `svcQueryMemory` first and turns itself off if the answer is no.
- Values. 0 = not started. 2..255 = heartbeat. 1 = clean exit. The game writes 2, 3, ... 255, 2, ... once per second. (The design text `v = (v % 254) + 2` gives even values only. The reader accepts any change, so it works with both. The host test checks both.)
- Reader (`wdhb.h`), one step per hook entry:
  - Waiting: the first value >= 2 is the baseline. A second, different value >= 2 arms the reader. A constant byte never arms it.
  - Armed: each change restarts the time. N seconds without a change (default 20, `wdNN` sets 5..120) is a trip.
  - Byte 1 when armed, or byte 0 when armed: off for ever.
  - **Change from the design:** a 1 or a 0 before the reader is armed only resets the baseline. Reason (PROVEN): the pxi sysmodule sends 1 and then 2 at its start (`sysmodules/pxi/source/main.c` lines 77 and 83), and it writes 0 to the register in `PXIReset` at its start and its end (`PXI.c` line 13, `main.c` lines 49 and 95). A "disarm on 1 at any time" rule would switch the watchdog off during boot. The expected byte after boot is 2 (the last handshake value). The game's first value is 2 as well. Its second value (3) arms the reader.
- Time base: ARM9 timer 2 at F/1024 (65456.6 Hz), 16 bit, free running, IRQ on overflow (every 1.0012 s). The hook adds `(value - last) & 0xFFFF` on every entry. The time is exact as long as the hook runs at least once per second. If it runs less often, the time runs slow and a trip comes late, never early (INFERRED from the 16 bit difference).
- Why timer 2 and not timer 3 (the old LED probe timer, IRQ 11). PROVEN (boot 2 log, section 5.1): at payload time timers 0, 1 and 3 had their IRQ bits set and timer 2 was stopped. Timer 3 may belong to Kernel9. Timer 2 is the only one that was free. The hook gives up (and records `fail` 1) if timer 2 runs, or its IRQ is enabled, at the first hook run.
- IRQ id of timer 2 = 10 (`1 << 10` in IF and IE). INFERRED from the documented sequence (timer 3 = 11, as the existing probe uses; PXI sync = 12). If it is wrong, the hook still runs at every other Kernel9 IRQ, but on a quiet console the time runs slow. The `A0 wd` line shows the hook time.
- Where the code runs: the hook (`wdprobeIrqC`) runs at every Kernel9 IRQ, not only at the timer IRQ. The idle WFI hook is not used (it is installed in `on` mode only).
- Trip, in this order (all in ITCM, in IRQ context, no call outside ITCM except two ITCM helpers):
  1. Write the trip record to FCRAM `0x25F00000`: the fields, then a copy of the live snapshot (`WdLive`, with the reader state), then the checksum, then the two magic words last.
  2. `ctrdkFlushAll()`: the boot ROM helper at `0xFFFF0830`. It cleans the D-cache and drains the write buffer. Luma's exception handler does the same before it reboots (`arm9_exception_handlers.c` line 108).
  3. `ctrdkMcuReboot()`: MCU register `0x20`, bit 2, three tries. It is the same register write as Luma's `I2C_writeReg(I2C_DEV_MCU, 0x20, 1 << 2)` (`arm9_exception_handlers.c` line 110). The code uses the restricted routine of the loader (`ctrdkMcuWrite`) and not Luma's `I2C_writeReg`, because it has bounded waits (a hung ARM11 may have left a transfer open) and it does not set the I2C IRQ enable bit. I2C is used on the trip path only.
  4. If the console does not reset, the hook tries again once per second.
- The trip record address `0x25F00000`:
  - PROVEN: Luma's exception dump is at `0x25000000` (`arm9_exception_handlers.c` line 31, `exceptions.c` line 139) and survives the same MCU reboot. Its largest size is about `0x182000` bytes (header, registers, stack and the optional 1.5 MB ARM9 memory dump), so it ends before `0x25182000`. Our record is 15 MB above that.
  - Our magic words are `WDTP` and `TRIP` (`0x57445450`, `0x54524950`). They differ from Luma's `0xDEADC0DE` and `0xDEADCAFE`, so stock Luma never reads our record as a dump.
  - PROVEN: Luma reads the payload file to `0x20001000` (`firm.c` lines 43 and 300). The loader staging (modules, `on` mode only) is at `0x22000000-0x23FFFFFF`. Nothing in the boot reaches `0x25F00000` before the payload runs. INFERRED: FCRAM keeps its content over the MCU reboot and over the stock Luma start (Luma's own dump feature relies on the same, but only for `0x25000000`).
  - INFERRED: Kernel9's MPU region 5 (documented: `0x20000000`, 128 MB or 256 MB, RW; section 5.2 item 1) covers `0x25F00000`. If it does not, the store is a data abort. Luma's handler then writes a normal exception dump and reboots the console. The reboot still happens.
  - The D-cache state of FCRAM under Kernel9 is not known (section 5.1). The flush helper makes it irrelevant.
- The next payload boot reads the record (in any mode, even without the flag file), checks the magic words and the checksum, writes the log lines of section 8.4, and clears the magic words.

### 8.3 Owner steps (one console session)

Needs: `build/luma-watchdog/x_ctrdk.firm` (sha256 in section 8.7), the game dev CIA from this branch (`tools/port3ds/build.sh --dev`), Debug mode on.

0. **Before:** back up `luma/config.ini`, `luma/dumps/` and `luma/sysmodules/` as in `third_party/luma-watchdog/README.md`. Remove the flag files `@sd/luma/ctrdk/debug` and `@sd/luma/ctrdk/perf`, or set them to `off` or `dry`. A module in `on` mode refuses the watchdog.
1. Copy `x_ctrdk.firm` to `@sd/luma/payloads/x_ctrdk.firm`.
2. Create `@sd/luma/watchdog_probe` with the text `arm wd` (trip after 20 s). For a first dry look, use `dry wd`: the log shows the plan and the line `heartbeat watchdog requested`, and nothing is patched.
3. Switch the console off completely (power off, not a restart). A power cycle clears the timer state of any earlier boot. Power it on **while holding X**. Check that Luma starts the payload (the Luma menu title with `ctrdk-wd-modified`).
4. Start the game dev CIA from the HOME menu with the switches `a9hb=1 a9hbstop=60`, and Debug mode on. Start it the same way as for `axiprobe=1`. Let the game run in a map. Do not open the Rosalina menu and do not press HOME.
5. Wait. The game writes its last heartbeat 60 s after the first one. The ARM9 trips 20 s later. The console switches the screens off and restarts about 80 s after the first `[A9HB] first heartbeat` line (plus or minus 2 s). Until then the game runs on (the frames continue, so the soft watchdog `wdog` does not fire).
6. **Hold X again from about 70 s after the first heartbeat until Luma shows the payload.** The record stays in FCRAM only until the first normal boot of Horizon overwrites it. If you do not hold X, the console starts the HOME menu. The reboot itself is still the proof, but the record is lost.
7. After the payload boot, power the console off. Read `@sd/luma/watchdog_probe.log` and the game log (`@sd/3ds/ttyd/`).
8. Controls (same session or the next):
   - **No false trip.** `a9hb=1` without `a9hbstop`: run 5 minutes (15 times the limit). The console must not restart. Then leave the game with the normal exit. The log shows `[A9HB] exit: wrote 1`. Wait 60 s in the HOME menu: no restart.
   - **HOME disarm.** `a9hb=1`, press HOME at once and stay there 60 s. The log shows `[A9HB] HOME/sleep: wrote 1`. No restart.
   - **Short limit.** Flag `arm wd5` and `a9hbstop=30`: the restart comes about 35 s after the first heartbeat.
9. **Remove:** delete `@sd/luma/watchdog_probe` and `@sd/luma/payloads/x_ctrdk.firm`. The next power on is stock Luma.

### 8.4 Expected log lines

Game log:

```
[A9HB] query va 90163000: result 00000000 base ... size ... perm 3 state ...      (perm 3 = read and write; another answer: "heartbeat off" follows)
[A9HB] PXI_SYNC (ARM11 side, VA 90163000) = 0000xx02 before the first write (bits 8-15 = byte to the ARM9 = 2, bits 0-7 = byte from it = N)
[A9HB] on: one value per second at VA 90163001, stop after 60 s (0 = never)
[A9HB] first heartbeat written: 2; PXI_SYNC reads 0000xx02 (bits 8-15 should be 2)
[A9HB] heartbeat value 60 (second 58)
[A9HB] a9hbstop: no more heartbeat after 60 s (last value 61); the game goes on, the ARM9 watchdog should trip
```

The byte before the first write should be 2 (the pxi handshake value). Any other value is a finding: send the log.

Payload log `watchdog_probe.log` of the first boot (arm mode):

```
wdprobe: flag file found, ... probe mode: ARM (the hook will be installed)
wdprobe: flag word 'wd': heartbeat watchdog requested, trip time 20 s (needs the word 'arm' as well)
wdprobe: hook installed: K9 IRQ handler 0x...
wdprobe: heartbeat watchdog ON: trip after 20 s (1309140 timer 2 ticks) without a change of the PXI_SYNC byte, once armed; timer 2 is the time base; trip record at FCRAM 0x25F00000
```

Payload log of the boot after the trip (the new file replaces the old one):

```
A0 trip: THE ARM9 HEARTBEAT WATCHDOG REBOOTED THE CONSOLE on the previous run (record at FCRAM 0x25F00000).
A0 trip: last heartbeat byte <61>, raw byte at the trip <61>, PXI_SYNC word 0x....3D..; armed at <t1> s, last change at <t2> s, trip at <t3> s (hook time, timer 2); limit 20 s; <n> changes while armed; reboot attempts at the copy time: 0
A0 live: snapshot found in the trip record (FCRAM), taken by the IRQ hook inside Kernel9 on a previous boot (c1 control 0x...)
A0 wd: limit 20 s, timer 2 start failure code 0 (0 ok, 1 busy at start, 2 changed later), hook time <t3> s, reader TRIPPED, off reason -, last value <61>, ...
A0 live K9 region <0..7> ...      (the live Kernel9 MPU: this answers the open questions of section 7.5 as a side effect)
A0 live PXI: PXI_SYNC (0x10008000) at the first hook run 0x..., ...
```

Checks: `t3 - t2` is 20 s (plus or minus 1 s). `n` is about 58. The hook time starts at the first Kernel9 IRQ, so `t3` is the time since boot: the boot-to-game time plus about 80 s.

If the snapshot also survived in ITCM, a second block `A0 live: snapshot found in ITCM` appears. That answers whether ITCM keeps its content over the MCU reboot.

### 8.5 What each failure means

| What you see | Meaning | What to do |
|---|---|---|
| `[A9HB] ... is not mapped read/write for this process: heartbeat off` | `svcQueryMemory` refuses `0x90163000` for the game process. The mapping may still work (the guard is conservative). Research T1 stays open. | Try `a9hbforce=1` once (a fault is a normal crash report). Send the `query` line. |
| `[A9HB] first heartbeat ... PXI_SYNC reads` shows bits 8-15 not equal to the value written | The register does not read back the byte the game wrote (write-only lane, or something rewrote it). The ARM9 view can still be right. | Look at the `A0 live PXI` line: it shows what the ARM9 saw. |
| The console never restarts and the `a9hbstop` line is in the log | The hook does not see the byte change, or the hook does not run, or the time runs slow. | Read the payload log of the NEXT boot (power cycle, hold X, flag `dry wd`). If ITCM survived, `A0 wd` shows the reader state and the hook time. `reader waiting` with `distinct 1`: the byte never changed on the ARM9 side (Process9 or pxi may rewrite it, or the lane is wrong). `fail 1 or 2`: timer 2 is not free. Hook time much below real time: the hook runs rarely (IRQ id 10 may be wrong). |
| The console restarts too early | Not possible by design: the time cannot run fast. | Send the log. |
| The console restarts, but there are no `A0 trip` lines and the HOME menu starts | X was not held in time, or FCRAM did not keep the record. | Repeat with X held from 70 s on. If it fails again, FCRAM does not keep the record. The reboot proof stands. The record needs another carrier (the ITCM block). |
| `A0 trip: record found ... not valid` | The record was half written (the console reset during the copy) or damaged. | Send the line. |
| The console restarts after a HOME press, a long load, or with the Rosalina menu open | The heartbeat stops by design in these cases. HOME and sleep write 1 first. The Rosalina menu and a hold of the game watchdog longer than N seconds do not. | Use `wdNN` with a larger N for such tests. |
| The screen stays black and the console does not restart when it should | The ARM9 stalls too (bus lock), or the reboot write failed (I2C). A later `A0 wd` line shows `reboot attempts`. | Power cycle. This is the "ARM9 dies too" answer of design section 2.3. |

### 8.6 Risks that this session decides

1. **Does the byte change reach the ARM9?** Process9 or the pxi sysmodule may rewrite the byte (channel research T5). Luma's pxi writes it only at its start and end (PROVEN, sources above). Process9 is closed source: unknown.
2. **Does the hook run when the ARM11 hangs?** The hook runs at every Kernel9 IRQ and at the timer 2 overflow IRQ. A hung ARM11 does not stop the ARM9 timers (INFERRED). This session does not hang the ARM11: the game only stops writing and runs on. A real hang is the next step.
3. **Is timer 2 free?** The `fail` code tells.
4. **FCRAM write at the trip.** A bus lock by the ARM11 or the GPU could stall this write. It is the first thing the trip does. The design accepts this (section 2.3).
5. **False trips.** Any stall of the heartbeat longer than N seconds restarts the console: a load that holds the game watchdog, the Rosalina menu, a debugger. The writer runs only with `a9hb=1`, Debug mode and a dev build. The ARM9 side runs only with `arm wd`.

### 8.7 Build result

Payload `x_ctrdk.firm` (`third_party/luma-watchdog/build.sh`, rc 0, both host self-tests pass): sha256 `a41e18137b9a4fd7efcb1d297c06ae604f4ae78dd9ae3ce7029bb3f285370058`.
Game dev build (`tools/port3ds/build.sh --dev`, rc 0, build #1380): `ttyd.cia` sha256 `6679147fef8dba615ba8c6e989451163cee50a193e24a8eaae32945b8fcc85c8`.
ITCM: the payload image ends at `0x01FF9D40` (it was `0x01FF9940`). The `perf` slot moved from `0x01FF9A00` to `0x01FF9E00` to make room (192 bytes gap). Free ITCM below the snapshot: `0x01FFA500-0x01FFA6FF` (512 bytes). The section 7.3 table shows the old numbers.

## 9. Arm boot 1 (2026-12-06): game did not start

Payload under test: patches 0001-0009, flag file text `arm wd`, N3DS. Labels: **PROVEN** = from a log, a cited source line or a host test. **INFERRED** = our reasoning.

### 9.1 What happened (PROVEN, from `watchdog_probe.log` and `loader.log` of that boot)

- Luma started the payload; the HOME menu came up; starting the game did nothing; the notification LED changed colour and blinked (the LED probe on timer 3 ran); no reboot; power-off was needed.
- Log: `flag word 'wd'`, `probe mode: ARM`, hook site `K9 0x08007B84` original `0xE5A05004`, `site ... now 0xE5805004`, `b site->0x01FF9260: OUT OF RANGE`, handler `0x08007700` (`E24EE004 E1A0D000 E14F0000 E200001F ...`), plan and installed trampoline `0x01FF9260` -> `0x08007708`, `heartbeat watchdog ON: trip after 20 s (1309140 timer 2 ticks)`.
- `loader.log`: both modules dry, `IRQ hook INSTALLED`, no module loaded.
- The arm log has no `A0 ...` survey lines: `patchK9A0Survey` returns at its first line when `armMode` is set (`if(!wantProbe || armMode) return 0;`, dry runs only). That was by design and is changed below.

### 9.2 The word at `0x08007B84` is not our change (PROVEN)

- Decode of the logged words (ARM, by hand): `0x08007B54 E1200072` bkpt #2; `E92D0030` push {r4,r5}; `E59F1058` ldr r1,[pc,#0x58] (literal `0x08007BBC`); `E3A00302` mov r0,#0x08000000; `E5801018 / E5801010 / E5801020 / E5801028 / E5801000` str r1,[r0,#0x18 / 0x10 / 0x20 / 0x28 / 0]; `E59F5050` ldr r5,[pc,#0x50] (literal `0x08007BD0`); `E5801008` str r1,[r0,#8]; `E1801C40` orr r1,r0,r0,asr #24; `E5A05004` **str r5,[r0,#4]!**. This is Kernel9 filling the ARM9 vector table at `0x08000000` with branch veneers: IRQ handler address at `0x08000004`.
- The site now holds `E5805004` (`str r5,[r0,#4]`, writeback gone). That is Luma v13.5 `patchArm9ExceptionHandlersInstall` (`arm9/source/patches.c` lines 540-571, pinned a50bf165): for every `str rD,[r0,#imm](!)` between `str r1,[r0]` and `mov r1,#0x40` it tracks r0 from `0x08000000` itself, turns the kept stores (`0x08000004` IRQ and `0x08000014` SVC) into absolute `str rD,[r0,#addr&0xFFF]` and `nop`s the rest. Because Luma replaces every store of that range with an absolute one, the dropped writeback is accounted for by Luma's own arithmetic. It runs on every Luma boot with exception handlers; the dry boots 1 and 2 logged the same `now 0xE5805004`. Our hook does not write this word (patch 0002 text: "the store site is not modified now"; the selftest line `Luma-normalised: r0 stays 0x08000000 (Luma rewrites every kept store this way)`).
- Not proven here: what Kernel9 does with r0 after `mov r1,#0x40` (no Kernel9 image is in the repo). Stock Luma users run the same rewrite, so it is not the cause. The log wording `site ... now` was misleading; it now says "this is LUMA's own stock rewrite".

### 9.3 Cause: the timer 3 LED probe (PROVEN code facts, INFERRED link to the stall)

- PROVEN (boot 2 log, section 5.1): timer 3 held `0xC3` (F/1024, IRQ on) at payload time. No armed probe had ever run before boot 2 (boots 1 and 2 were `dry`; Luma's own chrono writes `0x80`/`0x84`, section 5.2 item 3). So `0xC3` was written by Horizon (Kernel9 or an earlier session), not by our probe. Timers 0 and 1 held `0xC1` (F/64, IRQ), timer 2 was stopped.
- PROVEN (code, patch 0002/0005 `wdprobeIrqC`): the probe programs timer 3 with exactly `0xC3`, sets IE bit 11, and from then on treats timer 3 as its own as long as CNT matches `0xC3` and IE bit 11 is set; it then clears IF bit 11 and returns "fully handled" when no other enabled IF bit is set. When Kernel9 later writes `0xC3` itself (the value it used before), that check cannot see the difference: the probe keeps consuming IRQ 11, so Kernel9 never gets its timer 3 IRQ.
- INFERRED: Kernel9/Process9 use timer 3 IRQs for timeouts. The HOME menu runs without them; launching a title needs Process9 and loader calls that wait on timers, so the launch stalls. The LED kept blinking because the probe's own handler kept running. Evidence for: the stall began with the probe, timer 3 was used by Horizon with the same control word. Evidence against: none found. Not proven: no Kernel9 image is available to count references to `0x1000300C`; the `A0 timers` count lines never ran on the console (dry boot 2 predates patch 0007).
- Timer 2 (patch 0009) was a second hazard of the same kind: it enabled IE bit 10 and consumed IF bit 10. IRQ id 10 for timer 2 was INFERRED, and an IRQ source that Kernel9 might own is the wrong thing to consume. Timer 2 was stopped at payload time, which is the only evidence that it was free.
- IRQ return rules audited: the probe returned "handled" using a stale IF read taken before it cleared its own bit; fixed to re-read `IF & IE` (a pending Kernel9 bit now always reaches Kernel9). The stub restores all registers and `lr`, and forwards to the displaced words in the trampoline unchanged when it returns 0 (read of `wdprobe_asm.s`). No other IF bit is cleared anywhere.

### 9.4 Fix (patch 0010, `wdhb.h`, `build.sh`)

1. **`led` flag word.** The LED probe (timer 3, IE bit 11, IF bit 11) runs only with the word `led` in the flag file (`arm led`) or for an `on` module (its tick needs timer 3). `arm` and `arm wd` never write timer 3, IE or IF for it. The hook still runs its trampoline and the PXI/timer-2 reader. Parser: `wdParseLed` in `src/wdhb.h`, host-tested.
2. **Timer 2 without IRQ.** The heartbeat time base uses timer 2 with control `0x83` (run, F/1024, no IRQ). IE and IF are never written for it, no IRQ is consumed, `hook returns 0` for it. The hook already ran on every Kernel9 IRQ; the time is the sum of 16 bit differences, exact if the hook runs at least once per 1.0 s, slow (a late trip, never an early one) otherwise. Kernel9 has IRQs from timers 0 and 1 (IRQ bits set at payload time) and PXI; the real rate is INFERRED and shows in the `A0 wd ... hook time` line. If another owner reprograms timer 2 (control no longer `0x83`) the reader stops with `fail` 2.
3. **Log lines in arm mode.** Before the hook is installed the log now has `A0 timers (arm mode, payload time, read only): control ... x4`, `A0 timers: Kernel9 literal words ...` (counts and addresses), and `A0 IRQ: IE ... IF ...`; the first hook run snapshots the timer words at Kernel9 run time (existing `A0 live` lines on the next boot). A line `wdprobe: timer 3 probe: ON/OFF` states the mode.
4. The `site now` line says it is Luma's stock rewrite. README updated (flag words, patch 0010). `build.sh` also checks that `p3On` and `wdLimit` live in ITCM.

Build: `third_party/luma-watchdog/build.sh` rc 0; `wdprobe_selftest` PASS (0 failures), `wdhb_selftest` 61 checks 0 failed, `ctrdk_selftest` 1059 checks 0 failures; ITCM payload ends `0x01FF9C80` (perf slot `0x01FF9E00`, 384 bytes gap). `x_ctrdk.firm` sha256 `0de58ed271280b0f0853949fe64d291829af86280c38160b05700451be0d2855`.

### 9.5 Next console step (one session, two short boots)

Needs `build/luma-watchdog/x_ctrdk.firm` (sha above) at `@sd/luma/payloads/x_ctrdk.firm`. Same preparation as section 8.3 steps 0-1 (modules `off`). Power off completely between boots; hold X at power on.

- **Boot A: hook alone.** Flag file text `arm` (no `led`, no `wd`). Start the game from HOME and let it reach a map for a few seconds, then quit normally. Power off, read `@sd/luma/watchdog_probe.log`.
  - Expected lines: `flag file found ... probe mode: ARM`, `A0 timers (arm mode ...): control 0x00C1 0x00C1 0x0000 0x00C3` (if it differs, send it), `A0 timers: Kernel9 literal words ...`, `hook installed`, `wdprobe: timer 3 probe: OFF`.
  - Game starts: the cause is the timer 3 probe (the hook, the trampoline and Luma's rewrite are harmless). Continue with boot B in the same session.
  - Game does not start: the stall is NOT only timer 3. The hook entry itself is the next suspect (INFERRED risk, not checked: the stub pushes 7 words on the IRQ stack `sp_irq` before Kernel9's own entry code runs; the entry words are `sub lr,lr,#4`, `mov sp,r0` which suggests Kernel9 sets `sp` itself, so `sp_irq` may not be a valid stack). Send both logs; the next change would be a private ITCM stack in the stub.
- **Boot B: watchdog.** Flag file text `arm wd`. Do the trip session of section 8.3 (steps 4-8). Extra expected lines: `wdprobe: heartbeat watchdog ON ... timer 2 (no IRQ, only read) is the time base`; game starts; later `A0 wd: ... timer 2 start failure code 0 ... hook time <t>`.
  - `hook time` far below the real run time (for example 10 s hook time after 60 s): the hook is entered rarely, the time runs slow; send the line, the trip arrives late.
  - `timer 2 start failure code 1` or `2`: timer 2 is in use; the watchdog switched itself off; send the line.
  - Game does not start in B but did in A: timer 2 is used by Kernel9 or the extra reads are not harmless; send the logs.
- The LED blink is not needed. Use `arm led` only as a separate later test, never together with the game start before boots A and B passed.

## 10. Bench result for Boot A (2026-12-07, Corgi3DS, N3DS, not the console)

Details and run table: `docs/archive/ARM9_CORGI_BENCH.md` section 12. Payload: `x_ctrdk.firm` with patches 0001-0010 (the same file is `boot.firm`), owner NAND and Luma config, no console used. INFERRED = bench only, the bench has no real Kernel9 timer 3 behaviour proof.

- Flag `arm`: `A0 timers (arm mode ...)` control `0x00C1 0x00C1 0x0000 0x00C3`, `hook installed: K9 IRQ handler 0x08007700`, `timer 3 probe: OFF`. HOME Menu reached on both screens (frame 1200), 39 processes, 0 ARM9 aborts, IRQ ids as in step 0 (id 11 absent).
- Flag `arm wd5`: log `heartbeat watchdog ON`, no reboot and no trip in 2000 frames (no heartbeat writer in the bench).
- Flag `arm led`: `timer 3 probe: ON`, IRQ 11 asserted 30 to 33 times. The bench did NOT reproduce "starting a game does nothing": in step 0 as well as in `arm led` the launch script did not start an application, so the comparison is empty.
- App launch: the launch of System Settings started only in the `arm` runs (process `mset` at frame 793), then both screens stayed black. Cause not found; step 0 did not launch with the same script. So the bench shows neither that patch 0010 fixes the console bug nor that it breaks anything at HOME level. Next: section 12.6 of the bench document.
