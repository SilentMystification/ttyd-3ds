# ARM9 watchdog for hard hangs: research and design

Status: research and design, 2026-12-04. Nothing was built, installed or run on the console. Evidence tags: **V** verified in source or a page that was read, **A** argued from V facts, **T** needs a test on the console or a file from the SD card.

Sources read:
- Luma3DS source, local snapshot `~/Documents/GitHub/ftpd/_examples/Luma3DS-master` (commit `ac23689a`, 2025-11-18): `arm9/source/{main,exceptions,arm9_exception_handlers,arm9_exception_handlers_asm,i2c,utils,patches,firm,chainloader}.c|.s`, `arm9/linker.ld`, `k11_extension/source/{fatalExceptionHandlers.s,fatalExceptionHandlersMain.c,main.c,svc/CreateThread.c,svc/CustomBackdoor.s}`, `sysmodules/rosalina/source/{errdisp,menus}.c`, `sysmodules/loader/source/hbldr.c`. The console's Luma version is not known (see SUPERVISOR_PM_PANIC.md); a fork must pin a release tag and re-check every line number below against it.
- 3dbrew (raw wiki pages, fetched 2026-12-04): I2C_Registers (device 3, the MCU), MCU_Services, Services, ARM11_Interrupts, PXI_Registers, Memory_layout, Multi-threading, SVC, NCCH/Extended_Header, QTM_Services, New_3DS, Title_list. The pages for MPCore, Kernel9, Process9 and CFG11 do not exist or are empty on 3dbrew; ARM MPCore facts below are from ARM's TRM (DDI0360F) as I remember it and are marked T.
- Repo: `docs/archive/SUPERVISOR_PM_PANIC.md`, `docs/archive/PORT_3DS_GPU_RULES.md`, `docs/archive/PORT_3DS_MULTICORE.md`, `tools/port3ds/lint_pica.py`, `libs/ctr-devkit/supervisor/hb.c`.

## Short answer

1. A black screen with no exception screen is almost certainly a **hang, not a fault**. Luma catches faults: the ARM11 kernel dumps to RAM, reboots, and Luma's ARM9 shows the exception screen and waits for a key. **Nothing in Luma catches a hang.** (V)
2. A modified Luma can reboot after a fault without a key: yes, it is a 10-line change in `arm9/source/exceptions.c` (section 1).
3. An ARM9 watchdog is feasible, but not as "add a timer to Luma". After boot, the only Luma ARM9 code that stays alive is a 14 KB block in ITCM (exception handlers, I2C driver, chainloader). Luma has no periodic code. Anything periodic must hook the Kernel9 IRQ path or run inside Process9, which is per-firmware pattern patching (section 2). I rate this **medium effort, medium risk**, and it only helps if the ARM9 still runs during the hang (T).
4. There is a much cheaper first experiment: the **ARM11 user-mode supervisor on core 3 can already reboot the console** with `svcKernelSetState(7)` (what Rosalina's error screen does) or `APT_HardwareResetAsync` (what Rosalina's menu does). That covers hangs where ARM11 core 3 still runs (livelock, GSP deadlock, one stuck core). The ARM9 watchdog is only needed for the case where **all** of ARM11 is dead. We do not know yet which case our black screens are. Stage 0 finds out with no firmware change.
5. The MCU has its own watchdog (I2C device 3, register 0x24), but 3dbrew says the MCU reset it triggers is "when the MCU gets reset by the Watchdog timer": it guards the MCU firmware, not the ARM11. Not usable as an ARM11 watchdog unless a test shows otherwise (T).
6. The ARM11 MPCore watchdog is used by the kernel as its scheduler timer on core 1 ("watchdog in timer mode", interrupt 0x1E). Whether its reset output is wired to anything on the 3DS is **unknown** (T). The per-core watchdogs of cores 2 and 3 are probably free (T).

## 1. What catches faults, what catches hangs

### 1.1 Faults today (V)

ARM11 kernel faults (data abort, prefetch abort, undefined instruction, `kernel panic`, FIQ):

1. Luma's `k11_extension` replaces the exception vectors (`fatalExceptionHandlers.s`). `_commonHandler` sets a lock so only the first faulting core continues, sends an IPI `_die` (WFI loop) to the other cores (`executeFunctionOnCores`), saves registers, cleans the caches (including the N3DS L2).
2. `fatalExceptionHandlersMain` (`fatalExceptionHandlersMain.c`) writes the dump header (magic `0xDEADC0DE 0xDEADCAFE`), registers, 48 bytes of code, the stack page and the process name and title ID to **physical `0x25000000`** (`PA_PTR(0x25000000)`).
3. It then calls `mcuReboot`, a function pointer that `k11_extension/source/main.c` finds in the **official kernel** by pattern (`0xE3A0A0C2` signature). So the reboot is done by the stock kernel code, which asks the ARM9 over PXI to write the MCU. (V for the pointer; A for the PXI path.)
4. The ARM9 side restarts through boot9 and B9S and starts `boot.firm`. Luma's `arm9/source/main.c` calls `detectAndProcessExceptionDumps()` (line 182) right after the SD is mounted.
5. `detectAndProcessExceptionDumps` (`exceptions.c`, line 53) checks the magic at `0x25000000`, draws the "An exception occurred" screen, then **waits for a key** (`waitInput`, line 177). A saves the dump to `sdmc:/luma/dumps/arm11/crash_dump_NNNNNNNN.dmp`; any other key ends in `mcuPowerOff()` (line 203). After the dump is written it waits for a key again (line 199) and powers off.

ARM9 faults: `installArm9Handlers` (`exceptions.c`, line 39) writes veneers at `0x08000000` that jump into Luma code in ITCM. `arm9ExceptionHandlerMain` (`arm9_exception_handlers.c`, line 46) writes the same dump format to `0x25000000`, turns the LCD off over I2C (reg 0x22) and **reboots with `I2C_writeReg(I2C_DEV_MCU, 0x20, 1 << 2)`** (line 110). The next boot shows the same screen with "Processor: Arm9". `patchKernel9Panic` also turns a Kernel9 panic into a `bx lr`-style exception, so K9 panics are caught too (`patches.c` line 592, V).

User-mode crashes: the kernel throws them to `err:f`; Luma's Rosalina intercepts `err:f` (`rosalina/source/errdisp.c`, case 1), saves the error to a file, draws it, **waits for a key**, then calls `svcKernelSetState(7)` (line 332: reboot). This is how a normal game crash ends.

So after any fault the console either shows a Luma screen (which needs a key) or reboots to it. A dark screen with no text is **not** one of these paths. Exception: if the LCD power or the GPU-to-LCD interface is the thing that is dead, the exception screen may be drawn but not visible. Dumps 28 and 29 were saved, so the screen path works on this console at least sometimes. (V from the dump numbering.)

### 1.2 Auto reboot after the dump (answer to question 1)

Yes. The edit is in `arm9/source/exceptions.c`, function `detectAndProcessExceptionDumps`:

- Skip the two `drawString(... choiceMessage ...)` calls and the `waitInput(false) != BUTTON_A` test (lines 172-177): go straight to the file write (lines 182-190).
- Replace the final `waitInput(false)` (line 199) and `mcuPowerOff()` (line 203) with a reboot: `I2C_writeReg(I2C_DEV_MCU, 0x20, 1 << 2)` after `flushEntireDCache()` and the partition unmount that `mcuPowerOff` does (`utils.c` line 116). `mcuPowerOff` is the only function that unmounts; copy its first lines.
- **Loop guard (required).** If the fault happens at every boot, the console would reboot forever. Keep a counter in the dump file name or in a small file (`/luma/dumps/autoreboot.cnt`); after 2 auto reboots in a row (reset by a boot that gets to the game for 60 s, which the supervisor can record) fall back to the stock behaviour (screen, wait for key, power off).
- The memset of the dump (line 202) stays, so the same dump is not processed twice.
- Optional: draw the screen for 3 seconds before rebooting (`wait(...)` in `utils.c` exists).

Effort: small (about 30 lines). Risk: a bug here breaks the crash path, not normal boots. It proves nothing about hangs.

### 1.3 Hangs today (V for absence, A for the reasoning)

A hang is "no exception was raised". Candidates, from most to least likely for a game that submits GPU lists:

| Class | What still runs | What would catch it |
|---|---|---|
| One ARM11 core stuck in user mode or in a syscall (livelock, deadlock) | the kernel, other cores, the network | a supervisor on another core (our design) |
| GSP or GPU deadlock: ARM11 waits for an interrupt that never comes (PSC, P3D, PPF, VBlank) | all cores, but the game and the GPU services block | a supervisor heartbeat; the game's own `wdog` thread |
| Kernel deadlock with interrupts masked on the core that holds a lock | other cores until they need the lock, then everything | a core that does not use the lock, or the ARM9 |
| GPU or DMA writes through the AXI bus to an address it must not touch, or stalls the bus | possibly nothing on ARM11, ARM9 may still run | only ARM9 or the MCU |
| Cache/L2 coherency lockup, hardware | nothing | only ARM9 or the MCU |

"No ping" together with "nothing responds" fits any of the last three. Core 1 runs the network modules and the kernel's timer (below), so a kernel lockup on core 1 stops the network even if cores 0, 2, 3 still spin. (A)

Cheap observations that separate the classes at the next hang, before the power cycle: the power LED colour and pattern; the Wi-Fi LED; whether a short press on the power button does anything (the MCU turns the console off on a long hold without any ARM11 help, so hold it only after the short press test); whether the backlight of both screens is on (black but lit means the LCD is powered and the GPU or framebuffer is dead; unlit means the MCU was told to turn it off); whether the bottom screen backlight changes when the shell is closed and opened (the MCU sends the event, ARM11 `gsp`/`ptm` react: a reaction means ARM11 kernel and GSP live). Put these on a card taped to the console.

## 2. ARM9 watchdog feasibility

### 2.1 What ARM9 code of Luma is alive after boot (V)

The ARM9 payload runs from `0x08006000` (`linker.ld`). Before it jumps to the FIRM, `chainloader`/`launchFirm` copies the FIRM sections over ARM9 RAM (`chainloader.c` line 48). Luma's main code is gone. What survives:

- **ITCM slice `0x01FF8000-0x01FFB800`** (14 KB), loaded from the payload's `.itcm_loadable` section: the exception handlers (`arm9_exception_handlers.o`), `i2c.o` (the MCU driver, including the reboot register write), `chainloader.o`, and the emunand patch. Everything listed in `linker.ld` lines 37-73. This is where any new ARM9 resident code goes. It has to fit in what is left of the 14 KB (T: size the current `.itcm_loadable` with `arm-none-eabi-size` on the real build).
- The six exception veneers at `0x08000000` (from `arm9ExceptionHandlerAddressTable`): FIQ, undefined, prefetch abort, data abort go to Luma. IRQ and SVC are **preserved** for Kernel9 (`patchArm9ExceptionHandlersInstall` keeps the writes to `0x08000004` and `0x08000014`, `patches.c` line 555).
- Patches in Kernel9 and Process9 that Luma applies in memory before launch (`firm.c` lines 629-640, 758-785: unit info, SVC break stub, K9 panic, P9 access checks, signature checks, and others). They are code changes in the firmware image, not running code.
- `patchSvcBreak9` turns Kernel9's `svcBreak` into `bkpt 0xFFFF` so it reaches Luma's handler.

There is **no timer, no thread and no IRQ handler of Luma** on the ARM9 after boot. (V)

### 2.2 Where a periodic check could live

| Option | How | Cost | Problem |
|---|---|---|---|
| A. K9 IRQ hook | The IRQ vector at `0x08000018` jumps through a pointer at `0x08000014` (V, preserved by Luma). Replace that pointer with a Luma stub in ITCM that runs the check and then jumps to the original K9 handler. Trigger = any ARM9 interrupt that K9 already uses (timer, NDMA, SDMMC, PXI). | About 60 instructions in ITCM. No firmware pattern search. | The check runs only when some IRQ fires. On a quiet ARM9 (P9 waiting on PXI) the rate is low; if the ARM11 side is dead, PXI traffic stops and so may the IRQs. Needs an own IRQ source. |
| B. Own ARM9 hardware timer | Program an ARM9 timer (ARM9 TIMER registers at `0x10003000`, 4 channels, with IRQ ids on the ARM9 interrupt controller `0x10001000`) that P9 does not use (T: P9 and K9 use of channels) and route its IRQ to the stub of A. | A + about 30 lines. | Must enable the interrupt in the controller; K9's IRQ dispatcher may not forward an unknown id, so the stub must consume it itself (reads the pending register first). Needs a test that P9 and K9 survive. |
| C. A Process9 or K9 thread | Add a thread in P9 (patch some init function to also create a thread). | Large; pattern per firmware version (`firm.c` has 3 version branches already). | Highest risk. Not recommended. |
| D. Do it from the ARM11 (kernel extension) | `k11_extension` has `executeFunctionOnCores`, `mcuReboot` and a kernel-mode timer path. A kernel-mode check on core 3 (IRQ from the MPCore private timer of core 3) can call `mcuReboot`. | Medium; all in `k11_extension` (pinned symbols already found). | Dies with the bus or the ARM11 kernel; no use for "all ARM11 dead". Depends on `mcuReboot` working through a hung ARM9 PXI. Still strictly better than user-mode. |

Recommendation: **A + B** if ARM9 survives a hang (stage 3 shows it); **D** as a first step if it does not matter which processor does the check (stage 2). C is rejected.

### 2.3 Does ARM9 run while ARM11 hangs? (A, T)

- ARM9 and ARM11 are separate CPUs. Process9 mostly sleeps on PXI (FIFO IRQ). K9's own timer-based scheduling is independent of the ARM11 kernel. So a **ARM11 core deadlock or a kernel lock** does not stop the ARM9. (A)
- If the lockup is on the **shared AXI bus or FCRAM controller** (GPU or DMA, bad address, a stuck bus master), the ARM9 will stall when it next touches FCRAM or the AXI-connected WRAM, but code and stack in ITCM and ARM9 internal RAM (`0x08000000`, 1 MB) still run. A stub in ITCM that only reads one word of AXIWRAM or an I/O register can hang on that read. (A, T)
- The MCU keeps running regardless (its own firmware), which is why a long hold of the power button always works.

Test (stage 3): the stub toggles a visible output that does not touch the ARM11-side bus, for example the **notification LED through the MCU I2C** (ARM9 has its own I2C bus access in `i2c.c`), at 1 Hz, and the owner causes a known hang. If the LED stops, the ARM9 stalls too and the watchdog cannot work for this class. If it goes on, it can.

I2C collision: both the ARM11 `i2c` module and Luma's ARM9 driver use the same buses. The ARM9 stub must only run when it is the sole user: do I2C writes only after a stale heartbeat was seen twice 1 s apart (the console is already dead), never in the normal path. The check itself needs no I2C.

### 2.4 The heartbeat channel from ARM11 to ARM9

Requirements: written from a user-mode sysmodule at 1-2 Hz, readable from the ARM9 without touching memory the kernel may reuse, survives nothing (it only has to be right while running), simple to disarm.

| Channel | Writer side | Reader side | Notes |
|---|---|---|---|
| **PXI_SYNC** byte | `PXI_SYNC11` at `0x10163000`, bits 8-15 are "data sent to remote", the ARM9 reads them as bits 0-7 of `PXI_SYNC9` at `0x10008000` (3dbrew PXI_Registers, V). Needs kernel-mode write: `svcCustomBackdoor` (Luma, see section 3) or a k11 extension SVC. | one 8-bit register read, no memory | Nothing in FCRAM to own or protect. A rolling counter is possible (8 bits). Unknown (T): whether Kernel11 or `pxi` change the byte after boot. 3dbrew lists "Boot9, Process9" as users of PXI_SYNC9 and "Boot11" for the ARM11 side. Test by reading it from the ARM9 stub during a normal run. |
| AXIWRAM page `0x1FFFE000` (0x800 bytes, region 7 in 3dbrew Memory_layout, RW for ARM9) | kernel-mode write through the backdoor | ARM9 plain read | Luma already reads `0x1FFFE00C/0x1FFFE010` here (`main.c` lines 69-70, boot media status written by boot ROM). Free words are not documented (T): find by dumping it at boot. |
| FCRAM word at a fixed physical address | the supervisor allocates a page and learns its physical address with `svcConvertVAToPA` (Luma kext SVC 0x90, `svc.c` line 91), sends it to the ARM9 by... nothing: the ARM9 does not know it | ARM9 reads FCRAM | Needs a rendezvous address. `0x25000000` is the dump buffer, in the SYSTEM region, not reserved from the kernel's allocator (A from the 3dbrew memory layout). Rejected unless a reservation is added to the kext. |
| MCU free register bank | `mcu::HWC WriteRegister` (user-accessible service wrapper over I2C device 3, 3dbrew) | ARM9 I2C read | 3dbrew calls part of the MCU register space "unused and unreferenced free RAM, good for userdata" (I2C_Registers, device 3, above register 0x20). I2C collision with the ARM11 `i2c` module. Rejected for the watchdog; fine as a debug breadcrumb (frame number, phase) that survives a reboot (T: whether it survives; the MCU resets registers on a `full reboot`, bit 1, not on bit 2). |

Recommended: **PXI_SYNC byte** if the test says it is free, else **AXIWRAM**. The ARM11 side is `svcCustomBackdoor(write_byte)`, a 3-instruction kernel function. It needs the SVC `0x80` (Luma custom backdoor) and kernel flags in the supervisor's ExHeader (T: whether the loader refuses these for a non-Luma title; Rosalina is a built-in module, our module lives under `/luma/sysmodules/`). Alternatively the dev build asks for the Luma `svcControlProcess`-based IO mapping.

Protocol (the interface that the doc for the fork describes, see section 5):

- Byte `0` = disarmed (initial value after boot ROM and K11; T: confirm it is 0 after boot).
- Writer: `v = (v % 254) + 2` every second while the supervisor is healthy (values 2..255, never 0 or 1).
- `1` = clean exit (written when the game exits through HOME and when the supervisor shuts down).
- Reader (ARM9): armed when it has seen **two different values ≥ 2**; trips when the value has not changed for **N seconds** (suggest 20 s: the game's longest stall is the loading screen, which `wdog` must feed); disarmed forever by a `1`, by `0`, and by the stub finding the value changed to 0 after having been armed (the user restarted the module).
- Trip action: `I2C_writeReg(I2C_DEV_MCU, 0x20, 1 << 2)` (reboot). Optionally first write the last heartbeat value and a marker to `0x25000000` so the next Luma boot (which already runs `detectAndProcessExceptionDumps`) can save "hang suspected: last heartbeat X" as a dump file with no ARM11 registers.

Why the supervisor and not the game writes it: the supervisor's heartbeat thread is on core 3 already (moving there) and already knows when the game is alive (`ctrdk:sv` command 1 carries the game's frame value and flags, `hb.c`). The supervisor writes the PXI byte only while the **game's** heartbeat is fresh, so one chain covers both "game stalled" (supervisor stops writing) and "everything dead" (supervisor cannot write): the same ARM9 rule catches both. For a game stall with a live ARM11 the supervisor can reboot itself first (`svcKernelSetState(7)`), which is faster and leaves a log.

### 2.5 Reset action on ARM9 (V)

`i2c.c` driver, called as `I2C_writeReg(I2C_DEV_MCU, reg, value)`:

- reg `0x20`, bit 0: power off. Bit 2: normal reboot (asserts RESET2, keeps CFG9_BOOTENV, FCRAM content stays). Bit 1: full reboot. Bit 3: FCRAM reset. (3dbrew I2C_Registers; Luma uses bit 0 in `mcuPowerOff` and bit 2 in `arm9_exception_handlers.c` line 110.)
- reg `0x22` bit 0: LCD panel voltage off (Luma writes this before a power off to avoid a white flash).
- After the write the MCU waits about 5 ms, deasserts the resets and re-initialises registers after 100 ms (3dbrew).
- Normal reboot goes through boot9 → B9S → `boot.firm` → Luma → `detectAndProcessExceptionDumps` → game start (Home Menu, unless the owner starts the game). The ARM9 stub should flush the D-cache (`flushEntireDCache` as in `mcuPowerOff`) before the write; the exception handler uses the boot ROM helper at `0xFFFF0830`.

### 2.6 Opt-in and no effect on normal games (design)

- **Armed only after it sees the heartbeat start** (two distinct values, section 2.4). A game without the supervisor never writes the byte, so the stub does nothing but compare.
- **Disarmed by a clean exit** (value 1), HOME-menu return or `supervisor` shutdown.
- **No cost for normal games**: the stub runs in an IRQ handler for at most a few microseconds once a second.
- **Fork build is only booted on request**: install it as a Luma payload for a held button, not as `boot.firm` (section 4). A normal power-on runs stock Luma.
- The supervisor's opt-in rule stays: it only writes the byte when `debug` mode and the opt-in switch are on (`Debug mode master`, `Supervisor opt-in`).
- A tripped watchdog is logged: ARM9 writes `0x25000000` (marker), the next Luma boot saves it. A boot counter limits the loop (section 1.2).

## 3. ARM11 MPCore watchdog

Facts:
- 3dbrew ARM11_Interrupts, interrupt `0x1E`: "MPCore watchdog - set when the watchdog counter reaches 0 in timer mode ... Only set on core 1 as core 1's timer is used for everything." So the **kernel uses the watchdog block as its timer** on core 1 (V). Luma's kernel headers have `KPreemptionTimer.previousWDTValue` and `KTimerAndWDTManager` (`k11_extension/include/kernel.h` lines 213, 726; V). Do not touch core 1's block.
- In the MPCore, each core has a private timer (offset `0x600` of the private region `0x17E00000`) and a private watchdog (offset `0x620`: load, counter, control, interrupt status, reset status, disable). In watchdog mode, when the counter reaches 0 the core asserts a reset request output (`WDRESETREQ`) to the SoC. (T: ARM DDI0360F; offsets as I remember them.)
- Whether the **3DS SoC wires `WDRESETREQ` to a reset** is not documented on 3dbrew (T). No source I read uses it. Luma's `MPCORE_REGS_BASE` (kernel VA `0x97E00000`, `types.h` line 93) is used only for the SCU config and interrupt ack.
- Kernel-mode access is required: svcBackdoor (stock `svc 0x7B`, if the process may use it) or `svcCustomBackdoor` (Luma, `k11_extension/source/svc/CustomBackdoor.s`, runs a function in kernel mode with up to 3 arguments), executed on the target core by setting the thread's affinity to that core first.

Small safe tests, in order (all code in the supervisor or a test CIA, run on a console that is already known to be recoverable by the power button; **each needs the owner's go**):

1. Read only: from kernel mode, on each core, read the six registers of the watchdog (and of the timer). Print them. Result tells whether the kernel left cores 2 and 3 in a clean disabled state and shows the "reset status" bit of the last boot. No write. Risk: a read of a bad address in kernel mode is a data abort = Luma dump and reboot. The address is from the TRM; the risk is real but gives a dump.
2. On core 3 only, write the watchdog: load `0x40000000 / ...` so that it expires in about 5 s, in **watchdog mode** with the reset bit; `svcSleepThread` for 20 s, do **not** service it. Outcomes: (a) console reboots after 5 s → the output is wired and it is a hardware watchdog we can use from core 3 as a *dead-man switch for the supervisor itself*; (b) the core resets or hangs alone → the output is wired to the core only; (c) nothing → not wired, the interrupt bit shows in the status register. Disarm by writing the disable sequence (`0x12345678` then `0x87654321` to the disable register, TRM) before the test in case (c).
3. Only if (a): design the use. It still only guards "supervisor on core 3 stopped", not "bus dead".

## 4. Risks, recovery, size of the fork, licence

### 4.1 Boot chain impact

- The change is a **new `boot.firm` or Luma payload**, not a change to B9S, boot9, the NAND, or the OTP. B9S loads `sdmc:/boot.firm` (a FIRM image), which Luma's ARM9 loader and its `k11_extension` are part of. A bug cannot touch NAND unless Luma's NAND code runs (it is unchanged).
- Everything a fork adds is ARM9 code in the ITCM, a K9 IRQ pointer, and optional k11 code. A fault in the new ARM9 code goes to Luma's own exception handlers (they are in the same ITCM, they stay valid) and gives a dump with "Processor: Arm9", unless the fault is in the handler itself.
- Worst realistic case: boot loops or a black boot. Recovery is on the SD card, on a PC.

### 4.2 Recovery

- Keep the stock `boot.firm` as `sdmc:/boot.firm` and **never replace it**. Install the fork as a Luma payload: Luma loads `sdmc:/luma/payloads/start_<button>.firm` when that button is held at power on (documented in the Luma README "chainloader"; T: re-check the exact file name for the pinned release). Then a normal power on is stock Luma, and the fork boots only on request. A broken payload costs one power cycle.
- If `boot.firm` is ever replaced: keep a copy `boot_orig.firm` plus a PC-side script to swap them. B9S itself falls back to the NAND firmware if no `boot.firm` is found on the SD, so deleting `sdmc:/boot.firm` on a PC always restores a booting (stock, unpatched) console. (V from the B9S design as I know it; T: not seen in the files read; test once with the stock file renamed, which is a harmless test.)
- A hardware recovery is not needed: SD only, B9S untouched. The one exception is a fork that wrote to NAND; it must not.
- Always keep the owner's `luma/config.ini`, `luma/dumps/` and `luma/sysmodules/` backed up before the first test.

### 4.3 Keeping the fork small

- One repository `ttyd-3ds-luma-wd` (GPLv3), a `git subtree` or submodule of LumaTeam/Luma3DS **pinned to one release tag** (the one on the console, from Rosalina > System info), plus a patch series `patches/NNNN-*.patch` (5 or fewer): (1) auto reboot after dump, (2) heartbeat reader and reboot stub in ITCM, (3) K9 IRQ hook, (4) diagnostic breadcrumb saved at boot, (5) version string marks it as modified (required, section 4.4). A build script (docker `devkitpro/devkitarm`, the same image used for `pm` in SUPERVISOR_PM_PANIC.md section 5) applies the series and builds `boot.firm`.
- Update by rebasing the series on a new tag. The files touched are few: `arm9/source/exceptions.c`, `arm9/source/main.c`, `arm9/linker.ld`, a new `arm9/source/watchdog.c`, `arm9/source/utils.c`.
- No change to `sysmodules/` or `k11_extension/` for stages 1 and 3 (the ARM11 side uses the existing `svcCustomBackdoor`).

### 4.4 Legal

- Luma3DS is GPLv3 with **Additional Terms 7.b and 7.c** in the file headers (preserve legal notices and author attributions; **modified versions must be marked as different** and must not misrepresent the origin). The fork is GPLv3, keeps those headers, changes the version string shown in Rosalina and the exception screen (for example `Luma3DS vX.Y + ctrdk-wd`), and ships the source.
- The fork stays in a separate repository and a separate release from `ctr-devkit` (MIT). The two are connected only by a documented interface: the heartbeat protocol (section 2.4: address, value rules, timeout). A protocol description is not a derivative work. The MIT supervisor must not include any Luma source or header (the `ExceptionDumpHeader` layout is documented by the separate `luma3ds_exception_dump_parser`; our `lumadump.py` reads the format already).
- The supervisor's use of Luma SVCs (`svcCustomBackdoor`) calls an interface of the running system; no Luma code is linked. Keep the SVC number and the argument convention in a small header written from the 3dbrew-style description, not copied.
- The game CIA stays free of game assets and of Luma code (standing rule).

## 5. Prevention: causes of hard hangs the game can avoid

What is known about hard hangs on the PICA200 and the GSP (from this repo's probe and plan; the sources are `docs/archive/PORT_3DS_GPU_RULES.md`, `docs/PORT_3DS_PLAN.md` "Hardware hangs", `STAR3D_NOTES.md`):

| Cause | Status |
|---|---|
| Empty or inverted scissor, empty viewport (zero width or height) at a draw | documented rule in `tools/port3ds/gpu_cmd_diff.py` (`sc_*`, `vp_*` probe cases) |
| Draw with 0 vertices (`NUMVERTICES` = 0) | documented rule; probe case `dr_zero_*` |
| Vertex shader output partly written, or in the output map and never written | documented rule; `sh_part_*` |
| RGB565 texture base not 128-byte aligned | documented rule; `tex_rgb565_a*` |
| **Depth-only memory fill** (a fill that clears depth without colour) | `tools/port3ds/lint_pica.py` (PORT_3DS_60FPS_PATH.md item 1.5) |
| Command list shortened or without the final `FINALIZE` (list truncated by 4 bytes) | probe `cb_trunc4`, `cb_nofinal`: hang in Azahar too; `GSPGPU_ResetGpuCore` recovered in all cases there |
| Deleting a render target inside a frame | `rt_deleted`: citro3d panic (svcBreak), the process dies, no console hang |
| Bad physical addresses in vertex, index or texture registers (heap pointer not in linear memory: physical address 0) | probe `vb_heap`, `ib_heap`, `tex_heap`: draws nothing in Azahar; **on hardware not yet run** |
| Texture sizes above the hardware limit (2048) | `tex_sz2048` |
| DMA / `GX_TextureCopy` into QTM: wrong data (not a hang) | measured 2026-11-30 (`PORT_3DS_QTM.md` section 4) |
| Reading texture/vertex data from memory the CPU has not flushed | a data bug, not a hang |

What we have: `lint_pica.py` (source patterns: depth-only fill, one-buffer fills), `gpu_cmd_diff.py` and its rule set (checks a list dump against the rules above and structure checks), the `gpuprobe` CIA (cases with a journal, FAULT detection across a crash, `probesafe`), `gpuhang` dumps (the gor_01 hang dump of 2026-11-30 passes all rules: no malformed list), the game's `wdog` thread, and the planned supervisor.

What to add, ranked:

1. **Run the probe on the console** (it is gated by the owner; the table's "New 3DS" column is empty). Danger-2 and -3 cases are where hardware may differ from Azahar. This turns "documented rules" into measured ones, and tells which classes hang the **whole console** instead of only the GPU (the probe has a `GSPGPU_ResetGpuCore` recovery that may be the thing that prevents a total hang).
2. **A runtime guard in the GX translator** that checks every list before submit: scissor, viewport, vertex count, physical address range (must be inside linear FCRAM, VRAM or QTM, never 0), alignment, texture size. Count the number of lists it repaired; fail loudly in debug builds. This is `gpu_cmd_diff.py` rules moved into the game as a cheap inline check (ARM11-friendly: integer compares).
3. **Submit-side watchdog on the GPU**: the render thread already waits on P3D/PPF events; add a timeout per wait (200 ms on hardware as in the probe) that calls `GSPGPU_ResetGpuCore`, logs the last list (the `gpudump` record already exists), and skips the frame. A GPU-only hang then no longer becomes a console hang. Verify with the probe's `self_timeout` case first.
4. **Breadcrumbs through the supervisor** (frame number, last GX call id, last list number) in the heartbeat's second word, kept in the MCU free register bank (section 2.4) or the PXI byte plus a ring in AXIWRAM, saved by the fork at next boot. This gives a place for each hang, which the current dumps lack.
5. **A check that no GPU/DMA target is the exheader-mapped QTM or the AXIWRAM** without the explicit placement table (`memplace`), matching the data in `PORT_3DS_QTM.md` section 4.
6. Keep the standing rule "no depth-only fill" in `lint_pica.py`, and add a lint for `GX_TextureCopy`/`GX_DisplayTransfer` calls with sizes not a multiple of the hardware alignment (8, 16 or 32 bytes as the 3dbrew GPU page says; T: confirm the exact numbers from the page before writing the rule).
7. Dump 28/29 context (a kernel read at `fffd2060` in `loader` and `gsp` after ending a stuck module): **never end a stuck system module**; the supervisor already follows this (`Supervisor opt-in`). It keeps GSP from losing a client handle it expects (3dbrew: GSP keeps a handle to `qtm:sp`, so ending `qtm` hits the same class).

## 6. Recommended plan in stages

Each stage lists what it proves and what needs the owner's go. Nothing here runs without a go for the stage.

**Stage 0: observe (no code, no console push).** At the next black screen: record the LED state, backlight state and the short-press test (section 1.3). Collect `luma/dumps/*` timestamps and `sdmc:/3ds/ctrdk/supervisor.log` after the power cycle. Record the Luma version from Rosalina. *Proves:* which class of hang it is (ARM11 dead or only the GPU/GSP). *Owner:* a card of observations; no go needed (read-only).

**Stage 1: auto-reboot after fault (fork, ARM9 only, payload on a held button).** Patch 1 of section 4.3 only, with the loop guard. Install as `luma/payloads/start_<button>.firm`. Trigger: a deliberate fault from the game (the existing test switch that calls an invalid address). *Proves:* the fork builds, boots, the recovery works, the exception path reboots without a key. *Owner's go:* installing a payload on the SD and one power cycle. Recovery: delete the payload file.

**Stage 2: ARM11 side first, no ARM9 change.** (a) The supervisor on core 3 reboots with `svcKernelSetState(7)` when the game's heartbeat is stale for 20 s (it already measures it; `hb.c`). (b) The MPCore tests 1 and 2 of section 3. *Proves:* whether a software reset from core 3 works during a real hang (if the next black screen then ends in a reboot, the hang was not a total lockup); whether a core-3 hardware watchdog resets the SoC. *Owner's go:* the supervisor build on the console (it has an opt-in), and the MPCore test CIA (a test that can reboot the console). Cheapest, and may remove the need for the rest.

**Stage 3: ARM9 liveness probe.** Fork patch 2 (stub, no reboot action yet): the K9 IRQ hook plus a timer that blinks the notification LED through the MCU at 1 Hz; read the PXI byte and mirror it into the LED pattern. The owner makes a controlled hang (a test switch: `svcBackdoor` infinite loop with interrupts masked on all cores; or a deliberate GPU hang from the probe's danger-3 cases). *Proves:* whether the ARM9 runs during an ARM11 hang, whether the PXI byte works as a channel (the stub reads what the supervisor writes), whether K9/P9 tolerate the hook. *Owner's go:* console boot of the fork, a controlled hang (the console needs the power button after it). Risk: P9 uses the same I2C; the stub only does I2C when it has already seen the heartbeat go stale twice.

**Stage 4: the watchdog.** Turn on the reboot action with the protocol of section 2.4 (arm on first change, disarm on `1`, 20 s). Add the breadcrumb save at boot (fork patch 4). *Proves:* a real total hang ends in a reboot and a `hang` dump. *Owner's go:* unattended use with the fork payload held at boot; a clear way to turn it off (do not hold the button).

**Stage 5: integrate.** Packaging (the fork release, the doc of the protocol in `libs/ctr-devkit/docs`, the supervisor's side as MIT), release notes. *Owner's go:* publishing the fork source (GPLv3) and the release.

Stages 1 and 3 can run in the same session. Stage 2(a) is code in the existing supervisor and is independent of the fork.

## 7. Stretch goal: ARM11 core 3 for the game

Owner question: can the port use New 3DS core 3 (one more full core, if 3D and head tracking are off)? Sources: 3dbrew Multi-threading, SVC, NCCH/Extended_Header, QTM_Services, Title_list, New_3DS; Luma `k11_extension/source/svc/CreateThread.c` and `sysmodules/loader/source/hbldr.c`; our dumps. This is research; no test was run.

### 7.1 What runs on core 3 today

- On the New 3DS the kernel has 4 cores (3dbrew Multi-threading: "numbered from 0 to 1 for Old 3DS and 0 to 3 for the new 3DS"). Application threads run on core 0; core 1 ("syscore") is for system services and, with the APT CPU time limit, a share for the game; core 2 is reachable by an application only if its kernel flag `0x2000` is set (`CanAccessCore2: true` in `port3ds/rsf/ttyd.rsf`); core 3 is not reachable by an application at all (7.2).
- Evidence from our dumps (V): dump 22 `qtm` and dump 27 `spi` both ran on core 3. So core 3 hosts at least `qtm` and `spi`. That the whole core is "the system's" is the budget line in `PORT_3DS_MULTICORE.md`. I did not find a 3dbrew table of per-module ideal processors; the full list of core 3 residents is T (read it on the console: the supervisor's `dbg.c` snapshot lists thread ids, pc, lr and sp; adding the ideal processor per thread is the S7.0 change).
- `qtm` is the New 3DS head-tracking service ("QTM is the New 3DS system module in charge of handling head tracking", 3dbrew QTM_Services). It is the **only** New3DS-specific module loaded at boot (Title_list). GSP always keeps a handle to `qtm:sp` (QTM_Services). So QTM is on core 3 but not alone, and the services that need it (3D barrier control for the top LCD) live behind GSP.
- Not to confuse with the repo's word "QTM": the 2 MiB `0x1E800000` block in `PORT_3DS_QTM.md` is the New 3DS extra memory block that the qtm service owns the rest of. It is memory, not the core.

### 7.2 Can our code create threads on core 3? (V, from 3dbrew, T on this kernel)

3dbrew, `svcCreateThread`: "processorid ... On New3DS, IDs 2 and 3 are also valid ... When processorid==0x2 and the process is not a BASE mem-region process, exheader kernel-flags bitmask 0x2000 must be set (otherwise error 0xD9001BEA is returned). When processorid==0x3 and the process is not a BASE mem-region process, error 0xD9001BEA is returned. These are the only restriction checks done by the kernel for processorid."

So:
- A **BASE memory-region process** (every Luma sysmodule: `MemoryType: Base`, resource limit category Other; our supervisor wants to be one, see SUPERVISOR_PM_PANIC.md) can create threads on cores 2 and 3 with `svcCreateThread(..., processorid = 3)`. This is the case for `qtm`, `spi` on core 3.
- An **APPLICATION memory-region process** (the game CIA) gets `0xD9001BEA` for core 3 whatever its exheader says; for core 2 it needs the flag, which the CIA has. The ExHeader has no affinity bit for core 3: `Flag0` has "ideal processor" (2 bits) and "affinity mask" (2 bits), both too small for a core number above 3 for a mask, and the ideal processor is checked against the AccessDesc (3dbrew NCCH/Extended_Header) at CIA install. (A)
- Resource limits: the 3dbrew text names no CPU-time limit for core 3 or core 2. The documented limit is the **APT CPU time limit for the syscore (core 1)** only (`APT:SetApplicationCpuTimeLimit`, Multi-threading). Whether a thread on core 3 is scheduled with any limit is T.
- The scheduler is strict priority, no time slice (3dbrew): a game thread of priority 0x18-0x3F on core 3 runs until it blocks, ahead of all lower-priority threads. A busy thread of ours on core 3 at a priority above `qtm`, `spi` would starve them (A). Priority numbers lower = higher priority. A thread below their priority would run only when they sleep.
- Luma changes: `CreateThreadHook` (`k11_extension/source/svc/CreateThread.c`) already redirects, with the option "Redirect app. syscore threads to core2" (`REDIRECTAPPTHREADS`), an **application** thread created on core 1 to core 2 when `(flags & 0xF00) == 0x100` (application memory type). It does not touch core 3. The stock kernel does the checks above inside the original `CreateThread` that the hook calls afterwards.

### 7.3 Ways around the check (each is a risk, none tested)

| Route | What | Needs | Risk |
|---|---|---|---|
| A. Create on core 2, move to core 3 | `svcCreateThread(..., 2)` then `svcSetThreadAffinityMask` (SVC 0x0E) or `svcSetThreadIdealProcessor` (SVC 0x10) to core 3. 3dbrew says the `processorid` checks above are the only restrictions in the kernel, so the affinity SVCs might not check. | The SVCs `0x0E`/`0x10` in the exheader SVC mask. 3dbrew shows both exist; whether they are **stubbed** on the retail kernel is not documented (T). | Low. The result is an error code or silently no effect. First thing to test. |
| B. Luma change in `CreateThreadHook` | If `processorId == 3` and the process is the game (by title ID, from a Luma config or `luma/titles/<tid>/…`), call the original with 2, then set the thread's affinity to core 3 with the kernel's own function, or patch the kernel's check by a pointer from the pattern search in `k11_extension/source/main.c`. | A Luma fork or a new option in `k11_extension`; pin and pattern per firmware. | Medium: a kernel code change in a patched firmware, and it still depends on A's SVC working or on finding the kernel's thread-move function. A Luma exheader override (`luma/titles/<TID>/exheader.bin`, the mechanism the supervisor autostart already uses) can set kernel flags, but **not** change a process's memory type: bits 8-11 `Memory type` are part of the kernel flags, and an application process with memory type 3 (BASE) would have no application heap, so a game cannot run as BASE. |
| C. A BASE helper sysmodule on core 3 | Our supervisor module (BASE) or a second one (`ctrdk` compute helper) creates the thread on core 3. The game shares memory with it by `svcCreateMemoryBlock`/`MapMemoryBlock` and works through a lock-free ring. | Nothing from Luma. The helper's code and its data fit the BASE region (small) and the shared block can be in the application region. IPC, event or polling for the wake-up. | Medium: a second process crash takes the shared state with it; scheduler priority fights with `qtm`, `spi`; the BASE region is small (SUPERVISOR_PM_PANIC.md: the memory type and size differences were the first suspects for 5051). Fits the owner's "keep ctr-devkit game-agnostic". |
| D. Loader patch on the game's exheader (kernel flags) | Not possible for core 3: no flag exists (only bit 13 for core 2). | | |

Homebrew facts (from my knowledge, not verified in this session): the Homebrew Launcher and 3dsx programs run as an APPLICATION process (`hbldr.c` sets `0xFF002109`: "APPLICATION memtype ... Access core2" in the kernel flags, V line 193), and several homebrew apps use core 2 on the New 3DS the way this port does. I know of **no homebrew that reports a thread on core 3 from an application process**; the 3dbrew text says the kernel refuses it. Some homebrew sysmodules (Luma's Rosalina, `pm`, `loader`, `sm`; Nintendo's) run in the BASE region and have threads on core 1 and up. Rosalina's `ps` task in `menus` does not use core 3 as far as I read. I cannot name a crash report that used core 3 from a game process; treat that as unknown (T), and do not claim it as known to work.

### 7.4 Does stopping or not starting QTM free core 3?

- Core 3 is a **time-sliced shared core**, not an owned one: a free thread of ours on core 3 only needs it to be runnable, and `qtm` is idle when no app asks for head tracking (it is a service thread waiting on IPC and a camera event). So even with `qtm` running, it uses a few percent at most while the game does not call it (A, T: measure with a thread on core 3 and `svcGetSystemTick` over the idle thread).
- Head tracking is off when the game does not use the 3D slider with the tracking option, and QTM returns 0xC8A18008 when another process uses the cameras (3dbrew). The game does not use cameras. So the QTM thread is parked.
- **Stopping `qtm`** (terminating its process) is the dangerous version: GSP keeps `qtm:sp` open and calls it on top LCD power/mode changes (QTM_Services "NotifyTopLcdModeChange", "NotifyTopLcdPowerOn", "IsExpanderInUse"). Ending a system module while GSP holds its session is the same class as dumps 28/29 (a kernel read fault in `loader` and `gsp` after a module was ended; `Supervisor opt-in` rule: never end a stuck module). **Do not stop qtm.** The Luma route `luma/sysmodules/` can override or replace `qtm`'s code (`/luma/sysmodules/<TID>.cxi`, loader patches), but a replacement that does nothing would leave GSP waiting on a reply (T).
- "Not starting" qtm: PM starts it at boot from the title list; it cannot be skipped without a Luma loader patch (`/luma/sysmodules/` does not remove modules; deleting the module's title is a NAND change: **not acceptable**).
- Conclusion: **there is nothing to free on core 3 by stopping qtm; the barrier is the kernel's region check, not qtm.** Stereo 3D stays possible (QTM does not own the 3D hardware; the 3D barrier is driven through GSP and the LCD).

### 7.5 Staged experiment plan (smallest first)

All experiments run in a test CIA or in the supervisor with a **BASE-region** version (a dev-only, off by default). They log to the SD and need the owner's go for each console run. No stage starts a game thread on core 3 before the result of the previous stage.

**S7.0: read what is on core 3 (no thread).** The supervisor snapshot (`dbg.c`, command 2 of `ctrdk:sv`) already lists thread ids, pc, lr, sp per process. Extend its output with the thread's ideal processor (`svcGetThreadInfo` is stubbed per 3dbrew, so use `svcGetThreadIdealProcessor` (SVC 0x0F) for each thread handle opened with `svcOpenThread`). Run it in the idle state and in a game. *Proves:* which processes have threads on core 3 and how busy it is. *Risk:* none (read-only).

**S7.1: `svcCreateThread` on core 3 from the game CIA.** A test CIA (or a `core3probe` switch of the dev build, which does not start the game, like `gpuprobe`): create a thread on processor 3 with a loop that counts and returns, log the result code of `svcCreateThread`, and `svcGetProcessorID` from inside the thread. Expected, from 3dbrew: `0xD9001BEA`. Also try processor 2 (should work). *Proves:* the kernel refusal on the retail kernel with Luma's kext. *Risk:* none expected (error return). 

**S7.2: route A from the same CIA.** On success of thread on core 2, call `svcSetThreadAffinityMask` and `svcSetThreadIdealProcessor` for core 3, then read back `svcGetThreadIdealProcessor`, run the counting loop, and compare its `svcGetProcessorID` result. The two SVCs must be in the CIA's SVC list (if the loader refuses the exheader, the CIA does not install: then test as a Luma `luma/titles/<TID>/exheader.bin` override). *Proves:* whether the move works and whether the thread really runs on core 3. *Risk:* low; a stubbed SVC returns success without moving (read-back and `GetProcessorID` detect it).

**S7.3: BASE helper (route C), minimal.** Make the supervisor (already BASE target) create one thread on core 3 that increments a counter in a shared memory block; the game reads it. *Proves:* a BASE process gets core 3 and the cost of sharing. *Risk:* medium (a thread on core 3 with a low priority 0x3F: must not starve `spi`/`qtm`; start with a `svcSleepThread(1 ms)` loop).

**S7.4: load.** A low-priority compute loop on core 3 at priority above and below `qtm`'s (read it from S7.0) for 60 s while the game runs. Watch for the effects: FCRAM bus contention (the bus is the limit for the game; see `PORT_3DS_QTM.md` section 3), 3D slider/top LCD behaviour, `qtm`/`spi` crashes (dumps), hang rate. *Proves:* whether a worker on core 3 is useful and safe. *Risk:* highest; this is exactly where the old dumps (22 `qtm`, 27 `spi`) came from on cores 3 without our load. Do it only with the Stage 1-4 watchdog in place.

**S7.5: only if S7.2 succeeds**, test the game's own jobs on core 3: the `gxtranslate` thread of `PORT_3DS_CORESPLIT.md` (today core 2). Compare frame time with the existing A/B method.

### 7.6 Risks summary

- Starvation of `spi` (storage/touch/gyro bus) and `qtm` on core 3: a freeze of the bottom touch screen or the 3D slider; may bring more dumps of the kind seen.
- Hangs from bus contention: core 3 compute plus GPU DMA on the FCRAM bus. This is the one that connects to the watchdog plan.
- Licence/legality: none new (no Luma source in the CIA).
- Maintenance: route B (kernel patch) is per firmware version; route A and C are not.

## 8. Open points (T)

1. Luma version on the console; patch series pinned to it.
2. Size of the free ITCM slice left in the real build.
3. Whether K9/P9 use ARM9 timers 0-3 and which IRQ ids.
4. Whether the PXI_SYNC byte or a word in the AXIWRAM page `0x1FFFE000` is changed by the system after boot.
5. Whether `svcCustomBackdoor` (SVC `0x80`) can be listed by our supervisor ExHeader, and which kernel flags it needs.
6. The MPCore watchdog reset wiring (section 3).
7. Whether the ARM9 keeps running through a GPU/bus lockup (stage 3).
8. Whether MCU register 0x24 (watchdog timer) is armed, what feeds it, and what it resets (read it with `mcu::HWC ReadRegister`, which the supervisor can try; Rosalina steals the single session with `SERVICEOP_STEAL_CLIENT_SESSION`, `menu.c` line 216).
9. Whether `svcSetThreadAffinityMask` / `svcSetThreadIdealProcessor` work for core 3 on this kernel (section 7).
