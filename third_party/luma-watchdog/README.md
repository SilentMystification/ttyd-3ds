# Luma3DS watchdog patches (ctrdk-wd)

This directory belongs to the ctr-devkit tool family (it is game-agnostic: no game names, title IDs or game paths; the flag files are under `sdmc:/luma/`). It stays in `third_party/` because it is GPLv3, not MIT.

Small patch series for [Luma3DS](https://github.com/LumaTeam/Luma3DS). Design: `docs/archive/ARM9_WATCHDOG_DESIGN.md` (stages S1 and S3).

## Licence

This directory is **GPLv3** and separate from the MIT code of this repository. The full text is in `LICENSE-GPLv3`.
Luma3DS is GPLv3 with Additional Terms 7.b and 7.c. These terms stay in every file this series touches or adds:

- 7.b: legal notices and author attributions must be preserved. The patches do not remove any.
- 7.c: modified versions must be marked as different from the original. This series marks every build:
  the configuration menu title reads `Luma3DS v13.5-ctrdk-wd-modified configuration`, the exception screen reads
  `An exception occurred (Luma3DS + ctrdk-wd, modified version)`, and each new file has a "MODIFIED VERSION" notice.
  Do not report problems with this build to the Luma3DS authors.

The MIT code (ctr-devkit and the programs that use it) does not include any Luma source. The two are connected only by the documented
behaviour (files on the SD card, LED colours). The patches (`patches/*.patch`) and the pinned Luma source are the
"Corresponding Source" of the built firmware. If you give the built `.firm` to other people, give them this directory
and the pinned Luma3DS tag too.

## What is pinned

| Item | Value |
|---|---|
| Luma3DS | tag `v13.5`, commit `a50bf165f04f91c1bcf8a9384f773d4855cf50e1` (2026-11-01) |
| Base image | the devkitARM image of `tools/port3ds/docker/Dockerfile` (digest-pinned) |
| firmtool | TuxSH/firmtool commit `fdc7085c2394d87ce5dbdfecdf51423e1e7b00a1` (v1.4), SHA-256 checked |

The console's Luma version is not known (design doc, section 8, point 1). If it is not v13.5, change `LUMA_TAG` and
`LUMA_COMMIT` in `build.sh` and re-check that the patches apply. S3 patches Kernel9 by pattern; this is checked
against the firmware at boot (if the pattern is not found, nothing is patched).

## Patches

| File | What |
|---|---|
| `0001-S1-...` | `arm9/source/exceptions.c`. After an exception dump is found at boot: no key wait. Shows the screen 5 s, saves the dump file as before, continues the boot. Boot-loop guard (below). |
| `0002-S3-...` | New `wdprobe.c/.h/wdprobe_asm.s`, `linker.ld` (put the IRQ stub and its state in ITCM), `firm.c` (two calls around Luma's exception handler patch). ARM9 liveness probe, only if `sdmc:/luma/watchdog_probe` exists. |
| `0003-Mark-...` | Version marking for GPLv3 7.c (menu title, exception screen title). |
| `0004-A0-...` | Stage A0 survey (design `docs/archive/ARM9_COPROCESSOR_DESIGN.md`): `patchK9A0Survey` in `wdprobe.c`, one call in `firm.c`, `wdprobeBusy` (ITCM timing loop) in `wdprobe_asm.s`. DRY RUN only (does nothing in `arm` mode or without the flag file) and read-only: it writes no byte of Kernel9, Process9 or the FIRM. Pure helpers: `src/wdprobe_a0.h` (host self-test). |

| `0005-ctrdk-loader-...` | Module loader and dispatchers (section "ctrdk-loader" below). Changes only existing files: `linker.ld` (dispatcher code and state in ITCM), `firm.c` (one call `patchCtrdkLoader`), `wdprobe.c/.h` (timer 3 now ticks every 10 ms and calls `ctrdkTick`; the MCU write moved to `ctrdk_disp.c`; the module flags also decide the IRQ hook; `wdA0Free` = the A0 RAM map as a function). The new code is in `src/ctrdk_*`, copied into the Luma tree by `build.sh`. |
| `0006-A0-survey-v2-...` | A0 survey v2 (after the first real dry boot, `docs/archive/ARM9_A0_RESULTS_20261205.md`): the Kernel9 MPU setup is resolved by running the boot code on paper (`src/wdprobe_emu.h`), the CPU rate uses timers 2/3 (or 0/1, or reads a running pair), the WFI log shows the tight self-loop flag, log buffer 20000 bytes. Changes only `wdprobe.c`. |
| `0007-A0-survey-v3-...` | A0 survey v3 (after dry boot 2): the emulator follows `bx` / `mov pc` / `ldr pc` and forks on conditionals with unknown flags (`wdEmuExplore`), the log compares the result with the documented Kernel9 MPU table, dumps raw code words, counts timer and `EXTMEMCNT9` literals, reads `CFG9_EXTMEMCNT9` and the ITCM headroom, and measures the CPU rate with one stopped timer; log buffer 28000 bytes. Changes only `wdprobe.c`. |
| `0008-A0-live-Kernel9-snapshot-...` | Removes the boot-code emulator (patches 0006/0007 lines). The IRQ hook takes a read-only snapshot of the live Kernel9 CP15 MPU registers, attributes, TCM registers, timer control words and `PXI_SYNC` the first time it runs inside Kernel9 (ITCM, `0x01FFA700`); the next payload run logs it (`A0 live ...`) and says which region could be repurposed for one uncached AXI WRAM mailbox line. Changes only `wdprobe.c`. |
| `0009-ARM9-heartbeat-watchdog-...` | The ARM9 hard-hang watchdog (flag file words `arm wd`). The IRQ hook reads the PXI_SYNC byte that the game writes once per second (reader: `src/wdhb.h`, host-tested by `selftest/wdhb_selftest.c`), arms after two different values, and after N seconds (default 20) without a change it writes a trip record to FCRAM `0x25F00000`, cleans the D-cache and reboots the console through the MCU (reg `0x20` bit 2). The next payload boot logs the record (`A0 trip: ...`). Time base and IRQ source: ARM9 timer 2. Changes `wdprobe.c` and `linker.ld`. Without the word `wd` the probe behaves as before. Owner steps: `docs/archive/ARM9_A0_RESULTS_20261205.md` section 8. |
| `0010-arm-boot-1-fix-...` | Fix after arm boot 1 (the game did not start; docs/archive/ARM9_A0_RESULTS_20261205.md section 9). The timer 3 probe (LED, IRQ 11) now needs the flag word `led`; without it timer 3, IE and IF are never touched. The heartbeat time base (timer 2) runs without IRQ. Arm mode logs the `A0 timers` lines. |

### A0 survey (dry-run log lines, all start with `A0`)

Written to `sdmc:/luma/watchdog_probe.log` (buffer 20000 bytes, the file stays below 20 KB; `LOG TRUNCATED` if full). One owner boot with the flag file `dry` answers these:

1. **MPU / FCRAM cacheability.** `A0 payload region n ...` lines: the CP15 MPU as it is at payload time (Luma's own setup, NOT Kernel9's), with the control register (bit0 MPU, bit2 D-cache, bit12 I-cache). Kernel9's own MPU is not emulated any more (patch 0008 removed `wdprobe_emu.h`). It is read directly: the IRQ hook snapshots the live CP15 registers (`mrc` of c6 regions 0-7, c2, c3, c5, c1, c9) the first time it runs inside Kernel9, into ITCM `0x01FFA700`, and a later payload run logs it as `A0 live K9 region n ...`, `A0 live K9 vs documented table ...`, `A0 live mailbox: region n ...` and `A0 live PXI: ...`. Needs a boot with the hook installed (flag `arm`) followed by a boot that reads ITCM back; whether ITCM survives that reboot is UNVERIFIED (the log says `no hook snapshot` if not). `A0 K9 mcr 0x... ` lines: a static scan of the Kernel9 image for MPU related MCRs (value by walking back over `mov/mvn/orr/add/sub #imm` and `ldr rX,[pc,#..]`, `unresolved` plus the 4 words before if not found; at most 40 lines; the region table loop stays unresolved).
   (Old layout, first boot: `A0 K9 0x... mcr ...` for every MCR, and a region table from the resolved ones only; its FCRAM and ARM9 RAM 1 MB+ verdicts were invalid.) (base, size, enable, D-cache/I-cache/D-buffer bit, data/instruction access permission nibble; `?` = not resolved), and `A0 K9: FCRAM 0x20000000 -> region n, dcache 1, ... data AP RW` lines for FCRAM (start, end O3DS, end N3DS), ARM9 RAM, IO, VRAM, AXI WRAM. Highest-numbered enabled region wins.
2. **ARM9 RAM use.** `A0 FIRM section n` (file offset, load address, size), `A0 Process9` (text/ro/data pages and sizes, bss, stack from the NCCH extended header), `A0 used:` ranges, `A0 candidate free:` ranges in 0x08000000-0x0817FFFF (O3DS window ends at 0x080FFFFF), and the total. Unverified until A1: Kernel9 `.bss`/heap/stacks and the Process9 heap are not known to this scan.
3. **Idle loop.** `A0 K9 WFI n at 0x... Rt rX, backward branch within 8 words: YES/no, tight self-loop (wfi; b wfi): YES/no` for each `mcr p15,0,rX,c7,c0,4` in Kernel9 (at most 8), plus 8 words of context (4 before, the WFI, 3 after).
4. **ARM9 cycle rate.** `A0 cpu rate:` lines: 8000 iterations of a 68-cycle loop in ITCM (64 adds, subs, taken bne) timed with a cascaded timer pair at F/1 (67.027964 MHz), 3 runs, best used: loops/ms and the derived MHz (expect about 134; 67 if halved; the cycle model is good to about 6 %). A `timer control` line shows all four control words first. Pair choice: timers 2 and 3 if both are stopped; else 0 and 1 if both are stopped (we start and stop them); else a running pair that is F/1 + cascade is only read (reload value unknown, the result is checked for plausibility); else not measured. A running timer is never written.

### S1 guard

- File: `sdmc:/luma/dumps/autocontinue.dat` (the directory is created before the first write): magic word plus up to 8 MCU-clock times (seconds since 2000-01-01), one per automatic continue.
- Allowed only if fewer than 3 entries are younger than 10 minutes. Then the new time is written, and the boot continues.
- Stock behaviour (screen, wait for a key, A saves, other key powers off) is used instead if: 3 automatic continues are already within 10 minutes; the MCU clock is unreadable or invalid; the guard file cannot be written (CTRNAND mode, SD error); an entry is dated in the future (clock changed).
- Reset the guard: delete the file, or wait 10 minutes.
- **Limit of the held-button install:** stock Luma runs `detectAndProcessExceptionDumps` at the very start of boot, before it looks at the buttons. A payload `<button>_ctrdk.firm` is therefore never started on the boot that shows an exception dump, and S1 has no effect from there. S1 only works when this build is `sdmc:/boot.firm`. Keep the stock `boot.firm` as `boot_orig.firm` if you want that. S3 has no such limit.

### S3 probe

- Flag file: `sdmc:/luma/watchdog_probe`. Checked when Luma patches the firmware, once per boot. No flag file: nothing is patched, nothing runs.
- **Modes (the content of the flag file).** DRY RUN is the default: an empty file, the text `dry`, any other text, or a file that cannot be read gives a dry run. The patch then finds the hook site, the K9 IRQ handler and everything else, writes all of it to the log, and patches NOTHING (Kernel9 and ITCM stay untouched, the probe never runs). Only the word `arm` (any case, no `dry` in the file) installs the hook. Order for the next console boot: first a dry run, read `watchdog_probe.log` (real first 8 handler words, displaced words with PC independence, planned entry words and trampoline, `B/BL to handler+4`, and so on), and only if it all looks right change the file to `arm`.
- **Heartbeat watchdog (patch 0009).** Add the word `wd` (trip after 20 s) or `wdNN` (NN = 5..120 seconds) to the flag file next to `arm`, for example `arm wd` or `arm wd30`. `wd` without `arm` is a dry run; a number outside 5..120 turns the watchdog off; it is refused (and logged) if a ctrdk module is `on`, because both use timer 2. Plain `arm` is unchanged. The game writes the byte (port3ds switch `a9hb=1`), see `docs/archive/ARM9_A0_RESULTS_20261205.md` section 8 for the protocol, the trip record, the log lines and the owner steps.
- Dry run log lines: `mode: DRY RUN`, the 12 original words before the store site, the site word and its decode, the handler address, the handler's real words, `displaced word 0/1 = ..., PC independent: yes/NO`, `B/BL to handler+4: n, literal words equal to handler+4: n (both must be 0)`, `plan: handler words become ... ; trampoline ...`, and `DRY RUN: nothing was patched`. The same plan lines are written in arm mode before `hook installed`.
- Log file: `sdmc:/luma/watchdog_probe.log`, written at patch time (every boot with the flag file): `hook installed at K9 0x...` or the reason there is no hook (`pattern not found`, `no hook site`, `word at the site is ...`). Read it first if the LED never changes.
- Mechanism: Kernel9 installs its IRQ handler with one store to `0x08000004`. Evidence for the veneer layout: Luma's own `arm9ExceptionHandlerAddressTable` (`arm9/source/arm9_exception_handlers_asm.s`) lists the veneers in order IRQ, FIQ, SVC, undefined, prefetch abort, data abort, and `installArm9Handlers` (`exceptions.c`) writes veneer `i` as `ldr pc, [pc, #-4]` plus the handler address at `0x08000000 + 8*i`. So the address word of the IRQ veneer is `0x08000004` and that of SVC is `0x08000014` (Luma's `patchArm9ExceptionHandlersInstall` keeps exactly these two stores). A `b` from the store site (K9 `0x08007B84`) to ITCM is about 100 MB away and out of the +-32 MB ARM branch range (the first build wrapped the offset and crashed at `0x09FF8DA0`; `wdEncodeB` now refuses it). The patch therefore finds the Kernel9 IRQ handler (the value loaded into the stored register, `wdFindHandler`) and overwrites its first two words with `ldr pc, [pc, #-4]` plus the ITCM stub address; the two displaced words (checked PC independent, `wdPcIndependent`, and no `B`/`BL` or pointer anywhere in Kernel9 may target handler + 4, because that word becomes the stub address) run verbatim in an ITCM trampoline that jumps back to handler + 8. The store site is not modified. Luma's own rewrite already turns the store `str rD, [r0, #4]!` into the non-writeback form. `selftest/wdprobe_selftest.c` checks the helpers on the crash values at every build. On every IRQ the stub arms ARM9 timer 3 (prescaler F/1024, reload for 10 ms since patch 0005 (0.5 s before), IRQ id 11) and its IRQ enable bit, handles the timer IRQ itself, and gives every other IRQ to Kernel9 unchanged.
- Patch order: Luma's `patchArm9ExceptionHandlersInstall` rewrites the same instructions (it may remove the search pattern). The hook site is therefore located before that call (`patchK9IrqHookLocate`, original code, with the same address arithmetic as Luma) and patched after it (`patchK9IrqHook`, where the kept store has the normal form `str rD, [r0, #4]`).
- **LED probe needs the word `led` (patch 0010).** `arm` alone, or `arm wd`, installs the hook and does NOT touch timer 3 (arm boot 1: Kernel9 uses timer 3 with the control word the probe writes, the old ownership check could not tell the two apart, the probe swallowed Kernel9's IRQ 11 and the game did not start). Use `arm led` for the LED blink (diagnosis only, not together with a game launch until proven).
- Timer 3 ownership: before arming, the probe reads timer 3 control and the IRQ enable bit. If the timer already runs, or its IRQ is enabled, by someone else, the probe never arms and never touches the IRQ flag. Later, if the control or enable bit no longer match what the probe wrote, the probe stops. It clears the IRQ flag bit 11 only while it owns the timer. Warning: this check passes when Kernel9 itself writes the same control word 0xC3, so it does not prove that Kernel9 does not use the timer.
- Visible signal: the notification LED (MCU register `0x2D`) alternates static magenta and off. **Restricted mode, the only mode:** the ARM9 cannot use a framebuffer marker. The Kernel9 MPU (3dbrew Memory_layout, "ARM9 MPU Regions") maps no VRAM (`0x18000000`) and no LCD/PDC registers (`0x10400000`) (IO is only `0x10000000` 128 KiB and `0x10100000` 512 KiB), so reading the framebuffer address or writing to the screen from the IRQ hook is a data abort. The LED shares I2C bus 2 (`0x10144000`) with the ARM11 i2c service, so the write is restricted: a custom routine without the I2C IRQ enable bit (Luma's `I2C_writeRegBuf` sets it and would raise IRQs the ARM11 driver does not expect), at most one write per 10 s, and only after the bus was idle in 50 consecutive 10 ms polls (4 polls of 0.5 s before patch 0005). A transfer that the ARM11 starts during our write of about 3 ms cannot be excluded; a NACK or timeout ends our transfer.
- Reading the result at a black-screen hang: LED changed colour within the last 20 s = ARM9 (Kernel9 IRQ path, timer, I2C) still runs. LED steady or off for more than 20 s = ARM9 is stalled too, or the probe is stopped (check the log and the normal-play test first). No reset action.
- Do the normal-play test first (needs the word `led`): with the probe on, the LED must change colour every 10 s while the Home Menu or an application runs.

## ctrdk-loader: module loader and dispatchers (patch 0005)

Design: `docs/archive/ARM9_COPROCESSOR_DESIGN.md` sections 2, 3, 5, 7a. Protocol: `libs/ctr-devkit/include/ctrdk/arm9link_proto.h` (MIT, v1.0, the shared control block; this directory only reads it). The payload is a thin loader with two hook dispatchers. It contains no debugger and no performance code. The debugger is `debug.ctrdkmod`, the performance work will be `perf.ctrdkmod`. Any combination (none, debug, perf, both) boots; a module that is refused is logged and left out.

**Nothing of this is tested on a console.** What exists: the host self-test (`selftest/ctrdk_selftest.c`, 1000+ checks on the module format, allocator, idle planner and the whole debug module on a synthetic 128 MB FCRAM image with an access checker) and the build checks. The list of unverified items is at the end of this section.

### Files

| File | Where it runs | What |
|---|---|---|
| `src/ctrdk_api.h` | everywhere | slot table (UNVERIFIED), loader API (`CtrdkApi`), ITCM module table, timing constants |
| `src/ctrdk_mod.h` | patch time + host | `.ctrdkmod` format: parse and refusal rules, CRC32, slot check, allocator, Kernel9 pattern patches, flag file modes, file name rules |
| `src/ctrdk_idle.h` | patch time + host | idle hook planner (WFI sites, tight self-loop rule, three windows, jump target checks) |
| `src/wdprobe_a0.h` | patch time + host | A0 survey helpers (MCR decode, MPU model, free ranges, timer maths, live snapshot struct `WdLive`, `wdMpuRepurpose`) |
| `src/wdhb.h` | ITCM + host | heartbeat reader state machine and the `wd` flag word parser (patch 0009; `selftest/wdhb_selftest.c`) |
| `src/ctrdk_loader.c/.h` | patch time (main RAM) | flag files, module directory, parse, log, patches, FIRM section 3, ITCM table |
| `src/ctrdk_disp.c`, `src/ctrdk_asm.s` | ITCM | tick dispatcher, idle dispatcher and stub, restricted MCU write/reboot, timer 2 |
| `src/dbg_logic.h`, `src/mod/debug_mod.c` | ARM9 module | all logic of `debug.ctrdkmod` (host-tested), and its ARM946E-S binding |
| `src/mod/perf_mod.c` | ARM9 module | skeleton: attaches, alive counter |
| `src/mod/mod.ld`, `src/mod/modpack.c` | build | module linker script (`__mod_base` = slot base), host packer |

### SD card layout and flags

```
sdmc:/luma/ctrdk/modules/debug.ctrdkmod      module files (name = [a-z0-9_-]{1,24}.ctrdkmod)
sdmc:/luma/ctrdk/modules/perf.ctrdkmod
sdmc:/luma/ctrdk/debug                       flag file per module name: off / dry / on   (missing = off)
sdmc:/luma/ctrdk/perf
sdmc:/luma/ctrdk/loader.log                  written at every boot when the modules directory exists
sdmc:/luma/watchdog_probe                    the old probe flag (dry / arm), independent of the module flags
```

| Flag text | Effect |
|---|---|
| file missing, or `off` | module not read at all |
| `dry` (also: empty file, unknown text) | the file is read, parsed, CRC-checked, slot-checked; every Kernel9 pattern patch is checked (exactly one match); the IRQ hook site and the idle hook site are analysed and logged. **Nothing is written** to Kernel9, ITCM or the FIRM, nothing is loaded. |
| `on` | as dry, then the module is really loaded: Kernel9 patches applied, module image staged as FIRM section 3, ITCM table filled, IRQ hook (tick) installed, idle hook installed. **Refused (treated as dry) unless the payload was built with `A0_VERIFIED=1`.** |

`off` wins over `dry` wins over `on` when a flag file holds several words. The probe flag (`watchdog_probe`) keeps its meaning: `arm` installs the hook for the LED blink; the LED blinks only when the probe flag says `arm`, not because a module is on.

### Module format (`.ctrdkmod`, format version 1)

Little endian. `header (64 bytes) | patch table (16 bytes each) | patch pool | code image`. CRC-32 (IEEE, as zlib) over the whole file with the `crc32` field (offset 60) read as 0.

| Offset | Field |
|---|---|
| 0 | magic `CDKM` (0x4D4B4443) |
| 4 | u16 format version (1), u16 header size (64) |
| 8 | module id (`A9L_MOD_*`: 1 debug, 2 perf) |
| 12 | module version |
| 16 | load address (= link address = slot base) |
| 20 | code size (multiple of 4) |
| 24 | ARM9 RAM request in bytes from the load address (code + bss, >= code size) |
| 28 | ITCM request (v1: must be 0, nothing is grantable) |
| 32, 36, 40 | entry offsets from the load address: init (required), tick, idle (`0xFFFFFFFF` = none; at least one of tick and idle) |
| 44, 48 | tick budget, idle budget in microseconds (0 = default 20 / 100; at most 200 / 1000) |
| 52, 56 | patch count (max 16), patch pool bytes (max 4096) |
| 60 | CRC-32 |

Patch entry (16 bytes): u16 pattern length (4..256), u16 replacement length (multiple of 4), s16 write offset from the match start (multiple of 4, >= 0, offset + length <= pattern length), u16 flags (0), u32 pattern offset and u32 replacement offset into the pool. Every pattern must match **exactly once** in the Kernel9 image, or the module is refused; patches of one module are applied all or nothing.

Refusal reasons (logged as text): file too short, bad magic, unknown format version, bad header size, file size does not match the header, bad CRC32, unknown module id, budget out of range, bad alignment, bad entry offset, bad RAM request, ITCM request, bad patch table, load address or size does not fit the slot, overlaps another module, no free module entry, module id loaded twice, pattern not found, pattern found more than once, slot not inside the ARM9 RAM ranges computed from this firmware.

### Allocation (fixed table)

One slot per module id in `ctrdk_api.h`; the module is linked to its slot base (`build.sh` takes the base from the same header). Defaults. The debug slot is an **UNVERIFIED guess** at the top of the N3DS ARM9 RAM window, and stays unreachable for `on` mode (see the correction below). The perf slot is in the free ITCM slice (documented Kernel9 region 1, `docs/archive/ARM9_A0_RESULTS_20261205.md` section 7):

| Module | Base | Size |
|---|---|---|
| debug | 0x08140000 | 0x30000 (history ring 128 KB + state ~16 KB + code ~13 KB) |
| perf | 0x01FF9E00 (ITCM; 0x01FF9A00 before patch 0009) | 0x700 (perf needs 0x660) |

The loader refuses a module whose load address is not its slot base, whose request exceeds its slot, whose slot overlaps an earlier grant, or (in `on` mode) whose slot is not inside one of the "candidate free" ranges that the A0 code (`wdA0Free`) computes from the firmware being booted. To change a slot after reading the A0 log: `CTRDK_CFG_EXTRA='#define CTRDK_SLOT_DEBUG_BASE 0x...u' A0_VERIFIED=1 build.sh` (the modules and the loader are built from the same numbers).

### How a loaded module gets into ARM9 RAM

At the end of Luma's NATIVE_FIRM patching the loader fills FIRM section 3 (unused in NATIVE_FIRM): the module images, with the bss zero-filled, are staged in FCRAM at 0x23000000 (module files are read to 0x22000000 + n * 0x40000 first) and described as one section from the lowest slot base to the end of the highest module. Luma's chainloader copies all four sections to their load addresses before it starts Kernel9, so the module is in place before Kernel9 runs and the bss is already zero. No byte of Kernel9's own sections is touched except by the module's pattern patches.

**Correction after dry boot 2 (`docs/archive/ARM9_A0_RESULTS_20261205.md` section 5):** Luma's chainloader copies the sections under Luma's own MPU, which maps only `0x08000000-0x080FFFFF` (`start.s:79`, and the boot log), and the N3DS extra RAM at `0x08100000+` is hidden until Kernel9's crt0 writes `CFG9_EXTMEMCNT9` (3dbrew). The slots `0x08140000` and `0x08170000` are therefore NOT reachable by this delivery path: the copy would data-abort. The loader now logs the slot against the payload MPU and refuses such a slot in `on` mode. The chosen replacement (stage in FCRAM, copy from the first ITCM tick after checking `EXTMEMCNT9` and the MPU) is described in section 5.4 of that document and is not implemented.

**ITCM slot (patch 0008 era).** A slot inside the free ITCM slice (`perf`, `0x01FF9E00`) needs no run-time copy: ITCM is inside Luma's payload MPU (region 2 `0x01FF8000` 32 KB, boot log) and in the documented Kernel9 region 1, so the staged FIRM section 3 copy works. In `on` mode the loader also refuses a slot that no documented Kernel9 region covers, and checks the slot against the free ITCM range `__itcm_end__` to `0x01FFA700`. `debug` stays out of `0x08100000+` (refused in `on` mode) until its size plan (A0 results section 7.4) is done and the run-time copy exists.

### Dispatchers (ITCM)

* **Tick.** The existing Kernel9 IRQ hook (S3) calls `wdprobeIrqC` on every IRQ. Timer 3 now fires every **10 ms** (it was 0.5 s; the LED counters were rescaled, the LED still changes every 10 s). Each timer 3 IRQ calls `ctrdkTick`, which calls every module's `mod_tick()`. First tick: take timer 2 (only if nobody else uses it; otherwise the dispatcher is FAILED and no module runs), then call `mod_init(api)` once.
* **Budget.** Timer 2 (F/64, 1047 ticks per ms, 16 bit) is read before and after every call. Tick budget default 20 us (`debug.ctrdkmod`: 50 us), idle budget default 100 us, both from the header. A call over budget is counted (`tickOverruns` / `idleOverruns` in the ITCM table; `debug.ctrdkmod` mirrors them into `module[].status`: bits 16-23 tick, 24-31 idle, 0x400 = switched off) and the module is **skipped for the next tick** (idle: the next 8 idle calls). 16 consecutive overruns switch the module off. The budget is measured after the call (there is no preemption): a module must keep itself inside its budget.
* **Idle.** The idle hook is planned with the A0 logic: exactly one WFI (`mcr p15,0,rX,c7,c0,4`) with a short loop around it, or, when several have one, exactly one tight self-loop (`wfi` then an unconditional `b` to the WFI or up to 2 words before it; first dry boot: the idle thread at `0x08006B40`, while the second WFI at `0x0800A100` is a sleep path; the log line `idle hook: chosen WFI ... (tight self-loop)` names the choice), and one of three two-word windows (WFI + next word, WFI + unconditional B, previous word + WFI) whose second word is not a jump target. Hook = the same absolute-jump mechanism as the IRQ hook (`ldr pc,[pc,#-4]` + stub address; an ARM B cannot reach ITCM). The stub keeps all registers and the flags, calls `ctrdkIdleC` and runs the displaced words in an ITCM trampoline. `ctrdkIdleC` calls each module's `mod_idle(budget_us)` at most once per `4 * budget` (25 % duty) **with IRQs masked** (tick and idle share the module state and must not interleave); the added IRQ latency is at most the idle budget. In dry mode the chosen site and window are only logged.
* **Safety.** ITCM code may not call libc, libgcc or any code outside ITCM; `build.sh` checks the disassembly (allowed: calls between the dispatcher functions, `blx rN` only in the dispatchers). The ITCM limit check (`__itcm_end__ < 0x01FFA800`) stays, and `__itcm_end__` must also be at or below the perf slot base `0x01FF9E00`; this build ends at 0x01FF9D40.

### debug.ctrdkmod

All of it is `src/dbg_logic.h`, run by the self-test on a synthetic FCRAM.

* **Discovery.** Idle slices scan the whole FCRAM at 4 KB steps for the 8-word magic; a hit is accepted only if all 8 words, the major version, the block size and `self_phys == address` match (false matches, copies at another address, other versions are skipped). A pass that finds nothing pauses 1 s. The tick re-checks magic, `self_phys` and `generation` every 10 ms; when the magic is cleared (exit controller) or the generation changes, the module detaches (stops acting), checks the same address first, then scans again.
* **Mirror rule (ARM11 client note).** The game's cache clean of a line can write back a stale copy of an ARM9-written word (in-ring tail, out-ring head, `ack_seq` share lines with game words). So the ARM9 keeps its own fields in ARM9 RAM (in-ring tail, out-ring head and drop count, `ack_seq`, `ack_result`, all `a9_*` words, the module slot) and **never reads them back**; the block holds write-only mirrors that every tick rewrites (invalidate the line, store, clean). The self-test fails on any read of such a word and on any store into a game-owned word.
* **Status.** `a9_alive` (counts ticks with a valid block, written last), `a9_version` (loader version), `a9_ticks_per_ms` (1047: the **nominal** rate of timer 2; the ARM9 cannot measure it against the ARM11), `a9_idle_us` (idle time used in the last second), `a9_action`, `a9_history_fill`, `heap_bad_*`, `module[]` slot (id written last).
* **Recorder.** `A9L_F_RECORDER`: the in-ring is drained in idle slices (at most 8 KB per call) into a 128 KB history ring in ARM9 RAM. PAD records and a ring-end gap of less than 8 bytes are skipped (the reader accepts both, because a 4-byte gap cannot hold a PAD header). A corrupt record size drops the rest of the ring and is counted (`status` 0x200).
* **Statistics.** `A9L_F_STATS`: `A9L_R_FRAME` records (stage 0 = whole frame) build 1 ms histogram bins, per-stage sums and maxima (ARM11 ticks to microseconds with a fixed-point constant), `A9L_OP_STATS` writes an `A9lStats` record to the out-ring (p50/p95/p99 from the histogram, interpolated inside the bin, the last bin answers `max_us`) and resets the window.
* **Requests.** `A9L_OP_HISTORY` (last N bytes from a record boundary, in 4088-byte `A9L_R_HISTORY` records, resumes when the out-ring is full), `A9L_OP_STATS`, `A9L_OP_TEST_HANG` (status only for 2 s, never dumps). `ack_result` is written before `ack_seq`.
* **Heap guard.** `A9L_F_HEAPAUDIT`: the guard table (at most 8192 entries; entries outside FCRAM are ignored) is scanned in slices, restarted when `guard_seq` changes, one pass per 100 ms. The first mismatch sets `heap_bad_index/value` and `A9L_ACT_HEAP_BAD` until the game changes the table.
* **Hang.** Every tick, if `A9L_F_HANG_DRY` or `A9L_F_HANG_DUMP` is set and the magic is valid: all heartbeats that are non-zero (0 = role unused) must be unchanged for more than `hang_limit_ms` (0 = 3000, clamped to 500..600000), and `A9L_F_PAUSED` is not set (while paused the clocks restart). `HANG_DRY` (also when both flags are set): `a9_action = A9L_ACT_HANG_SEEN` only, nothing else. `HANG_DUMP` alone: write the dump, clean the D-cache (boot ROM helper `0xFFFF0830`, as Luma's exception handler does), request the MCU reboot (reg 0x20 bit 2, the restricted I2C routine, 3 tries).
* **Dump** (FCRAM 0x25000000, Luma v13.5 `ExceptionDumpHeader`, verified field by field by the self-test against a copy of Luma's `types.h` struct and the rule of `detectAndProcessExceptionDumps`: both magic words and processor 9 or 11): header (40 bytes: magic `0xDEADC0DE 0xDEADCAFE`, version 1.3, processor 9, core 0, type 3, `totalSize` = exact bytes, register dump 68, code 0, stack 0, additional data = the rest), 17 register words (R0 `"HANG"`, R1 reason, R2 `hang_limit_ms`, R3 `frame`, R4 `heartbeat[0]`, CPSR 0x13), then the additional data: `A9lDumpHdr`, a copy of the block (game words from FCRAM, ARM9 words from the private state), the game's crash ring (`crash_phys/crash_size`, at most 64 KB, moved with memmove semantics because the source may lie in the dump area), and the newest history records (at most 128 KB, whole records, PAD removed). Stock Luma then shows the screen at the next boot and saves `luma/dumps/arm9/crash_dump_NNNNNNNN.dmp` after the A key (design section 5); this fork's S1 auto-continues only when it is `boot.firm`.

### perf.ctrdkmod

Skeleton only: attaches to the block with the same scan rules, takes its own `module[]` slot (id 2), counts an alive value in idle calls. It proves composition (both modules in the table, separate slots, separate RAM). No no3d, core 3 or offload code.

### UNVERIFIED until A0 / console data (the reason `on` mode needs `A0_VERIFIED=1`)

1. The two RAM slots: not checked against Kernel9 `.bss`/heap/stacks or the Process9 heap. The runtime check only uses the same "candidate free" estimate as the A0 survey.
2. FIRM section 3 as a delivery path: Luma's chainloader copies four sections in a loop (read in `chainloader.c`), but no console boot has confirmed that nothing between the patching and the launch ignores or rejects a fourth section.
3. The idle hook site: one WFI with a loop in Kernel9 is expected; the stack depth and the IRQ state of that context are unknown (the module uses at most ~512 bytes and the dispatcher masks IRQs itself).
4. Timer 2 and timer 3 are free under Kernel9 and Process9 (checked at run time only for "enabled by somebody": if not, the dispatcher gives up). Boot 2 saw timer 3 running (`0xC3`) at payload time; whether that is a leftover of an earlier armed probe or Kernel9 itself is open (the survey now counts literal references to each timer register). Arm boot 1 settled it for timer 3: no armed probe had ever run before boot 2, so the `0xC3` came from Horizon, and the game stopped starting with the probe on. Timer 2 now runs without IRQ.
5. ARM946E-S D-cache behaviour for FCRAM (allocate on read miss only, 32-byte lines) and the cacheability of FCRAM in the Kernel9 MPU. The code does invalidate-before-read, store, clean-after-write on every access, which is correct under both readings, but only the console shows it.
6. The boot ROM flush helper at 0xFFFF0830 is reachable from Kernel9's MPU (Luma uses it from its exception handler).
7. MCU reboot register 0x20 while the ARM11 may hold the I2C bus.
8. Slot/ITCM budgets: see the ITCM map in `src/ctrdk_api.h` (payload to 0x01FF9D40, perf slot 0x01FF9E00-0x01FFA4FF, free 0x01FFA500-0x01FFA6FF, live snapshot 0x01FFA700-0x01FFA7FF, ITCM stack from 0x01FFA800). The `debug` module cannot go into ITCM (13080 bytes of code alone); its size plan is in `docs/archive/ARM9_A0_RESULTS_20261205.md` section 7.4.

Self-test coverage (host): module header parse, CRC, every refusal, allocator overlap/duplicate/full/free-range refusals, Kernel9 pattern patches (once, none, twice, all-or-nothing), flag parsing, idle planner (three windows, jump-target refusal, no loop, two loops), magic scanner (false matches, stale generation, magic cleared, new process), ring drain (PAD, wrap, 4-byte gap, corrupt records), statistics and percentiles, guard scan, hang decision (stale, PAUSED, unused roles, limit clamp, dry/dump/both), dump layout against Luma's struct and validation rule (including a crash ring and a block that lie inside the dump area), requests, a **stale-mirror overwrite** of tail, ack_seq, ack_result, out head, a9_alive, and the cache rules (every ARM9 read of game data after an invalidate, no read of own fields, no store into game fields).

### Liveness check of the slots (A1 plan, not implemented)

At payload time the survey cannot see runtime use of the candidate RAM `0x08125D0C`-`0x0817FFFF` (Kernel9 bss, heap, stacks, Process9 heap). In dry mode no module is loaded, so no module code can sample the RAM at runtime. The proof needs a boot where our code runs, so it is planned for A1:

1. **First `on` boot, read before write.** At its first tick the debug module reads 16 words spread over its own slot range, reads them again at 1 s and at 60 s, and counts the words that changed (`slot sample: n of 16 changed`, kept in the debug ring and in the A9L block that the ARM11 side reads). A changing word means someone else uses the range. Equal words do not prove the range is free (read-only data looks the same), so this only finds clear conflicts. The module is linked into that slot, so its own image is excluded from the sample. The sampler is about 25 lines in `debug_mod.c` and is host-testable with `dbg_logic.h`.
2. **Canary mode (write), new flag text `canary`. Never the default.** Mode order: `off`, `dry`, `canary`, `on`. In `canary` the loader writes a pattern (`0xC0DE0000 | word index`) into the planned slot ranges at patch time, loads no module and installs no hook; the IRQ tick only compares the pattern at 1 s and 60 s and reports the changed-word count. The report needs an ARM11-side reader (A1), because a runtime ARM9 SD write is not available. Not built here: the reader does not exist yet.

Until one of these has run on a console, slot liveness stays UNVERIFIED, `A0_VERIFIED` stays off, and `on` mode stays refused.

## Build

Needs docker, `git`, and network access to github.com (clone, firmtool download). Nothing is installed on the host.

```
third_party/luma-watchdog/build.sh
```

The script runs two host self-tests (`wdprobe_selftest`, `ctrdk_selftest`; a failure stops the build) and fails the build if `__itcm_end__` is not below `0x01FFA800` (the ITCM stack), if a probe or loader symbol is not in ITCM, or if the ITCM code calls anything outside the allowlist (see the dispatcher section). It then builds the two modules (arm-none-eabi-gcc, `-mcpu=arm946e-s -marm -ffreestanding`, linked to the slot base, no undefined symbol allowed) and packs them with `modpack`. Output (in `build/luma-watchdog/`, gitignored): `boot.firm`, `x_ctrdk.firm` (a copy; `PAYLOAD_BUTTON=<button> build.sh` changes the name), `debug.ctrdkmod`, `perf.ctrdkmod`.
The first run builds a docker image (`ctrdk-luma-wd:<hash>`) and clones Luma3DS into `build/luma-watchdog/Luma3DS`.

`A0_VERIFIED=1 third_party/luma-watchdog/build.sh` builds the same sources with `on` mode possible. Do that only after the A0 log (`sdmc:/luma/watchdog_probe.log`, lines `A0 ...`) confirmed the slot table in `src/ctrdk_api.h`, the idle hook site (`sdmc:/luma/ctrdk/loader.log`, line `idle hook: chosen WFI ...`), and the FIRM section 3 path.

## Install (held-button payload; `boot.firm` stays stock)

1. Back up `luma/config.ini`, `luma/dumps/`, `luma/sysmodules/` on the SD card.
2. Copy `<button>_ctrdk.firm` to `sdmc:/luma/payloads/<button>_ctrdk.firm`. Luma matches `payloads/<button>_*.firm`: holding that button while powering on runs it (a normal power on runs stock Luma). Example: `x_ctrdk.firm` for X. The START button opens Luma's chainloader picker (a list of the payloads), also works for any file name. Check the button name against the README of the installed Luma release.
3. Modules (dry first): copy `debug.ctrdkmod` / `perf.ctrdkmod` to `sdmc:/luma/ctrdk/modules/`, create `sdmc:/luma/ctrdk/debug` (and `perf`) with the text `dry`, boot once, read `sdmc:/luma/ctrdk/loader.log` and `watchdog_probe.log`. `on` works only with an `A0_VERIFIED` build.
3b. For S3: create the file `sdmc:/luma/watchdog_probe`. Empty or `dry` = dry run (log only). First boot: dry run, read the log. Then put the word `arm` in the file for the real probe.
4. Power on while holding the button. The Luma menu title (hold SELECT) shows `ctrdk-wd-modified` if the payload runs.

Installing as `sdmc:/boot.firm` instead (needed for S1): rename the stock file to `boot_orig.firm` first. Never delete the stock file.

## Remove

- Payload: delete `sdmc:/luma/payloads/<button>_ctrdk.firm`. The next power on is stock Luma.
- Probe only: delete `sdmc:/luma/watchdog_probe`.
- Modules: delete the flag files `sdmc:/luma/ctrdk/debug` and `perf` (missing = off), or the module files.
- Guard state: delete `sdmc:/luma/dumps/autocontinue.dat`.
- If it is `boot.firm`: copy `boot_orig.firm` back to `boot.firm`. If the console does not boot at all, delete `sdmc:/boot.firm` on a PC: Boot9Strap then starts the NAND firmware (T: not yet tested on this console, see the design doc, section 4.2).

## Status

Dry boots 1 and 2 done on the N3DS (2026-12-05, 2026-12-06): payload, loader and survey ran, nothing patched; logs and analysis in `docs/archive/ARM9_A0_RESULTS_20261205.md`. Patch 0008 (live snapshot, no emulator) and the perf-in-ITCM slot are built and host-tested only; they have not run on a console. Patch 0006 and the idle planner change answer it and are built and host-tested only. Before that: built, not run. ctrdk-loader (patch 0005, modules, dispatchers): built and host-tested only, see its UNVERIFIED list. S3 and A0: built, not run (second review 2026-12-04: handler finder refuses a clobbered register, handler+4 reference check, 8-byte stack alignment in the stub, dry-run default). No test was done on a console or in an emulator. The items marked T in the design doc (section 8, points 2, 3, 4, 7) and the notes in `build.sh` / `wdprobe.c` are open until the first console test.
