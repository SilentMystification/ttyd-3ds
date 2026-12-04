# Luma3DS watchdog patches (ctrdk-wd)

This directory belongs to the ctr-devkit tool family (it is game-agnostic: no game names, title IDs or game paths; the flag files are under `sdmc:/luma/`). It stays in `third_party/` because it is GPLv3, not MIT.

Small patch series for [Luma3DS](https://github.com/LumaTeam/Luma3DS). Design: `docs/ARM9_WATCHDOG_DESIGN.md` (stages S1 and S3).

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
| `0004-A0-...` | Stage A0 survey (design `docs/ARM9_COPROCESSOR_DESIGN.md`): `patchK9A0Survey` in `wdprobe.c`, one call in `firm.c`, `wdprobeBusy` (ITCM timing loop) in `wdprobe_asm.s`. DRY RUN only (does nothing in `arm` mode or without the flag file) and read-only: it writes no byte of Kernel9, Process9 or the FIRM. Pure helpers: `src/wdprobe_a0.h` (host self-test). |

### A0 survey (dry-run log lines, all start with `A0`)

Written to `sdmc:/luma/watchdog_probe.log` (buffer 15000 bytes, the file stays below 16 KB; `LOG TRUNCATED` if full). One owner boot with the flag file `dry` answers these:

1. **MPU / FCRAM cacheability.** `A0 payload region n ...` lines: the CP15 MPU as it is at payload time (Luma's own setup, NOT Kernel9's), with the control register (bit0 MPU, bit2 D-cache, bit12 I-cache). `A0 K9 0x... mcr p15,0,rX,cN,cM,op2 <- value` lines: every `mcr p15,0,..` to c1/c2/c3/c5/c6/c9 found in the Kernel9 binary, with the value found by walking back over `mov/mvn/orr/add/sub #imm` and `ldr rX,[pc,#..]` (`unresolved` plus the 4 words before it if not found; at most 40 lines). `A0 K9 region n:` lines: the region table built from the resolved values (base, size, enable, D-cache/I-cache/D-buffer bit, data/instruction access permission nibble; `?` = not resolved), and `A0 K9: FCRAM 0x20000000 -> region n, dcache 1, ... data AP RW` lines for FCRAM (start, end O3DS, end N3DS), ARM9 RAM, IO, VRAM, AXI WRAM. Highest-numbered enabled region wins.
2. **ARM9 RAM use.** `A0 FIRM section n` (file offset, load address, size), `A0 Process9` (text/ro/data pages and sizes, bss, stack from the NCCH extended header), `A0 used:` ranges, `A0 candidate free:` ranges in 0x08000000-0x0817FFFF (O3DS window ends at 0x080FFFFF), and the total. Unverified until A1: Kernel9 `.bss`/heap/stacks and the Process9 heap are not known to this scan.
3. **Idle loop.** `A0 K9 WFI n at 0x... Rt rX, backward branch within 8 words: YES/no` for each `mcr p15,0,rX,c7,c0,4` in Kernel9 (at most 8), plus 8 words of context (4 before, the WFI, 3 after).
4. **ARM9 cycle rate.** `A0 cpu rate:` lines: 8000 iterations of a 68-cycle loop in ITCM (64 adds, subs, taken bne) timed with timers 0 and 1 cascaded at F/1 (67.027964 MHz), 3 runs, best used: loops/ms and the derived MHz (expect about 134; 67 if halved; the cycle model is good to about 6 %). Timers 0 and 1 are stopped again; if either already runs, nothing is measured.

### S1 guard

- File: `sdmc:/luma/dumps/autocontinue.dat` (the directory is created before the first write): magic word plus up to 8 MCU-clock times (seconds since 2000-01-01), one per automatic continue.
- Allowed only if fewer than 3 entries are younger than 10 minutes. Then the new time is written, and the boot continues.
- Stock behaviour (screen, wait for a key, A saves, other key powers off) is used instead if: 3 automatic continues are already within 10 minutes; the MCU clock is unreadable or invalid; the guard file cannot be written (CTRNAND mode, SD error); an entry is dated in the future (clock changed).
- Reset the guard: delete the file, or wait 10 minutes.
- **Limit of the held-button install:** stock Luma runs `detectAndProcessExceptionDumps` at the very start of boot, before it looks at the buttons. A payload `start_<button>.firm` is therefore never started on the boot that shows an exception dump, and S1 has no effect from there. S1 only works when this build is `sdmc:/boot.firm`. Keep the stock `boot.firm` as `boot_orig.firm` if you want that. S3 has no such limit.

### S3 probe

- Flag file: `sdmc:/luma/watchdog_probe`. Checked when Luma patches the firmware, once per boot. No flag file: nothing is patched, nothing runs.
- **Modes (the content of the flag file).** DRY RUN is the default: an empty file, the text `dry`, any other text, or a file that cannot be read gives a dry run. The patch then finds the hook site, the K9 IRQ handler and everything else, writes all of it to the log, and patches NOTHING (Kernel9 and ITCM stay untouched, the probe never runs). Only the word `arm` (any case, no `dry` in the file) installs the hook. Order for the next console boot: first a dry run, read `watchdog_probe.log` (real first 8 handler words, displaced words with PC independence, planned entry words and trampoline, `B/BL to handler+4`, and so on), and only if it all looks right change the file to `arm`.
- Dry run log lines: `mode: DRY RUN`, the 12 original words before the store site, the site word and its decode, the handler address, the handler's real words, `displaced word 0/1 = ..., PC independent: yes/NO`, `B/BL to handler+4: n, literal words equal to handler+4: n (both must be 0)`, `plan: handler words become ... ; trampoline ...`, and `DRY RUN: nothing was patched`. The same plan lines are written in arm mode before `hook installed`.
- Log file: `sdmc:/luma/watchdog_probe.log`, written at patch time (every boot with the flag file): `hook installed at K9 0x...` or the reason there is no hook (`pattern not found`, `no hook site`, `word at the site is ...`). Read it first if the LED never changes.
- Mechanism: Kernel9 installs its IRQ handler with one store to `0x08000004`. Evidence for the veneer layout: Luma's own `arm9ExceptionHandlerAddressTable` (`arm9/source/arm9_exception_handlers_asm.s`) lists the veneers in order IRQ, FIQ, SVC, undefined, prefetch abort, data abort, and `installArm9Handlers` (`exceptions.c`) writes veneer `i` as `ldr pc, [pc, #-4]` plus the handler address at `0x08000000 + 8*i`. So the address word of the IRQ veneer is `0x08000004` and that of SVC is `0x08000014` (Luma's `patchArm9ExceptionHandlersInstall` keeps exactly these two stores). A `b` from the store site (K9 `0x08007B84`) to ITCM is about 100 MB away and out of the +-32 MB ARM branch range (the first build wrapped the offset and crashed at `0x09FF8DA0`; `wdEncodeB` now refuses it). The patch therefore finds the Kernel9 IRQ handler (the value loaded into the stored register, `wdFindHandler`) and overwrites its first two words with `ldr pc, [pc, #-4]` plus the ITCM stub address; the two displaced words (checked PC independent, `wdPcIndependent`, and no `B`/`BL` or pointer anywhere in Kernel9 may target handler + 4, because that word becomes the stub address) run verbatim in an ITCM trampoline that jumps back to handler + 8. The store site is not modified. Luma's own rewrite already turns the store `str rD, [r0, #4]!` into the non-writeback form. `selftest/wdprobe_selftest.c` checks the helpers on the crash values at every build. On every IRQ the stub arms ARM9 timer 3 (prescaler F/1024, reload for 0.5 s, IRQ id 11) and its IRQ enable bit, handles the timer IRQ itself, and gives every other IRQ to Kernel9 unchanged.
- Patch order: Luma's `patchArm9ExceptionHandlersInstall` rewrites the same instructions (it may remove the search pattern). The hook site is therefore located before that call (`patchK9IrqHookLocate`, original code, with the same address arithmetic as Luma) and patched after it (`patchK9IrqHook`, where the kept store has the normal form `str rD, [r0, #4]`).
- Timer 3 ownership: before arming, the probe reads timer 3 control and the IRQ enable bit. If the timer already runs, or its IRQ is enabled, by someone else, the probe never arms and never touches the IRQ flag. Later, if the control or enable bit no longer match what the probe wrote, the probe stops. It clears the IRQ flag bit 11 only while it owns the timer.
- Visible signal: the notification LED (MCU register `0x2D`) alternates static magenta and off. **Restricted mode, the only mode:** the ARM9 cannot use a framebuffer marker. The Kernel9 MPU (3dbrew Memory_layout, "ARM9 MPU Regions") maps no VRAM (`0x18000000`) and no LCD/PDC registers (`0x10400000`) (IO is only `0x10000000` 128 KiB and `0x10100000` 512 KiB), so reading the framebuffer address or writing to the screen from the IRQ hook is a data abort. The LED shares I2C bus 2 (`0x10144000`) with the ARM11 i2c service, so the write is restricted: a custom routine without the I2C IRQ enable bit (Luma's `I2C_writeRegBuf` sets it and would raise IRQs the ARM11 driver does not expect), at most one write per 10 s, and only after the bus was idle in 4 consecutive 0.5 s polls. A transfer that the ARM11 starts during our write of about 3 ms cannot be excluded; a NACK or timeout ends our transfer.
- Reading the result at a black-screen hang: LED changed colour within the last 20 s = ARM9 (Kernel9 IRQ path, timer, I2C) still runs. LED steady or off for more than 20 s = ARM9 is stalled too, or the probe is stopped (check the log and the normal-play test first). No reset action.
- Do the normal-play test first: with the probe on, the LED must change colour every 10 s while the Home Menu or an application runs.

## Build

Needs docker, `git`, and network access to github.com (clone, firmtool download). Nothing is installed on the host.

```
third_party/luma-watchdog/build.sh
```

The script also fails the build if `__itcm_end__` is not below `0x01FFA800` (the ITCM stack), if a probe symbol is not in ITCM, or if the ITCM IRQ function `wdprobeIrqC` contains a call. Output (in `build/luma-watchdog/`, gitignored): `boot.firm`, and `start_x.firm` (a copy; `PAYLOAD_BUTTON=<button> build.sh` changes the name).
The first run builds a docker image (`ctrdk-luma-wd:<hash>`) and clones Luma3DS into `build/luma-watchdog/Luma3DS`.

## Install (held-button payload; `boot.firm` stays stock)

1. Back up `luma/config.ini`, `luma/dumps/`, `luma/sysmodules/` on the SD card.
2. Copy `start_<button>.firm` to `sdmc:/luma/payloads/start_<button>.firm`. Luma runs it when that button is held while powering on (a normal power on runs stock Luma). Example: `start_x.firm` for X. Check the button name against the README of the installed Luma release.
3. For S3: create the file `sdmc:/luma/watchdog_probe`. Empty or `dry` = dry run (log only). First boot: dry run, read the log. Then put the word `arm` in the file for the real probe.
4. Power on while holding the button. The Luma menu title (hold SELECT) shows `ctrdk-wd-modified` if the payload runs.

Installing as `sdmc:/boot.firm` instead (needed for S1): rename the stock file to `boot_orig.firm` first. Never delete the stock file.

## Remove

- Payload: delete `sdmc:/luma/payloads/start_<button>.firm`. The next power on is stock Luma.
- Probe only: delete `sdmc:/luma/watchdog_probe`.
- Guard state: delete `sdmc:/luma/dumps/autocontinue.dat`.
- If it is `boot.firm`: copy `boot_orig.firm` back to `boot.firm`. If the console does not boot at all, delete `sdmc:/boot.firm` on a PC: Boot9Strap then starts the NAND firmware (T: not yet tested on this console, see the design doc, section 4.2).

## Status

Built, not run (second review 2026-12-04: handler finder refuses a clobbered register, handler+4 reference check, 8-byte stack alignment in the stub, dry-run default). No test was done on a console or in an emulator. The items marked T in the design doc (section 8, points 2, 3, 4, 7) and the notes in `build.sh` / `wdprobe.c` are open until the first console test.
