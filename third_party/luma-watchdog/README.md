# Luma3DS watchdog patches (ttyd-wd)

Small patch series for [Luma3DS](https://github.com/LumaTeam/Luma3DS). Design: `docs/ARM9_WATCHDOG_DESIGN.md` (stages S1 and S3).

## Licence

This directory is **GPLv3** and separate from the MIT code of this repository. The full text is in `LICENSE-GPLv3`.
Luma3DS is GPLv3 with Additional Terms 7.b and 7.c. These terms stay in every file this series touches or adds:

- 7.b: legal notices and author attributions must be preserved. The patches do not remove any.
- 7.c: modified versions must be marked as different from the original. This series marks every build:
  the configuration menu title reads `Luma3DS v13.5-ttyd-wd-modified configuration`, the exception screen reads
  `An exception occurred (Luma3DS + ttyd-wd, modified version)`, and each new file has a "MODIFIED VERSION" notice.
  Do not report problems with this build to the Luma3DS authors.

The MIT code (ctr-devkit, the game) does not include any Luma source. The two are connected only by the documented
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
| `0002-S3-...` | New `wdprobe.c/.h/wdprobe_asm.s`, `linker.ld` (3 lines: put the IRQ stub in ITCM), `firm.c` (one call). ARM9 liveness probe, only if `sdmc:/luma/watchdog_probe` exists. |
| `0003-Mark-...` | Version marking for GPLv3 7.c (menu title, exception screen title). |

### S1 guard

- File: `sdmc:/luma/dumps/autocontinue.dat`: magic word plus up to 8 MCU-clock times (seconds since 2000-01-01), one per automatic continue.
- Allowed only if fewer than 3 entries are younger than 10 minutes. Then the new time is written, and the boot continues.
- Stock behaviour (screen, wait for a key, A saves, other key powers off) is used instead if: 3 automatic continues are already within 10 minutes; the MCU clock is unreadable or invalid; the guard file cannot be written (CTRNAND mode, SD error); an entry is dated in the future (clock changed).
- Reset the guard: delete the file, or wait 10 minutes.
- **Limit of the held-button install:** stock Luma runs `detectAndProcessExceptionDumps` at the very start of boot, before it looks at the buttons. A payload `start_<button>.firm` is therefore never started on the boot that shows an exception dump, and S1 has no effect from there. S1 only works when this build is `sdmc:/boot.firm`. Keep the stock `boot.firm` as `boot_orig.firm` if you want that. S3 has no such limit.

### S3 probe

- Flag file: `sdmc:/luma/watchdog_probe` (any content, may be empty). Checked when Luma patches the firmware, once per boot. No flag file: nothing is patched, nothing runs.
- Mechanism: Kernel9 installs its IRQ handler with one store to `0x08000004` (the IRQ veneer pointer; `0x08000014` is the SVC pointer, the design doc names the wrong one). The patch replaces that store by a branch to a trampoline in ITCM that stores the stub address instead and remembers the Kernel9 handler. On every IRQ the stub arms ARM9 timer 3 (prescaler F/1024, reload for 0.5 s, IRQ id 11) and the IRQ enable bit, handles the timer IRQ itself, and gives every other IRQ to Kernel9 unchanged.
- Visible signal: the notification LED (MCU register `0x2D`) alternates static magenta and off every 0.5 s (1 Hz). No reset action.
- Reading the result at a black-screen hang: LED blinking = ARM9 (Kernel9 IRQ path, timer, I2C) still runs. LED steady or off = ARM9 is stalled too (or the probe never armed: if it never blinked during normal play, the hook did not work, which is not a result).
- Do the normal-play test first: with the probe on, the LED must blink while the Home Menu or the game runs.

## Build

Needs docker, `git`, and network access to github.com (clone, firmtool download). Nothing is installed on the host.

```
third_party/luma-watchdog/build.sh
```

Output (in `build/luma-watchdog/`, gitignored): `boot.firm`, and `start_x.firm` (a copy; `PAYLOAD_BUTTON=<button> build.sh` changes the name).
The first run builds a docker image (`ttyd3ds-luma-wd:<hash>`) and clones Luma3DS into `build/luma-watchdog/Luma3DS`.

## Install (held-button payload; `boot.firm` stays stock)

1. Back up `luma/config.ini`, `luma/dumps/`, `luma/sysmodules/` on the SD card.
2. Copy `start_<button>.firm` to `sdmc:/luma/payloads/start_<button>.firm`. Luma runs it when that button is held while powering on (a normal power on runs stock Luma). Example: `start_x.firm` for X. Check the button name against the README of the installed Luma release.
3. For S3: create the empty file `sdmc:/luma/watchdog_probe`.
4. Power on while holding the button. The Luma menu title (hold SELECT) shows `ttyd-wd-modified` if the payload runs.

Installing as `sdmc:/boot.firm` instead (needed for S1): rename the stock file to `boot_orig.firm` first. Never delete the stock file.

## Remove

- Payload: delete `sdmc:/luma/payloads/start_<button>.firm`. The next power on is stock Luma.
- Probe only: delete `sdmc:/luma/watchdog_probe`.
- Guard state: delete `sdmc:/luma/dumps/autocontinue.dat`.
- If it is `boot.firm`: copy `boot_orig.firm` back to `boot.firm`. If the console does not boot at all, delete `sdmc:/boot.firm` on a PC: Boot9Strap then starts the NAND firmware (T: not yet tested on this console, see the design doc, section 4.2).

## Status

Built, not run. No test was done on a console or in an emulator. The items marked T in the design doc (section 8, points 2, 3, 4, 7) and the notes in `build.sh` / `wdprobe.c` are open until the first console test.
