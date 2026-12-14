# ARM9 payload test bench with Corgi3DS (corgibench)

Status: 2026-12-06. The bench is built and the tools are tested with dummy files. It has NOT been run with real console files
(none are on this host yet), so every statement about what boots is UNVERIFIED until the owner steps in section 4 are done.

Purpose: before a Luma payload change (hook install in Kernel9, timers, IRQ rules, the `third_party/luma-watchdog` build) goes on
the console, check offline that the chain still reaches the HOME Menu and still starts an application. The console is not touched.

## 1. What it is

[Corgi3DS](https://github.com/PSI-Rockin/Corgi3DS) (GPLv3, last commit 2020, pinned `38d3d38`) is a low-level 3DS emulator. It runs the
real `boot9` and `boot11` ROMs, reads a NAND dump, runs Kernel9 / Process9 / NATIVE_FIRM, and emulates the ARM9 timers, the ARM9 interrupt
controller, ITCM/DTCM, the SD/NAND controller (`emmc`), the AES/SHA/RSA engines, the MCU on I2C, and the HID pad register. Its README says it boots
B9S and then an ARM9 payload from an SD image, and that it reaches the HOME Menu and some games.

Chain that the bench should run (all steps UNVERIFIED until section 4 is done):

```
boot9 -> NAND FIRM0 (B9S, from the owner's NAND dump) -> sdmc:/boot.firm (Luma, from our SD image)
      -> button X held -> sdmc:/luma/payloads/x_ctrdk.firm (our payload) -> NATIVE_FIRM -> HOME Menu
```

Facts read in the Corgi3DS source (file: what):

| Topic | Finding |
|---|---|
| Inputs | `--boot9`, `--boot11` (64 KB ROMs), `--nand` (GodMode9 dump), `--sd` (raw SD image), `--autoload` (cart), `--autoload-nocart`. Paths are also stored in `~/.config/CorgiCorp` (the bench redirects this with `XDG_CONFIG_HOME`). |
| SD image | `emmc.cpp`: the file is the whole card (sector 0 = MBR). It is opened read/write, so the bench always works on a copy. B9S and Luma read it with their own FAT driver, so the image needs an MBR and a FAT32 partition: `make_sd.py` writes that. |
| OTP / CID | `parse_essentials`: read from `essential.exefs` at NAND offset 0x200. No separate OTP file. The NAND dump must come from a recent GodMode9. |
| N3DS | `emmc.is_n3ds()`: true if a partition crypt type at NAND offset 0x118..0x11F is 3. Then `emulator.cpp` uses 4 ARM11 cores, ARM9 RAM 1.5 MB (`0x08000000`, so `0x08100000..0x0817FFFF` IS mapped), FCRAM 256 MB, a 4 MB QTM RAM. Otherwise Old3DS: 2 cores, ARM9 RAM 1 MB, FCRAM 128 MB. |
| `CFG9_EXTMEMCNT9` (0x10000200) | Read returns 0 ("New3DS memory hidden"); write is ignored (comment: "we do O3DS for now"). The extra ARM9 RAM is mapped no matter what the register says. |
| Logging | Everything is `printf` to stdout: `FRAME n` per frame, `[Int9] Assert IRQ: n`, `[Int9] IE/IF`, `[I2C_MCU] Unrecognized write register $xx`, and so on. No ARM9 PC trace, no headless mode, no frame limit in the original. |
| MCU | `i2c.cpp`: register 0x20 bit 0 = power off (fatal in the emulator), bit 2 = reboot (the emulator resets, FCRAM is NOT kept). Register 0x2D (LED) is "unrecognized write": it shows in the log, so an LED blink of the probe can be seen as log lines. |
| Input | Qt keys only (X key = A button, S = X button, ...). No way to hold a button at boot in the original. |

## 2. Patches (tools/corgibench/patches/)

Corgi3DS is not copied into the repo. `tools/corgibench/build_corgi.sh` clones it into `build/corgi3ds` (git-ignored), checks out the pinned
commit and applies these patches. The patches are derived from Corgi3DS and so are GPLv3; the scripts and this document are MIT like the rest of the repo.

| Patch | What |
|---|---|
| `0001-cmake-drop-unused-Qt5Multimedia.patch` | Qt5Multimedia is linked but never used. Removing it lets the build run without root (the package `libqt5multimedia5-dev` is not installed here). |
| `0002-headless-bench-env-pad-frames-flush-log.patch` | Environment switches: `CORGI_PAD` (hex mask of buttons held from reset; bit 0 A, 1 B, 2 Select, 3 Start, 4 Right, 5 Left, 6 Up, 7 Down, 8 R, 9 L, 10 X, 11 Y), `CORGI_PAD_RELEASE` (frame to release them), `CORGI_MAX_SECONDS` / `CORGI_MAX_FRAMES` (stop, flush the SD image, exit 0), `CORGI_LOG_EVERY` (every n frames print ARM9 PC, mode, IRQ counts), `CORGI_HEADLESS` (no message boxes: boot errors exit 4, fatal emulation errors print the CPU state and exit 3). New method `Interrupt9::print_counts` (per-IRQ assert counts and IE/IF). |
| `0003-arm11-bootrom-mirror-ffff0000-and-jp-trace.patch` | Maps the boot11 ROM array also at ARM11 physical `0xFFFF0000` (64 KB, swapped to the locked copy at lockout, like the two other mappings). Env switch `CORGI_TRACE_JP=1`: log the first 40 jumps of ARM11 core 0 that leave the boot ROM (address, lr, r0, sp, CPSR, banked SVC/IRQ sp). See section 8. |
| `0004-sd-boot-fixes-mcu-free-ram-screenshot.patch` | `PDN_GPU_CNT` (`0x10141200`) as a stored register (reset 1); `0x10006002` bit 10 = SD present; `NDMA_MMC1` request on SD data ready; `CFG9_SDMMCCTL` stored; MCU free RAM (regs `0x60`/`0x61`, file `CORGI_MCU_FREE`); `CORGI_SHOT_DIR` writes both screens as PPM at every log tick and at the end. See section 8.3. |

Build flags (in `build_corgi.sh`, no source change): `-include cstdint -w` (the 2020 code misses `<cstdint>` and fails on GCC 13+) and
`-DCMAKE_POLICY_VERSION_MINIMUM=3.5` (the old `CMakeLists.txt` fails on CMake 4).

## 3. Build and use

Build (done on this host, no root needed; Qt 5.15 and GMP dev packages were already installed):

```
tools/corgibench/build_corgi.sh          # clones to build/corgi3ds, applies patches, builds build/corgi3ds/b/Corgi3DS (about 1 min)
```

Needed packages if they are missing (these need root, `apt install`): `qtbase5-dev libgmp-dev cmake g++ dosfstools python3`.

SD image (no mtools, no root, no loop mount; the FAT32 writer is `tools/corgibench/fat32.py`, formatting is `mkfs.fat`):

```
third_party/luma-watchdog/build.sh                       # produces build/luma-watchdog/boot.firm and x_ctrdk.firm
tools/corgibench/make_sd.py --probe-flag dry             # default out: build/corgibench/sd.img
tools/corgibench/make_sd.py --probe-flag arm --luma-config ~/3ds-private/config.ini    # armed, owner's own Luma settings
tools/corgibench/make_sd.py --no-payload --probe-flag none                              # baseline (stock behaviour, no payload)
```

Contents: `boot.firm`, `luma/config.ini`, `luma/payloads/x_ctrdk.firm`, `luma/watchdog_probe` (flag text), `luma/ctrdk/modules/*.ctrdkmod`
and `luma/ctrdk/<flag>` (`--ctrdk-file`, `--ctrdk-flag`). No `Nintendo 3DS` folder, no installed titles, no game data. `--boot-firm` / `--payload`
choose other files (for example the owner's stock Luma as `boot.firm` and our fork as the payload).
Luma discards a `config.ini` with another `config_version` than its own (3.16 for v13.5) and then waits in its config menu for START. If that
happens in the bench, copy the real `luma/config.ini` from the console SD card (`--luma-config`).

Run (after section 4):

```
tools/corgibench/run.sh -s 180 -b x               # 180 s wall clock, X held at boot (the payload button of build.sh)
tools/corgibench/run.sh -s 180 -b none            # no button: Luma starts the NATIVE_FIRM without the payload chain
tools/corgibench/run.sh -f 3000 -r 600 -b x       # 3000 frames, release the button at frame 600
```

Output in `build/corgibench/out/<time>/`: `emu.log`, `summary.txt` (exit code, frames, last `[CORGI]` lines, IRQ counts), `sd_after.img`,
and copied out of the SD image: `watchdog_probe.log`, `loader.log`, `dump_*` (Luma exception dumps). `CORGI_DATA` (default `~/3ds-private`) is read
only. The NAND is copied to `$CORGI_DATA/work/` for the run and deleted after it.
The window is not shown (`QT_QPA_PLATFORM=offscreen`): the bench has no picture. "Boots to HOME" is judged from the log (section 5).

## 4. Owner checklist (needed once; the bench stops with `MISSING:` lines until all exist)

Private files. They live ONLY in `~/3ds-private/` (or the folder in `CORGI_DATA`). They must never be copied into the repo, committed, or uploaded.
`build/` is git-ignored, but the bench keeps the private files out of it anyway.

1. Boot GodMode9 on the console (Luma payload: hold START at boot, if `GodMode9.firm` is in `sdmc:/luma/payloads/`). Use a recent GodMode9 (v2.x).
2. `boot9.bin` and `boot11.bin`: in the drive list open `M: MEMORY VIRTUAL`, select `boot9.bin`, press A, choose "Copy to 0:/gm9/out" (or press Y to copy, go to `0:/gm9/out`, paste with Y). Same for `boot11.bin`. Each file is 64 KB (some GodMode9 versions show 0x10000 bytes).
3. SysNAND dump with `essential.exefs`: press HOME in the drive list, open "More ..." (or "Backup options"), choose the SysNAND backup entry
   (the wording differs between versions: the result must be a full NAND image such as `NAND.bin` or `NAND_<serial>.bin` in `0:/gm9/out/`).
   A GodMode9 NAND dump has `essential.exefs` at offset 0x200; Corgi3DS takes the OTP and CID from there. Check the size: New3DS 0x4D800000 bytes (1.2 GB),
   Old3DS 0x3AF00000 bytes (943 MB). If you only have a dump without it, use "Build essential backup" first, then dump again.
4. Power off. Take out the SD card, copy `gm9/out/boot9.bin`, `boot11.bin` and the NAND image to the PC with a card reader:

   ```
   mkdir -p ~/3ds-private && chmod 700 ~/3ds-private
   cp /media/<you>/<card>/gm9/out/boot9.bin  ~/3ds-private/boot9.bin
   cp /media/<you>/<card>/gm9/out/boot11.bin ~/3ds-private/boot11.bin
   cp /media/<you>/<card>/gm9/out/NAND*.bin  ~/3ds-private/nand.bin
   ```

   Optional: copy `luma/config.ini` from the card to `~/3ds-private/config.ini`.
5. Delete the dumps from the card (`gm9/out/*`) after copying. Keep the NAND dump on the PC only.
6. Tell me when `~/3ds-private/` is filled; then run section 5 step 0.

Not needed: OTP file (it is inside `essential.exefs`), encrypted `movable.sed` (read from the NAND), game dumps.

## 5. Test procedure for a payload change

0. First time only, baseline, to learn what the emulator can do with the owner's NAND (all later results depend on it):
   `make_sd.py --no-payload --probe-flag none`, then `run.sh -s 300 -b none`. In `summary.txt` look for `Running as New3DS`, then whether the frame counter keeps going
   without exit code 3. Pass: no fatal error and ARM9 IRQs (IRQ ids for timers, SDMMC, PXI) keep being asserted. If the N3DS run dies early, the bench cannot be used until Corgi3DS is
   patched for N3DS (see section 6); report the last `[CORGI]` lines and the `emu.log` tail.
1. Payload chain, dry run: build the payload (`third_party/luma-watchdog/build.sh`), `make_sd.py --probe-flag dry`, `run.sh -s 300 -b x`.
   Pass: `watchdog_probe.log` exists in the output folder and contains `mode: DRY RUN` and the planned-patch lines; no `pattern not found`; the boot goes on to the same state as step 0
   (same IRQ ids, frame counter running).
2. Armed run: `make_sd.py --probe-flag arm` (or `arm wd30`), `run.sh -s 300 -b x`.
   Pass: `hook installed at K9 0x...` in `watchdog_probe.log`; no exit code 3; `[CORGI] ... ARM9 IRQ 11` counts keep rising after the hook (timer 3 IRQ id 11 is the probe tick);
   `[I2C_MCU] Unrecognized write register $2D` lines appear (the LED writes, one per 10 s of emulated time at most); the frame counter and the other IRQ ids behave as in step 0.
3. Application: HOME Menu reaches the point where the console would launch an app. The bench has no screen, so this is a log check: compare the IRQ id set and the I2C/MCU lines of step 2 with step 0 at the same
   frame. A launch needs HID input (cart or SD title); the first version of the bench cannot press buttons after boot except by `-r` (release). Treat "HOME stage reached, same IRQ pattern as the baseline, no hang" as the pass criterion until a screenshot or a scripted input is added. UNVERIFIED which log line marks HOME.
4. Watchdog trip test (patch 0009): `--probe-flag "arm wd5"`; the game byte does not exist in the bench, so the watchdog never arms (it arms after two different PXI_SYNC byte values). Do not expect a trip.
5. Compare each run with the step-0 baseline. A change that adds exit code 3, stops the frame counter, or removes IRQ ids is a FAIL: do not boot the console.
6. Keep the output folder name and the commit hash of the payload in the test notes.

## 6. What the bench can and cannot prove

Can prove (if step 0 passes):

- The patched firmware reaches the payload chain: Luma finds `x_ctrdk.firm`, the pattern search in Kernel9 matches, `watchdog_probe.log` lines are written by real Kernel9 code.
- The hook install does not crash Kernel9 on a full boot: no ARM9 data/prefetch abort, no hang during NATIVE_FIRM start and HOME start.
- IRQ rules: the ITCM stub, the timer 3 re-arm and the pass-through of other IRQs to Kernel9 (counts per IRQ id before and after the hook).
- A crash in the payload code shows as exit code 3 with the ARM9 state, instead of a black console screen.

Cannot prove, or only partly (each one is a reason to still do the dry boot on the console first):

| Limit | Effect |
|---|---|
| Corgi3DS N3DS support is partial. The bench uses the owner's N3DS NAND, so the N3DS path of NATIVE_FIRM runs. It may not boot at all. If it does not, no O3DS fallback exists: an O3DS NATIVE_FIRM needs an O3DS NAND. | Step 0 decides everything. UNKNOWN until run. |
| `CFG9_EXTMEMCNT9` reads 0 and ignores writes; the extra ARM9 RAM (`0x08100000..0x0817FFFF`) is mapped regardless. Real N3DS: boot9/Kernel9 enable it. | Any payload check of the register differs (`A0 ... EXTMEMCNT9` lines). Use of the slot at `0x08140000` is not proven by the bench: real RAM timing and the real enable state are not tested. MARK in results as "N3DS extra RAM: not tested". |
| Timing: Corgi3DS runs the ARM9 at a fixed model (`ARM9_CLOCKRATE`), without the real cache and bus timing, and runs a frame at a time. The ARM9 cycle counts of the A0 survey (about 134 MHz, loops per ms) do not apply. | No timing, throughput or "the hook is too slow" claim. A race with the ARM11 I2C driver (the LED write against the bus) is not reproduced. |
| Caches and MPU: the CPU core is an interpreter without cache coherency effects. The Kernel9 MPU (regions, cacheable FCRAM, uncached mailbox) is not enforced like hardware. | Cache-clean/invalidate mistakes (for example the trip record in FCRAM, mailbox lines) pass here and can fail on the console. |
| Reboot: the MCU reboot (register 0x20 bit 2) resets the emulator and does NOT keep FCRAM. | The trip record at `0x25F00000` and the "next boot reads it" path cannot be tested. |
| The PXI_SYNC heartbeat byte comes from the game. The bench has no game. | The watchdog arm/trip logic is host-tested only (`selftest/wdhb_selftest.c`). |
| No picture, almost no input. | "HOME works" is a log judgement. No touch/button test after boot. |
| Not every hardware block is emulated (camera, WiFi chip parts, DSP). | HOME features that need them can fail without meaning the payload is wrong. Always compare with the baseline run. |
| Corgi3DS is a 2020 emulator; its behaviour is not hardware truth. | Pass in the bench is a gate, not a proof. Fail in the bench is a reason to stop and read the log; it may also be an emulator limit. Check against the baseline before blaming the payload. |

Possible Corgi3DS patches for later (not done, each is a small change): N3DS `EXTMEMCNT9` read/write model; keep FCRAM across the MCU reboot; script input at
chosen frames; PC trace on ARM9 data aborts; screenshot (`get_top_buffer`) written as PPM at the end of a run.

## 7. Privacy and licence

- Owner files (`boot9.bin`, `boot11.bin`, the NAND dump) stay in `~/3ds-private/` (`CORGI_DATA`). The scripts never copy them into the repo, and never print their content.- `sd_after.img` has only Luma files and our payload, no console data. The emulator log may contain console-specific values from the early boot lines (not checked); do not publish it.
- No game assets are in the repo or the SD image.
- Corgi3DS and the patches are GPLv3. They live under `build/` and are not committed. `tools/corgibench/*.sh`, `*.py` and this document are MIT.

## 8. Step 0 results (baseline, no payload, owner NAND N3DS)

Command: `make_sd.py --no-payload --probe-flag none --luma-config ~/3ds-private/config.ini`, then `run.sh -s 300 -b none`.

### 8.1 First failure and cause (fixed by patch 0003)

Before patch 0003, step 0 stopped at frame 0: `[ARM11] Invalid write32 $FFFFFFFC: $1FF80240`, ARM11 core 0 at `0x1FF806D0` with sp = 0.

What the trace (`CORGI_TRACE_JP=1`) showed:

1. Boot9 sends the FIRM ARM11 entry `0x1FF80200` over PXI (`[PXI] Send to 11: $1FF80200`). That is the ARM11 entry of the boot9strap FIRM
   (header word written by `build_boot9strap_firm.py` in SciresM/boot9strap: `struct.pack('<III', 0, 0x1FF80200, 0x08000500)`).
   Boot11 jumps there from boot ROM code in SYS mode (CPSR `0xDF`) with sp_sys = 0 (boot11 only sets the SVC and IRQ stacks: sp_svc `0x1FFF4000`, sp_irq `0x1FFF3F00`).
2. The code at `0x1FF80200` is boot9strap stage 2 ARM11 `start.s` (linker script: `__start__ = 0x1FF80200`, `__stack_top__ = 0x1FFFE000`).
   In the build used here, `ldr sp,=__stack_top__` comes AFTER `bl memset` (the instruction words at `0x1FF80254` and the `bl` at `0x1FF8023C` show it; memset is `push {r4,lr}` ... `pop {r4,lr}; bx lr`, with size 0 because `__bss_start__ == __bss_end__`).
   So the first `push` runs with the stale sp_sys of the boot ROM, here 0, so it writes `0xFFFFFFF8` and `0xFFFFFFFC`.
3. Corgi3DS maps the boot ROM only at `0x00000000` and `0x00010000` for the ARM11 (`Emulator::reset`). Address `0xFFFF0000..0xFFFFFFFF` is not mapped, so the write hits the "Invalid write32" die.
   3dbrew Memory_layout lists, for the ARM11 physical map, `0xFFFF0000`, size `0x10000`, "Bootrom mirror" (https://www.3dbrew.org/wiki/Memory_layout, section "ARM11").
   On the console this address is therefore valid, and B9S (which works on all 3DS models) needs the push/pop pair to keep its data.

Not a New3DS-only path: the emulator reads `CFG11` socinfo (`0x10140FFC`) correctly (`0x5 | n3ds << 1`), and boot11 reaches the same jump.
The earlier idea "boot11 skips the stack setup on N3DS" is NOT the cause: boot11 never sets sp_sys on any model; B9S relies on the mirror.

### 8.2 Fix

Patch 0003 maps the boot11 ROM array at `0xFFFF0000` for every ARM11 core, and swaps it for the locked copy at lockout (`CFG11_BOOTROM` / `0x10000001` write, same as the two existing mappings).
Limit: Corgi3DS ROM arrays are plain RAM, so the push at `0xFFFFFFF8` really stores into the locked copy (upper half, zeros) and the pop reads it back.
Whether the console's mirror keeps written data is not confirmed from a source here. The B9S source needs it to (or needs a stale sp_sys that is not 0). The bench accepts this model.

### 8.3 Second round (patch 0004): from "idle in Luma" to NATIVE_FIRM

The first round ended with the ARM9 idling in Luma. A PPM dump of both screens (patch 0004, `CORGI_SHOT_DIR`, set by `run.sh` to the run folder; the images stay in `build/`, they may show console data) found four separate emulation faults, fixed in this order:

| # | Symptom | Cause (evidence) | Fix in patch 0004 |
|---|---|---|---|
| 1 | Both screens black, although Luma ran and VRAM held pixels | Luma's `ARESCREENSINITIALIZED` is `(PDN_GPU_CNT & 0xFF) != 1` (`arm9/source/screen.h` of the fork). Corgi returned 0 for `0x10141200` on ARM9 reads, so Luma believed the screens were set up and only updated the brightness; the ARM11 `INIT_SCREENS` never ran and the LCD init flag (`0x10202014`) stayed 0. | `PDN_GPU_CNT` is now a stored register, reset value 1 (boot11 writes `0x10000` then `1`, seen in the trace); ARM11 writes update it, ARM9/ARM11 reads return it. 3dbrew PDN_Registers lists `0x10141200` as the GPU power control. |
| 2 | Luma 13.5 booted "from CTRNAND via B9S", not from the SD image (`boot.firm` on the SD was ignored) | boot9strap stage 2 calls the boot9 ROM function `initdevice(0x200)` (SD, ids in `unprotboot9_sdmmc.h`). A trace (`CORGI_TRACE_A9`, removed again) showed the ROM select-device code reading `0x10006002` and testing **bit 10**; Corgi never sets it, so the call returns an error without any SD command and B9S falls back to the NAND copy. | Read of `0x10006002` returns `port | 0x400` while an SD image is mounted (bit 10 = SD card present: inferred from the ROM's use, no public doc found; UNVERIFIED on hardware). |
| 3 | After fix 2, B9S hung in its first SD sector read | B9S reads the SD with NDMA startup mode 6 (SDIO1; `NDMA_STARTUP_SDIO1` in boot9strap `ndma.h`). Corgi's `EMMC::data_ready` raised only the AES2/dev-to-dev request (used by the NAND to AES chain), never `NDMA_MMC1`. | `data_ready` also raises `NDMA_MMC1`. Luma's own driver reads the FIFO by CPU, so it never needed it. |
| 4 | Luma showed its configuration menu on every boot, even with the generated minimal `config.ini` | `readConfig` (`arm9/source/config.c`) keeps part of the config in MCU "free registers": it writes `0x60 = 200 - sizeof(CfgDataMcu)` and reads/writes `0x61` (auto-advancing data window) and checks a checksum. Corgi returned the constant 1 for reg `0x61`, so the checksum failed, `readConfig` returned false and Luma opened the menu (`shouldLoadConfigMenu`, `main.c`). | MCU free RAM (200 bytes) emulated: reg `0x60` sets the index, reg `0x61` reads/writes and advances it; the I2C register pointer stays on `0x61` (same trick as reg `0x7F`). `CORGI_MCU_FREE=<file>` keeps the 200 bytes between runs (`run.sh` default `build/corgibench/mcu_free.bin`). Like on a new console, the FIRST run after the file is missing still shows the menu once (Luma writes a valid block at that moment); every later run skips it. Luma's own upgrade code writes the block, nothing is pre-filled. |

Also in 0004: `CFG9_SDMMCCTL` (`0x10000020`) is now a stored register (it read 0 before; not needed for the result, kept because boot9strap writes it with 16-bit stores) and `make_sd.py --only-boot-firm` (diagnosis image; it also writes `boot.firm` last).

### 8.4 How far step 0 boots now

Command: `make_sd.py --no-payload --probe-flag none`, one priming run, then `run.sh -s 1200 -b none` (`CORGI_LOG_EVERY=300`).

| Item | Result |
|---|---|
| Emulated frames | 1892 in 1200 s (about 1.6 frames per second, 25 times slower than the console). No emulation error. |
| boot9, B9S stage 2 | Run. B9S now loads `boot.firm` from the SD image (about 180 SD sector reads, no NAND fallback). |
| Luma | The fork, banner "Luma3DS v13.5-ctrdk-wd-modified", "Booted from SD via B9S". No config menu after the priming run. |
| NATIVE_FIRM | **Reached.** Kernel11 runs (about 5900 SVCs on the second ARM11 core in the 1200 s run), Kernel9 and the Process9 side run, 4166+ eMMC/SD interrupts from NAND file reads. The loader log lines `Jumping to PID4[pxi]`, `PID0[fs]`, `PID1[loader]`, `PID2[pm]`, `PID3[sm]` and `PID5[rosalina]` appear (Luma's loader hook, one per started process). |
| HOME | **Not reached.** `ns`, `gsp`, `hid` and the other processes of the system start list did not appear in the 1892 frames; both screens are still black (no GSP). At 1.6 frames per second the normal boot (several thousand frames) needs more than the 20 minutes spent. This is a speed limit, not a proven fault. |
| ARM9 `Data abort at vaddr $00000000` | 61 times in the 1892 frames, repeating about once per 30000 log lines, boot continues. Not analysed (Kernel9/Process9 probing a null pointer?). |

### 8.5 Next blocker and next steps

1. Run longer (1 h or more) with `CORGI_LOG_EVERY=1000` and watch for the `Jumping to PID` lines of `ns` and `gsp`, then for non-black screens in `top_periodic.ppm`. To run faster: nothing cheap; Corgi is an interpreter.
2. If a hang appears, compare with the process list of the console (`PID` numbers above are the ones the loader hook prints).
3. The `Data abort at vaddr 0` events should be matched against Kernel9 source/behaviour before blaming the emulator.

The emulator log holds values derived from the owner's console files (the boot ROM prints AES key generation lines). Do not publish or paste `emu.log`. The PPM files can show console data (system settings text); keep them in `build/`.

## 9. Summary of the bench-relevant hardware behaviour found

- ARM11 `0xFFFF0000` boot ROM mirror: 3dbrew Memory_layout (ARM11 physical map).
- `PDN_GPU_CNT` `0x10141200` reset value 1, tested by Luma `screen.h`.
- `0x10006002` bit 10 must read 1 for the boot9 SD select (inferred, not documented).
- NDMA startup mode 6 = SDIO1 (boot9strap `ndma.h`).
- MCU regs `0x60`/`0x61` = free RAM index/data window as used by Luma `config.c` (`readConfigMcu`, `writeConfigMcu`).

## 10. Speed, aborts and HOME attempt (patch 0005, `pgo_corgi.sh`)

### 10.1 Speed

Base build was already Release, but `CMakeLists.txt` forced `-O2` (no LTO, no `-march`). `perf` is not usable (`perf_event_paranoid=4`), so `gprof` (`-pg` build) was used.
Hot spots: `decode_arm` (15 %, a linear chain of mask compares), `arm_data_processing`, `ARM_CPU::run`, `write32`, `meets_condition`, and `getenv("CORGI_TRACE_JP")` that patch 0003 called on every ARM11 core 0 jump (hidden in libc, not in gprof).
Fixes in patch 0005: `getenv` cached, `decode_arm` memoised (64 K entry table, pure function), `-O3 -march=native -fno-plt` and LTO. `pgo_corgi.sh` adds a profile-guided build (optional, needs the owner files).

| Build | 200 frames (wall, same emu.log line count) | Long run |
|---|---|---|
| Before (-O2) | 114 s | 1.6-1.8 frames/s |
| 0005 plain (fresh clone) | 56 s (2.0x) | - |
| 0005 + PGO | 45 s (2.5x) | 7225 frames in 1500 s = 4.8 frames/s (3x) |

Limit: the core is an interpreter at about 40 M guest instructions/s; 10x needs a JIT or a rewritten interpreter. Larger scheduler slices (MAX_CYCLES 256 -> 512/1024/4096) are NOT usable: PXI sync handshakes between boot11 and boot9 stall (512+), and with an added yield-on-PXI-write Process9 reaches `svcBreak` at frame 46. The 256 slice stays.

### 10.2 ARM9 "Data abort at vaddr $00000000"

Patch 0005 prints PC/CPSR/LR (and with `CORGI_ABORT_DUMP=1` registers and code; `CORGI_TRACE_PC9=addr,..` prints r0-r3 at jumps to those addresses). All aborts are the same: ARM9 user mode (Process9), Thumb, PC `$08029526`, 225 times in 7225 frames (about every 32 frames).
Disassembly (offline, from a RAM dump kept in build/): Process9 calls an archive `OpenFile`-like function (`$0802A508`) with the wide path `/shared2/0000`; it returns `0xC8A04573` (FS module 17, summary 5 = invalid state, description 0x173). The error path then loads a member pointer of a stack object, gets NULL and reads a vtable from it. The nearby string table is `nand`, `twln`, `twlp`, `/shared2/0000`, `sdmc`; the NAND reads just before the abort are in the TWLN/TWLP regions (`$12E00`, `$13000`.., `$9011A00`..), so the open fails on the TWL NAND archive.
Likely cause (not proven): the TWL partitions are not read correctly (DSi-mode AES keys 0-3 / counter handling in Corgi) so the archive is "invalid". No fix yet. Aborts are a symptom: after them Process9 FS requests from ARM11 are not served.
Also found and harmless: SDMMC regs `0x10006008` (SD_STOP), `0x24/0x28`, `0x36/0x38`, `0xF8-0xFE` are "unrecognized" (ignored).

### 10.3 HOME

Not reached. 7225 frames (1500 s): Kernel11 runs on 4 cores, only the loader hook lines for pxi, fs, loader, pm, sm, rosalina appear; no ns/gsp; both screens black (0 non-black pixels). The same state as in 1892 frames, so it is a blocker, not only speed: pm cannot start the CTRNAND processes while Process9 FS is broken.

### 10.4 Next blocker / steps

1. Verify TWLN (and TWLP) decryption: capture the decrypted first sectors (`CORGI_DUMP_AT=<hex nand offset>` dumps ARM9 RAM at the end of the frame that reads it; the sector was not found in RAM yet, the buffer needs a tighter capture, e.g. at NDMA completion) and compare with a correct DSi-mode AES-CTR (key = rol42((X^Y)+C), counter byte order).
2. If TWL is fine, trace which FS call returns 0xC8A04573 first (`CORGI_TRACE_PC9`).
3. Debug env switches in patch 0005: `CORGI_ABORT_DUMP`, `CORGI_TRACE_PC9`, `CORGI_DUMP_AT`, `CORGI_EXIT_CLEAN`. Dumps hold console data: keep in build/.

## 11. TWL NAND data corruption, HOME Menu reached (patch 0006)

### 11.1 Research

- TWL NAND crypto, from the GodMode9 source (`arm9/source/nand/nand.c`, `arm9/source/crypto/aes.c`, `aes.h`): TWLN/TWLP use keyslot 0x03 (DSi key registers, written with AES_CNT input endian/order cleared), mode `AES_CTR_MODE` without endian/order bits; counter = first 16 bytes of SHA-1(NAND CID), byte-reversed, plus `sector * 0x20` (absolute NAND sector); key X words `{custid_lo, "NINT", "ENDO", custid_hi}`, Y from the console key area, key = rol128((X ^ Y) + C, 42) with the TWL constant C. 3dbrew AES_Registers describes the same (page not reachable from this host during the work; the formula was checked against GodMode9 and by decryption, see 11.2).
- Corgi `aes.cpp`: `gen_dsi_key` is the same formula; DSi key register writes, counter writes and the FIFO word/byte order give the same result as the GodMode9 algorithm.

### 11.2 Offline check (private script in the scratchpad, not in the repo; only pass/fail is recorded)

1. Reference: key from the X/Y words the emulator received, counter from the CID in essentials.exefs, AES-CTR with reversed key stream. Sector 0 (partition table, encrypted) gives `55 AA`; TWLN sector 0x97 (byte 0x12E00) gives a FAT boot sector (`55 AA`, "FAT"). PASS. So key derivation, counter and mode in Corgi were already correct; the earlier suspicion (AES/TWL key) was wrong.
2. New hook `CORGI_AES_CAPTURE=<file>` (patch 0006) records counter, input block, output block and the output words as the FIFO delivers them for every CTR block with keyslot 3. Corgi AES math: 8480 of 8480 blocks equal the reference. Memory output of TWLN sector 0x97 equals the reference. But sector 0x98 and later: the second half of each sector (blocks 16-31) was decrypted from wrong input (input differs from the NAND ciphertext at that position).

### 11.3 Cause

The NAND code in Process9 reads a multi-block transfer in three pieces: an immediate NDMA channel takes the first 0x100 bytes of the first 0x200-byte block, a request-driven channel (startup mode 6, MMC1) is armed for the following blocks, and a second immediate channel takes the second half of the first block. On the console the mode-6 request is only active while the FIFO holds a whole untouched block. Corgi raised `NDMA_MMC1` at command time and kept it high after the first partial read, so the request-driven channel (lower channel number, runs first) consumed the second half of block 1 and everything after it was shifted by 0x100 bytes. Every multi-block NAND read through that code path (TWL and CTR partitions alike) returned shifted data; the FS archive for `/shared2/0000` failed with 0xC8A04573 and Process9 dereferenced NULL (the 225 "Data abort at vaddr 0" events).

### 11.4 Fix (patch 0006)

- `EMMC::read_fifo32`: after any partial block read, clear `NDMA_MMC1`; `data_ready()` raises it again when the next whole block is loaded.
- `CORGI_AES_CAPTURE` capture hook (debug only, env gated).
- `wifi.cpp`: an unknown WMI command is logged and ignored instead of ending the emulation (see 11.6).

### 11.5 Result

| Check | Before | After |
|---|---|---|
| TWL AES blocks equal to reference (45 s run) | 4736 of 8480 | 9920 of 9920 (first occurrences 5536 of 5536) |
| ARM9 "Data abort at vaddr 0" | 225 in 7225 frames | 0 in 573 frames |
| Processes started (loader hook) | pxi, fs, loader, pm, sm, rosalina | all 39 of the system list, including ns, gsp, menu, hid, dsp, am, nwm |
| Screens | black | HOME Menu rendered on both screens (top: clock/date/battery/coins; bottom: folder/icons grid), PPMs in `build/corgibench/out/home1` (may show console data, keep in build/) |

Step 0 command as in section 8, `run.sh -s 1800 -b none` with the PGO binary. The first run stopped at frame 572 with `[WiFi] Unrecognized WMI command $00` (emulation error, exit code 3), after the HOME Menu was already drawn.

### 11.6 Next blocker

- WiFi (nwm): WMI command id 0 is unknown to Corgi's AR6014 model; made non-fatal in patch 0006. The follow-up run (11.7) shows the WiFi model is the next blocker.
- Speed stays at about 4-5 emulated frames per second; HOME Menu input (pad) is not exercised yet.

### 11.7 Follow-up run after the WMI change

Run `home2` (PGO binary rebuilt with the WMI change, `-s 900`): no emulation error and no ARM9 abort; the emulator reached frame 877 and then ended with exit code 139 (segmentation fault) while the WiFi model (nwm firmware path, AR6014 SDIO mailbox emulation in `src/core/arm11/wifi.cpp`) was in a long `Read FIFO16` sequence. WMI commands `$00`, `$01`, `$52` were received and ignored (5, 2 and 4 times). So the HOME Menu boot is unblocked; the next blocker is the WiFi mailbox/WMI model (unknown commands plus an invalid memory access in a mailbox read). Suggested next step: build a `-g` binary, run to frame 877 with `CORGI_LOG_EVERY` low, get the faulting line from a core dump or gdb, and fix the mailbox read bound; or stub the SDIO WiFi device (reply "no device") so nwm stops probing. Also the exit path loses the buffered `emu.log` tail on a crash (stdout is fully buffered).

## 12. WiFi fix, payload runs, app launch (2026-12-07; patches 0007, 0008)

### 12.1 Status in short (read this first)

| Item | State |
|---|---|
| WiFi segfault at frame 877 | FIXED by patch 0007 (see 12.2). Step 0 `run.sh -s 1500 -b none` (run `s0f`): exit 0, 2886 frames, 0 ARM9 aborts, 39 processes, HOME Menu on both screens at the end, no segfault. |
| Run 1 (payload dry) | PASSED (12.4). |
| Run 2 (flag `arm`, Boot A) | HOOK and HOME PASSED without input (HOME on both screens at frame 1200, hook installed, `timer 3 probe: OFF`, 0 aborts). With the launch script the Settings app process started but both screens stayed black (12.5). Not understood, see 12.6. |
| Run 3 (`arm wd5`) | Booted like step 0 to frame 2000 (no reboot, no trip, watchdog "ON" in the log only). Launch script: same result as step 0. |
| Run 4 (app launch) | NOT concluded. The launch did not start in step 0 (2 of 2 runs, two input scripts), it started with `arm` (2 of 2 runs). `arm led` did not reproduce the console bug in the bench (12.5). |
| New nwm error | After the launch script, three of five runs show the ErrDisp screen of process `nwm` (error code 0xf9606c02, address 0x00109466) on the bottom screen at frame 2000 (WiFi activity ends at frame 1486). Not seen in the no-input run to frame 2886. The WiFi model is still incomplete. |

### 12.2 Patch 0007: empty mailbox read (WiFi segfault)

`src/core/arm11/wifi.cpp` `read8_mbox`/`read16_mbox`/`read32_mbox` called `std::queue::front()` and `pop()` on an empty mailbox FIFO (undefined behaviour). The WiFi FIFO read path (`sdio_read_f1`, address `< 0x100` or `0x800-0xFFF`) is driven by nwm polling, so the crash showed up in a long `Read FIFO16` sequence. The fix returns 0 for a read of an empty FIFO and prints `[WiFi] read from an empty mailbox FIFO (returns 0)` (first 5 times). The line appears 5 times in every run, so the cause was confirmed by behaviour (no `-g` build or core dump was made). 0 is what the code in the loop expected for an unfilled FIFO; real hardware behaviour for an empty mailbox read is not documented here (UNVERIFIED). The "WiFi device not present" route was not needed for step 0 and was not tried.

### 12.3 Patch 0008: timed input script, and run.sh

`CORGI_INPUT_SCRIPT="frame:padhex[:x:y],..."`. From the given frame (counted by `frame_complete`) the pad mask is held; with `x:y` the touch screen is pressed at that pixel of the 320x240 bottom screen; a later entry replaces the state (`800:0` releases). Every change logs `[CORGI] input at frame N: ...`. `run.sh`: the NAND work copy name has the shell PID now, so several runs can go in parallel.

PPM to PNG for viewing: `convert x.ppm -rotate -90 x.png` gives the upright 320x240 / 400x240 picture. Screen shots stay in `build/`.

### 12.4 Findings about the payload chain

- `boot.firm` IS our fork (the same file as `x_ctrdk.firm`), so the first Luma writes `watchdog_probe.log` (dry or armed) with no payload button. Run 1 equals: `--probe-flag dry`, `run.sh -b none`: `watchdog_probe.log` has `probe mode: DRY RUN`, plan lines and `A0` survey lines, 39 processes at frame 271 to 455, same IRQ ids as step 0.
- **Holding X for the whole run is a boot loop.** With `-b x` (no `-r`) the ARM9 restarted every 10 frames (691 restarts in 7300 frames, no process ever started, no probe log). Releasing X at frame 5 (`-b x -r 5`) boots normally and writes the same probe log. On the console the owner holds X only until Luma starts: use `-r 5` in the bench. Whether the second-stage Luma payload was really chained in the `-r 5` run was not checked (the logs of both are identical).
- Luma with the generated minimal `config.ini` (774 bytes) fails the step-0 boot with `[VFP] Vector mode unimplemented!` at frame 282, deterministic. Always pass `--luma-config ~/3ds-private/config.ini` to `make_sd.py` (7231 bytes), as sections 8 to 11 did.

### 12.5 Boot A on the bench

Flag `arm` (patch 0010): `watchdog_probe.log` has `A0 timers (arm mode, payload time, read only): control 0x00C1 0x00C1 0x0000 0x00C3`, `A0 IRQ: IE ... 0x00010300`, `timer 3 probe: OFF ... never touched`, `hook installed: K9 IRQ handler 0x08007700`. Flag `arm wd5` adds `heartbeat watchdog ON: trip after 5 s` and the bench never reboots (no heartbeat writer, the reader never arms). Flag `arm led`: `timer 3 probe: ON`; ARM9 IRQ 11 asserted 30 to 33 times (0 without `led`).

Runs with the script `CORGI_INPUT_SCRIPT="700:20,712:0,750:1,760:0,810:1,820:0"` (Left, A, A on the Settings icon of the HOME grid):

| Run | Frames | Processes | Top / bottom screen at the end |
|---|---|---|---|
| step 0 (`in0_2000`, `in0b_2000`) | 2000 | 39 (no `mset`) | top: HOME banner "System Settings", bottom: HOME grid with Settings selected (`in0b`); `in0` bottom: nwm ErrDisp |
| step 0 touch script `700:20,712:0,750:1,760:0,800:0:220:228,815:0` (`t0_1100`) | 1100 | 39 | same as `in0b` |
| `arm` (`in_arm_2000`, `arm_in_1100`, `arm_in_1400`, `tarm_1400`) | 900 / 1100 / 1400 / 2000 | 40: `mset` starts at frame 793 | frame 900: "NINTENDO 3DS" boot logo on top, black bottom; later frames: both screens black |
| `arm` without input (`arm_noin_1200`) | 1200 | 39 | HOME on both screens (coins 300, icons) |
| `arm led` (`in_led_2000`) | 2000 | 39 | as step 0, nwm ErrDisp on the bottom |
| `arm wd5` (`in_wd_2000`) | 2000 | 39 | as step 0, nwm ErrDisp on the bottom |
| step 0 without input (`s0f`) | 2886 | 39 | HOME on both screens |

ARM9 IRQ counts (step 0, 2886 frames): 0: 333, 1: 1011, 8: 4, 9: 349, 10: 707, 12: 3660, 13: 2, 14: 1, 15: 14, 16: 9744, 22: 164, 28: 40. The `arm` run had the same ids (11 absent) and, at frame 2000, 164, 510, 4, 320, 469, 3142, 2, 1, 14, 8720, 164, 43.

### 12.6 What is open (next agent)

1. The launch is not reproducible in step 0: A on the selected icon shows the `Manual / Open` bar, the second A did not start the app (step 0), but did in the `arm` runs. Probably the HOME state at the time of the press differs (the arm runs are slower, 40 vs 39 processes), not the payload. Find a robust launch first: press at several later frames, or touch `Open` after waiting for the bar (frame 760 shows it), and log the HOME menu `ns`/`loader` calls. A launch that works in step 0 is the base for Run 4.
2. `arm`: after the launch the screens are black. Compare with a step-0 launch that works (item 1) before blaming the hook. This may be the Settings app waiting for nwm.
3. nwm ErrDisp 0xf9606c02: the WiFi model needs more commands, or the SDIO WiFi must answer "no device" (cite 3dbrew NWM / Luma). Not tried.
4. Commands (all from the repo root, `CORGI_EXE=$PWD/build/corgi3ds/bgen/Corgi3DS`, PGO binary rebuilt with 0007 and 0008 in place):
   `python3 tools/corgibench/make_sd.py --probe-flag arm --luma-config ~/3ds-private/config.ini --out build/corgibench/sd_arm.img`
   `CORGI_INPUT_SCRIPT="..." tools/corgibench/run.sh -s 1500 -f 1400 -b none -i build/corgibench/sd_arm.img -o build/corgibench/out/NAME`
   Log files get 2 to 11 GB (GPU command lines): delete `emu.log` after reading, and read it with a streaming script, not `grep` on the whole file at once.
