# no3d profile: free ARM11 core 3 and the QTM RAM for a game without stereo 3D

**Status: future separate project, not scheduled. It is not part of ctr-devkit and no work is planned. Nothing here is built.** The text is kept as the record of the research.

Research and design only (2026-12-04). No code, build, console or emulator was used. Everything in this file is game-agnostic. Where it says ctr-devkit, read "the future project that may reuse ctr-devkit's loader and supervisor experience".

## Feasibility verdict per option

| Option | Verdict |
|---|---|
| Replace `qtm` by a stub through Luma's `/luma/sysmodules/` override | Feasible to load (V, loader source). Whether GSP and HOME stay healthy, and what the barrier does, is unknown (T) |
| Patch the real `qtm` (IPS) | Feasible, needs the owner's own `qtm` dump and reverse engineering. Keeps the barrier code. Medium to high effort |
| Core 3 through a kernel hook in `CreateThreadHook` | Probably feasible (the check is in the kernel function Luma calls; the hook can act before it). Risky, only after S7.1/S7.2 |
| Core 3 through the move SVCs (no Luma change) | Unknown until S7.2 (already built) |
| Core 3 through a BASE worker module | Feasible without a kernel change. Medium to high effort |
| Replacing `qtm` alone, for core 3 | Frees nothing for an application (the kernel check stays) |
| The 1.5 MiB QTM RAM | Unknown (T): needs the stub plus a read-only snapshot. CPU-only, not GPU-reachable |
| Per-game limit | Only per boot (held button or one-shot flag file). No run-time pass-through | Status marks: **V** = verified in a source read for this document, **A** = argued from sources, **T** = unknown until a console test.

Related documents: `docs/archive/QTM_RECLAIM.md` (what is known about the 1.5 MiB), `docs/archive/ARM9_WATCHDOG_DESIGN.md` section 7 (core 3), `docs/archive/CORE3_TESTS.md` (the built S7 tests), `third_party/luma-watchdog/README.md` (our Luma patch series and build), `libs/ctr-devkit/supervisor` (our system module and how it loads).

## 0. Result in short

1. **The main design is a "no3d profile".** It has three parts. Each part is small and each can be left out if a test fails.
   - **no3d-stub** (MIT, `libs/ctr-devkit/no3d/`, new): a system module that takes the place of `qtm`. It answers every qtm command that GSP, HOME Menu, System Settings, NS and Rosalina use with "no head tracking, 3D assist unavailable". It creates no thread on core 3 and maps none of the QTM RAM.
   - **luma-no3d** (GPLv3, a new patch in `third_party/luma-watchdog/patches/` or a sibling directory): the patched Luma decides at boot whether the profile is on (a held button, or a one-shot flag file), loads the stub instead of `qtm` only then, and optionally lets an application thread run on core 3. A normal boot is stock behaviour.
   - **ctrdk no3d client** (MIT, header in `libs/ctr-devkit/include/ctrdk/`): a game asks "is the profile active, and which resources are free?" and uses core 3 or the QTM RAM only when the answer is yes.
2. **Luma can replace an existing system title. (V)** Luma's loader takes `/luma/sysmodules/<tid>.cxi` for any `00040130xxxxxxxx` title, with the N3DS bits cleared, so `qtm` (`0004013020004202`) is replaced by `/luma/sysmodules/0004013000004202.cxi`. The only switch is "Enable loading external FIRMs and modules". PM loads `qtm` as a dependency, so the stub is started the same way.
3. **Core 3 needs a kernel change. Replacing `qtm` alone frees nothing for the game.** The kernel refuses an application thread on core 3 (error `0xD9001BEA`, 3dbrew) no matter what runs there. Two ways: a one-hook change in Luma's `CreateThreadHook` (section A.1), or a BASE-region worker module (A.2). The S7 tests already built decide which one is needed.
4. **The 1.5 MiB at offsets `0x200000-0x37FFFF` is only free if `qtm` is its only user. (T)** Nothing documents what `qtm` or Kernel11 keeps there. The stub never maps it. A read-only snapshot with the stub running shows whether anything else writes to it (section B.3).
5. **The 3D slider and the top screen are the main unknown. (T)** On the New 3DS, `qtm` also drives the parallax barrier through an I/O expander. A stub that does not drive it leaves the barrier in an unknown state. Section 3 says what the HOME Menu shows and how to cover this.
6. **Pass-through is only possible at boot, not at run time. (A)** The profile chooses stub or real `qtm` when PM starts it. There is no switch back while the console runs; leaving the profile means a reboot. This is the restore path.
7. **Stage order** (section 6): the S7 tests and a read-only RAM snapshot first (no system change), then a stub dry run under its own title ID, then the stub as the `qtm` override, then the profile gate, then the kernel change. Every console step needs the owner's go.

## 1. What the sources say

### 1.1 Luma3DS (checked in the v13.5 line; the local `Luma3DS-master.zip` source was read for this file)

| Topic | Finding | Source file |
|---|---|---|
| Replace an existing system title | `RegisterProgram`: if the title is a sysmodule (`tid >> 32 == 0x00040130`) and the config bit `LOADEXTFIRMSANDMODULES` is on, loader tries `/luma/sysmodules/<tid with N3DS bits cleared>.cxi`. If the file opens, its program handle is a "cookie" (`0xEEEE....`) and PM never sees the NAND title. Any sysmodule works, including ones that exist in NAND. If the file does not open, the normal NAND path runs. **V** | `sysmodules/loader/source/loader.c` (`RegisterProgram`, `GetProgramInfoImpl`, `loadCode`), `patcher.c` (`openSysmoduleCxi`) |
| What is read from the CXI | The NCCH header, the ExHeader (SCI + ACI, so memory type, kernel flags, service list, SVC mask, dependencies, memory mappings all come from our file) and the `.code` of the ExeFS. A failing read returns an error and loader then stops the console (our supervisor docs: "any loader failure stops the console"). **V** | `loader.c`, `patcher.c` |
| Smaller overrides | `/luma/sysmodules/<tid>.ips` patches the NAND code of a sysmodule (also `LOADEXTFIRMSANDMODULES`/patch flags apply); `/luma/titles/<tid>/exheader.bin` replaces an ExHeader and needs "Enable game patching". These do not change a process's memory type for a game. **V** | `patcher.c`, `loader.c` |
| Core check for application threads | `CreateThreadHook` only handles the option "redirect app syscore threads": on N3DS an application thread asked for core 1 is created on core 2. It then calls the **kernel's** `CreateThread` unchanged. The core 2 and core 3 checks (3dbrew: core 2 needs kernel flag `0x2000`, core 3 is refused for non-BASE processes) are inside that kernel function. Luma has no patch that relaxes core 3. **V** | `k11_extension/source/svc/CreateThread.c`, `main.c` line 317 (`CreateThread` is found from the SVC table branch) |
| Process flags in the hook | `flagsOfProcess(process)` reads the kernel flags word, and the hook already compares `(flags & 0xF00) == 0x100` (memory type APPLICATION). So the extension can read, and being kernel code can also write, the memory-type bits of the calling process. **V** | `k11_extension/include/kernel.h` |
| Luma state visible to user code | `svcGetSystemInfo(type 0x10000, param n)` returns Luma values: `3` = config word, `0x180/0x181` thread redirection, `0x200/0x201/0x202/0x203` release, N3DS, SD init, SD mode. Our supervisor already uses `0x10000/3` and `0x10000/0x203`. A new param can carry our profile bits. **V** | `k11_extension/source/svc/GetSystemInfo.c`, `libs/ctr-devkit/supervisor/autostart.c` |
| PM launch order | PM starts NS at boot and loads dependencies listed in a title's ExHeader before the title (`loadWithDependencies`). On the New 3DS the title list says `qtm` is the only New3DS-specific module loaded at boot. PM sets the process affinity mask from the ExHeader and says the mask is "not an access limiter" on 3DS. **V** (pm `launch.c`), 3dbrew Title list **V** | `sysmodules/pm/source/launch.c`, 3dbrew |
| Rosalina and qtm | Rosalina's menu thread waits until the service `qtm:u` is usable (without it the menu thread never starts), then steals GSP's `qtm:sp` session (`svcControlService(SERVICEOP_STEAL_CLIENT_SESSION, "qtm:sp")`), reads `GetQtmStatus` and `IsCurrentAppBlacklisted`, and hides its New 3DS QTM menu when the status is UNAVAILABLE and the app is not blacklisted. **V** | `sysmodules/rosalina/source/menu.c`, `menus/n3ds.c` |
| Supervisor loading | We already load our own system module through `/luma/sysmodules/0004013000FD8A02.cxi` and start it as a dependency written into the HOME Menu's ExHeader override (`autostart.c`). The same loader code path would load a `qtm` replacement. Not new. **V** | `libs/ctr-devkit/supervisor/autostart.c`, `README.md` |

### 1.2 qtm commands (3dbrew "QTM Services" raw page and libctru `qtm.h`/`qtm.c`)

Services: `qtm:u` (user), `qtm:s` (system, includes all `qtm:u` commands), `qtm:sp` (system process, includes all `qtm:s` commands), `qtm:c` (hardware check, separate commands). A maximum of three sessions for all qtm services together. Head tracking returns `0xC8A18008` when another process uses a camera.

| Command ID | Name | Caller (source) | Stub answer |
|---|---|---|---|
| `qtm:u 0x00010080` / `0x00020080` | GetRawTrackingDataEx / GetTrackingDataEx | applications that use head tracking | result `0xC8A18008` (documented "not usable"), no data |
| `qtm:u 0x00030000` / `0x00040000` / `0x00050040` | Enable/DisableManualIrLedControl, SetIrLedStatus | tracking apps, Rosalina calibration screen | success, no hardware action |
| `qtm:u 0x00060000` | IsCurrentAppBlacklisted | NS, apps, Rosalina | `false` and 0 (so Rosalina hides its QTM menu from the status, see below) |
| `qtm:s 0x04010040` | SetCentralBarrierPosition | System Settings 3D calibration | success, ignored |
| `qtm:s 0x04020000` | GetCameraLux | System (auto brightness-like checks) | success, value 0.0 |
| `qtm:s 0x04030000` / `0x04040000` | Enable/DisableAutoBarrierControl | Rosalina, System Settings, session exit | success, ignored (state kept) |
| `qtm:s 0x04050040` / `0x04060000` | SetBarrierPosition / GetCurrentBarrierPosition | same | success; Get returns 13 (the value 3dbrew/libctru give for "SS3D disabled") |
| `qtm:s 0x04070040` | SetIrLedStatusOverride | tracking tools | success, ignored |
| `qtm:s 0x040801C0` | SetCalibrationData | System Settings, Rosalina | success, not stored |
| `qtm:s 0x04090000` | GetQtmStatus | System Settings, HOME Menu, Rosalina | returns the stored status; initial value `QTM_STATUS_UNAVAILABLE` (2) |
| `qtm:s 0x040A0040` | SetQtmStatus | System Settings (super-stable 3D switch), NS ("blacklist") | store the value; `0xE0E18002` for a value above 2 as the real service does |
| `qtm:sp 0x08010040` | NotifyTopLcdModeChange (0 = 2D, 1 = 800 px 2D, 2 = 3D) | **GSP** on every top LCD mode change, including the 3D slider and application mode requests | success, but see the barrier note in section 3 |
| `qtm:sp 0x08020000` | NotifyTopLcdPowerOn | **GSP**, at top LCD power on (boot, wake from sleep, shell open) | success |
| `qtm:sp 0x08030000` | IsExpanderInUse | **GSP**, polled during LCD power on and off ("it is waiting for this to become true/false") | success, `false`. This is the documented answer on the New 2DS XL |
| `qtm:sp 0x08040000` | NotifyTopLcdPowerOff | **GSP**, at LCD power off | success |
| `qtm:c 0x00010000..0x00050040` | hardware check (start/stop, SetBarrierPattern, WaitAndCheckExpanderWorking, SetIrLedStatusOverride) | the factory hardware test; no retail caller known | register the name, answer success |

Notes on the table:
- IPC ids above are 3dbrew's. libctru's `qtm.c` builds them as `IPC_MakeHeader(0x401..., n, 0)`, the same numbers (`0x04010040` and so on). The stub's `cmd` switch can be copied from that table. **V**
- GSP "always keeps" one `qtm:sp` session open (3dbrew, libctru). The stub must accept it at start-up and never close it. **V**
- Whether GSP or HOME call a command that is not in this table is **T**. The stub logs every unknown header to its log with the process id of the client and answers with a generic error (result with level "success" and zero payload is the safer default for a notify-type command). The first run reads that log.
- The New 2DS XL is a precedent: it has no barrier and no head tracking, it ships a `qtm` of its own (title list: `v3072` "New2DSXL"), and libctru documents that on it the status is "always UNAVAILABLE" and `IsExpanderInUse` is "always false". GSP and HOME therefore have a working code path for exactly this answer set. **V** (the existence of the path), **T** (that the New 3DS model reaches the same path: GSP may test the model first).

### 1.3 Memory and kernel (3dbrew "Memory layout" raw, libctru `os.h`, `docs/archive/QTM_RECLAIM.md`)

- Physical `0x1F000000`, 4 MiB, "used by QTM Services and Kernel11, starting at offset `0x200000`, size `0x180000`"; last 128 KiB kernel-only; GPU reaches only the first 2 MiB. **V**
- 3dbrew gives no map of what Kernel11 stores there. Possible readings: (a) the kernel only reserves it for `qtm` (a "kernel use" in the sense of allocating `qtm`'s process memory from it), (b) the kernel keeps some data of its own. The test is the read-only snapshot with the stub (B.3). **T**
- `qtm.h` says `qtm`'s `.bss` ("`singletonQtmPtr`") is "located in N3DS extra memory". If the real `qtm` CodeSet sits in that range, then a stub with a normal BASE-region ExHeader simply never uses it. **A**

## 2. A. Core 3

What is on core 3 today: `qtm` and `spi` (dumps 22 and 27, `ARM9_WATCHDOG_DESIGN.md` 7.1). `qtm` idles when no client asks for tracking, so the time cost of `qtm` on core 3 is small; the barrier to using core 3 is the kernel's check, not `qtm`. The no3d stub removes `qtm`'s share and its crash class (dump 22); the kernel check still needs one of A.1 or A.2.

| Option | What is freed | Risk | Effort | Opt-in | Fallback |
|---|---|---|---|---|---|
| **A.1** Luma k11 change: let the game create threads on core 3 | A full core for the game's threads, shared only with `spi` (and `qtm` if the stub is off). Time on core 3 is scheduled strict-priority (3dbrew): a game thread above `spi` starves it (touch, gyro, storage bus), so the worker runs at a priority below `spi`'s | Kernel code change in a patched firmware. A wrong flag write could race with another core that reads the process flags; a failed hook means a kernel fault and a Luma exception screen (reboot). The game's thread on core 3 can make FCRAM bus contention worse (the bus is the game's real limit) | Medium: one hook in `CreateThread.c`, plus a flag in `GetSystemInfo.c` | Active only when the profile bit is set (section 3); in addition it acts only for a process that asks with the `0x2000` flag AND gives `processorId = 3`, so no other title is touched | Profile off = stock `CreateThreadHook`; a game that gets `0xD9001BEA` stays on cores 0 to 2 (the game checks the result code of its probe thread) |
| **A.2** BASE worker module (the S7 plan, route C) | Same core, used by our system module, not by the game's process. The game talks to it through a shared memory block (`svcCreateMemoryBlock`) and a lock-free ring | No kernel change. Two processes share state: a worker crash loses the shared state and must not take the game down; a priority fight with `spi` as above. BASE region is small (the supervisor's 0x31000-byte heap already needed care) | Medium to high: a second module, a job format that has to be pure compute (no game pointers except in the shared block), wake-up by event or polling | The module is only started by the profile (dependency in an ExHeader override, or `luma/sysmodules`) and the game finds it through its service name | Module absent = game does the jobs itself on core 0..2 |
| **A.3** `qtm` replacement only (the stub) | `qtm`'s thread time on core 3 and its crash class. Core 3 then has `spi` alone | Low for core 3; the risk of the stub is in section B and 3 (barrier, GSP session) | Low to medium | Profile (section 3) | Real `qtm` returns when the profile is off |

The S7 tests decide A.1 versus A.2 before any code is written: **S7.1** shows `0xD9001BEA` (the expected kernel refusal) and **S7.2** shows whether `svcSetThreadAffinityMask` / `svcSetThreadIdealProcessor` can move a core 2 thread to core 3 without any Luma change (3dbrew says those are the only checks, so a move SVC may be unchecked, **T**). If S7.2 works, **no kernel change is needed**: the game creates the thread on core 2 and moves it. If S7.2 fails but S7.3 (BASE process thread on core 3) works, use A.2; use A.1 only if the owner wants threads inside the game process.

### A.1 design in detail (only after S7.1 and S7.2 are known)

Where: `CreateThreadHook` in `k11_extension/source/svc/CreateThread.c` (**V**, it is the only point before the check). Sketch, no code:

1. Condition: profile bit set, caller is an APPLICATION-memory process with the kernel flag `0x2000` (access to core 2, which our CIA already has), and `processorId == 3`.
2. The kernel's own check is `processorId == 3 && process memory type != BASE`. The hook gets past it by one of two means, in order of preference:
   - (i) call the kernel `CreateThread` with `processorId = 2`, then move the new thread to core 3 using the same kernel function that `svcSetThreadAffinityMask` ends in (found by a pattern in `main.c`, the way `CreateThread` is found). The thread starts on core 2 for a moment.
   - (ii) change the memory-type nibble of the calling process's flags word from `0x1xx` to `0x3xx` for the duration of the call and restore it. The window is a few microseconds on the same core; the access from other cores to that word has to be checked (T: which kernel code on other cores reads it, for example while another thread allocates memory).
3. Either way the hook must clear the change on every return path, and must refuse (return the stock result) if the profile bit is clear.

Luma `REDIRECTAPPTHREADS` already sends app threads from core 1 to core 2; it must stay compatible (the hook handles `processorId == 3` first, then falls to the existing code).

## 3. B. QTM RAM and the qtm stub

### B.1 The stub system module

What it is: a small BASE-region system module, title ID of `qtm` (`0004013020004202`, file `0004013000004202.cxi`), built by our `makerom` flow like the supervisor.

- **ExHeader.** Built from the owner's own `qtm` ExHeader dump as a base (the supervisor's autostart already does this for the HOME Menu: dump once with GodMode9, never committed, never shipped). From it the stub keeps: service access list (`qtm:u`, `qtm:s`, `qtm:sp`, `qtm:c` registration rights), dependency list, handle table size, kernel version and SVC mask rules as far as it needs them. It drops: the `MapStatic` / MapIO descriptor for `0x1E800000`-range memory, any camera, i2c, mcu, cfg service access it does not need, and the "ideal processor 3 / affinity" fields (stub ideal processor 1, affinity 1, one thread at a low priority on core 1). Title ID low byte stays `02` (PM panics otherwise, supervisor.rsf note). Without a qtm dump the stub cannot be built correctly; the desk step S0 (below) provides it. **A**
- **Code.** One thread: `srv` register the four names; `svcReplyAndReceive` over the server ports and sessions; a table of the commands in 1.2. No camera, no i2c, no cfg reads, no timers, no allocation after start-up (static buffers). Up to 3 simultaneous sessions as the real service allows (GSP, Rosalina's stolen one, one more).
- **State.** One word, `qtm_status` (0 enabled, 1 SS3D disabled, 2 unavailable; initial 2), and a "blacklisted" flag. libctru says the flag is set when the last `SetQtmStatus` was UNAVAILABLE. Rosalina hides its QTM menu when the status is UNAVAILABLE and the flag is false, so the stub starts with status 2 and the flag false, and `SetQtmStatus` changes both as libctru describes. **A**
- **Profile service.** The stub also registers one extra name, `ctrdk:no3d`. Its one command returns the profile bit mask (stub active, core 3 free, QTM RAM unmapped by `qtm`, barrier driven by stub yes/no, version). This is how a game detects the state (section 4).
- **Log.** A line per start-up step and per unknown command, to `sdmc:/3ds/ctrdk/no3d.log`, written only when "Debug mode" is on (owner rule: debug off = nothing debug runs). The "ready" marker that ends the boot guard (section 3) is the one write that is not debug.
- **Size.** Code and static data in a few tens of KiB; BASE heap smaller than the real `qtm` (which also frees some BASE region for a worker module, **A**).

### B.2 Patching the real qtm instead (option B2)

A Luma IPS patch (`/luma/sysmodules/0004013000004202.ips`, same flag as other external modules) can change the real code: skip the creation of the tracking thread, return the "unavailable" status from the start, skip the use of the N3DS extra memory. Needs the owner's `qtm` code (GodMode9 dump, kept on the owner's SD only, never in the repo or any release) and a reverse-engineering pass with the REA tools to find the thread creation, the expander thread, and the `.bss` mapping. Advantages: the barrier and expander code stay as Nintendo wrote them, so HOME's 2D and 3D display do not change at all; the service surface is identical, so no unknown command can occur. Disadvantages: a patch file contains Nintendo code bytes (do not distribute; generate it on the owner's console from the owner's own `qtm` with a small tool, like the ExHeader base), it depends on `qtm` version (v3072, v2052, ... pinned by hash), and the RAM question stays: patching out the use of `0x1E800000+` may be hard if the CodeSet itself is placed there (T).

Recommendation: stub first (B.1), because it is small and testable. Use B2 if the stub shows the barrier problem in section 3 or a command GSP needs that the stub gets wrong.

### B.3 Does the kernel's own use still block the RAM?

"QTM Services and Kernel11" (3dbrew) means we cannot assume the range is free after `qtm` is gone. Test order (read-only first, as in `QTM_RECLAIM.md` steps 1 and 2): the game ExHeader maps `1ea00000-1eb7ffff:r`; with the stub active (A.3) it copies the range at boot and 10 s later to the SD card.
- All zero, or constant for the whole run, in several states (HOME, sleep and wake, slider up and down, the game): nobody writes there. Next the small write test (QTM_RECLAIM step 3, 4 KiB, pattern, check, restore).
- Some words change: Kernel11 (or GSP) uses them. Record which offsets (the changed offsets give a usable sub-range), and the answer for the rest is "free only above the highest changed offset" (a candidate only if the changed area is at the start or at the end).
- The range as seen from the stub's own process is not mapped, so a bug in the stub cannot corrupt it.

## 4. C. Global versus per game: the opt-in and the restore path

A system module replaces `qtm` for **every** title while it is loaded: no head tracking, no super-stable 3D, no 3D parallax correction, in all titles and in HOME. That cannot be avoided. What can be limited is **when** it is active, and the boot is the only moment the choice can be made, because PM starts `qtm` at boot (title list note) and never again. Pass-through at run time (a stub that forwards to the real `qtm` after the game ends) is not practical: the real `qtm` is not a program the stub can start under the same title ID, and a second process of the same service name cannot register (**A**). So "pass-through" is: the profile off means the stub is never loaded.

### 4.1 How the profile is chosen (in the patched Luma)

| Trigger | How it works | Notes |
|---|---|---|
| **Held button** | A payload `sdmc:/luma/payloads/start_<button>.firm` (the existing `luma-watchdog` install, README "Install"): Luma runs it only when the button is held at power on; a normal power on runs stock Luma | Zero files to remove; leaving the profile = reboot without the button. No effect on a restart from software, because Luma reads buttons only at power on |
| **One-shot flag file** `sdmc:/luma/no3d/profile` | The patched ARM9 reads the file at boot. If it exists and the checks below pass, it **deletes the file first** and then sets the profile bit for this boot only. The game (or the supervisor) writes the file and asks for a restart, the next boot is the profile boot, the one after is stock | A crash in the profile boot cannot repeat (the file is gone). Needs the patched Luma as `boot.firm`, or as the payload with the button held at that boot (S1 note in README: payload starts after the exception-dump step) |
| Both | The profile is on if either trigger is present and neither "off" escape below is present | |

The profile bit is a per-boot value in Luma's `bootConfig` (not saved to `config.ini`); loader and the kernel extension read it through the same Luma config words that `svcGetSystemInfo(0x10000, 3)` already returns (**V** that the word exists; **T** which bit of it is free in v13.5).

Effects of the bit:
1. Loader (`RegisterProgram`, `patcher.c`): for title low word `4202` only, and only when the bit is set, the stub is opened from `sdmc:/luma/no3d/0004013000004202.cxi` (not from `/luma/sysmodules/`, so "Enable loading external FIRMs and modules" stays whatever the user has it). Without the bit this branch never runs.
2. `GetSystemInfo` (k11): a new `0x10000` parameter returns the profile bits to user code.
3. `CreateThreadHook` (k11): the core 3 relaxation of A.1 is active only with the bit (only if A.1 is needed).

### 4.2 Escapes and the restore path

All of these end in stock behaviour; none needs a working top screen.
1. **No flag, no button**: stock Luma, real `qtm`. This is the normal state.
2. **Preflight in ARM9 before the bit is set.** The patched ARM9 checks the stub file: it exists, the NCCH magic and the ExHeader title ID are right, the size is within a limit, and a sidecar `no3d.sha256` matches (written by the installer, the same idea as `svcheck.py` for the supervisor). Any failure: profile off, the flag file deleted, a distinct LED colour. A broken file therefore cannot reach loader, where a failure stops the console.
3. **Boot guard.** The ARM9 writes `sdmc:/luma/no3d/booting` before it sets the bit. The stub deletes it as soon as it has registered its services and served its first command (a GSP command: proof that the core of the system works). If the file is still there at the next boot, the last profile boot failed: profile off, flag deleted, `no3d/failed` written (the game and tools read it), and the profile stays blocked until the owner removes `failed`. Same pattern as `sv_launch.pending` of the supervisor.
4. **Hold L+R (or SELECT) at power on**: forces profile off even if a flag is present; Luma's boot menu (hold SELECT) also lets the user turn off external modules.
5. **PC repair**: delete `sdmc:/luma/no3d/`.
6. **Supervisor and the ARM9 watchdog** (docs `ARM9_WATCHDOG_DESIGN.md`): a hung profile boot is rebooted by the ladder; the flag is already consumed, so the reboot is a stock boot.
7. **qtm death or GSP hang with the stub.** If the stub crashes, GSP loses `qtm:sp` and HOME goes dark. The stub keeps one thread and no heap use after start so that this is unlikely; the guard in item 3 catches a crash before first use, the supervisor/watchdog ladder catches it later, and both lead to a stock boot.

What the console does in the profile, in the HOME Menu:

| Item | What to expect | Evidence |
|---|---|---|
| Power on, boot logo, HOME Menu | Same as stock if GSP's LCD power-on gets its answers (`NotifyTopLcdPowerOn` success, `IsExpanderInUse` false) | **T**: GSP might need the real power-on sequence of the expander to finish |
| 3D slider down (2D mode) | GSP switches the top LCD with mode 0; the stub answers success. The picture should be normal. The risk: the barrier is "all transparent" in 2D only if `qtm` set it. If the expander is left unconfigured the top screen may show a barrier pattern or stay dark | **T**. This is the first thing S5 looks at |
| 3D slider up | HOME Menu 3D content, 3D camera previews and 3D apps may show a doubled or blurred image, since the barrier is not steered. The system's own 3D (no head tracking) only needs a static barrier, which the real `qtm` sets in SS3D-disabled state ("matches O3DS") | **T** |
| System Settings, 3D / super-stable 3D | The toggle can show "unavailable" like on a New 2DS XL, or a normal switch that does nothing; calibration screens do nothing | **A** |
| Rosalina menu (SELECT) | Opens normally; its New 3DS QTM entry is hidden or inert (`GetQtmStatus` and `IsCurrentAppBlacklisted` answered) | **V** from `n3ds.c` |
| Sleep, wake, shell open and close | GSP and the stub exchange `NotifyTopLcdPowerOff/On`. The stub subscribes to no notifications and holds no sleep lock, so it cannot block sleep | **A** |

If the barrier is the problem, there are two mitigations, in order: (1) the stub also drives the expander to the "2D" state (needs `i2c::QTM` service access and the expander's device id and register values, both readable from the owner's `qtm` dump with REA, **T**), keeping the same profile; (2) fall back to B2 (patch the real `qtm`), which leaves the expander code in place. The owner's rule is to report this honestly: the profile may need the 3D slider to stay down.

### 4.3 How the game detects the resources (and uses them only then)

Order of checks, stop at the first "no":

1. `srvGetServiceHandle("ctrdk:no3d")` works: the stub is the one running (a normal system has no such name). The reply gives: ABI version, stub active, "core 3 usable by an application" (profile k11 relaxation on), "QTM RAM unmapped by qtm" (always yes with the stub), "barrier driven by stub" (yes/no), and a one-word health counter.
2. `svcGetSystemInfo(0x10000, <profile param>)` returns the same bits from the kernel extension; this works even if the stub is not the reason (the k11 change alone). A normal Luma returns an error for the unknown parameter: no profile.
3. For core 3, the game still proves it works: create the probe thread with `processorId = 3`; if the result is not success, it does not use core 3 this run (no retry loop, no log spam).
4. For the RAM, the game's CIA maps the range always (the ExHeader cannot be changed per boot), but the game reads or writes it only after items 1 and 2 say "free" **and** the S-stage snapshot rule of B.3 has marked the region as free in a version-pinned table (a test result stored by the dev tool, not a guess). With a stock `qtm` the game never touches it.

`libs/ctr-devkit/include/ctrdk/no3d.h` (new): `ctrdk_no3d_query(CtrdkNo3d* out)` returning a plain struct; it never aborts and returns "not active" on any error.

## 5. Effort and licence

| Part | Licence | Size | Depends on |
|---|---|---|---|
| no3d-stub (module, rsf, host test harness for the IPC table) | MIT | small (a few hundred lines) | the owner's qtm ExHeader dump (to derive the rsf) |
| ctrdk no3d client + install tool (`no3d.py`: preflight, sidecar hash, flag write, status) | MIT | small | stub |
| luma-no3d patches: arm9 profile choice and guard, loader branch, GetSystemInfo parameter | GPLv3, marked as modified per Luma Additional Terms 7.b/7.c like `luma-watchdog` | medium | the `luma-watchdog` build, one patch each |
| luma-no3d k11 core 3 hook (A.1) | GPLv3 | small but risky | S7.1 and S7.2 results |
| A.2 BASE worker | MIT | medium to high | S7.3 result |

The MIT code includes no Luma source: the link is the documented behaviour (files on the SD card, a service name, a `svcGetSystemInfo` parameter). The stub is not a Nintendo binary and contains no Nintendo code. The owner's `qtm` dump stays on the owner's SD card and is not an asset of any CIA, 3dsx or release (repo rule: no game or system assets in the CIA).

## 6. D. Staged experiment plan

Smallest and safest first. Stop at the first surprise. Every step marked "go" needs the owner's explicit approval; nothing here runs on the console without it. Agents never poll or sleep while a run is on.

| Step | What | Proves | Risk | Recovery | Go |
|---|---|---|---|---|---|
| **S0** (desk) | Owner dumps the `qtm` title (`0004013020004202`, each version on the console) with GodMode9 to the SD: ExHeader and `.code`. Read the ExHeader: MemoryMapping list, service access, dependency list, kernel flags, who lists `qtm` as a dependency. REA on the code: thread creation, expander thread, i2c device id, which commands exist | the input for the stub's ExHeader; where `qtm`'s `.bss` is; whether GSP needs more than the 1.2 table | none (read-only SD file) | delete the dump | for the dump only |
| **S1** | `core3test` S7.0 (read-only list of threads per core) | what runs on core 3 now; the thread priorities of `qtm` and `spi` | none | n/a | yes (console run) |
| **S2** | `core3test` S7.1 then S7.2 (already built, `docs/archive/CORE3_TESTS.md`) | whether the kernel refuses core 3 (expected `D9001BEA`) and whether the move SVC works without any Luma change | low (an error code) | the app ends in HOME by itself | yes |
| **S3** | `core3test` S7.3 (kernel registers, read-only). `MP.W` stays out | MPCore registers of core 3; the core 3 baseline | low (a bad kernel read ends in a Luma exception and a reboot) | reboot | yes |
| **S4** | Read-only QTM RAM snapshot with the **real** `qtm` (QTM_RECLAIM step 1): ExHeader `1ea00000-1eb7ffff:r`, copy at boot and at +10 s, in HOME, in the slider-up and slider-down states, after sleep | which bytes live with the real `qtm`; baseline for S9 | low (a read cannot corrupt `qtm`; the CIA may fail to start if the mapping is rejected) | uninstall the CIA | yes |
| **S5** (desk) | Build the stub and a host test of the IPC table with captured command buffers (all 1.2 rows). Pin the `qtm` version hashes | the stub's code matches the table; no console | none | n/a | no |
| **S6** | **Stub dry run**: the stub under its own dev title ID (not `qtm`), registering `ctrdk:no3d` only, started like the supervisor (SD route, `sv_launch.pending`-style marker). A small client sends the 1.2 commands to it | exheader accepted by loader/PM, memory use, its thread runs on core 1, service registration, no effect on `qtm` | low, same class as the supervisor start (a loader failure stops the console; the preflight covers it) | delete `luma/sysmodules/<devtid>.cxi` on a PC | yes |
| **S7** | **Replacement test, stock Luma**: put the stub at `/luma/sysmodules/0004013000004202.cxi` with external modules on (global, so a short test window), boot, watch: HOME 2D, slider up, sleep and wake, Rosalina menu, a normal game and the S4 snapshot again | whether GSP and HOME accept the stub; what the top screen does without the barrier; whether the QTM RAM is then constant | **medium**: a failure can blank the top screen or stop the boot; a qtm crash class event can need a power cycle (previous incident class: `QTM_RECLAIM.md` section 4) | hold SELECT at power on (Luma menu, turn off external modules), or delete the file on a PC | **yes, explicit** |
| **S8** | If S7 shows a barrier problem: stub with the expander written (mitigation 1) or the B2 patch of the real `qtm` | the HOME Menu stays usable | medium | as S7 | yes |
| **S9** | QTM RAM write test, with the stub running (QTM_RECLAIM steps 3 and 4: 4 KiB at the top, pattern, wait 60 s, check, restore; then the whole candidate with a checksum) | the range is free | medium (a Kernel11 use could crash) | reboot, S7 recovery | yes, explicit |
| **S10** | **luma-no3d profile**: the ARM9 choice (button and one-shot flag), the preflight, the boot guard, the loader branch, the stub in `/luma/no3d/`. Test: no flag boot is stock, flag boot is profile and the flag is gone, a deliberately broken stub file is refused with the LED colour, a boot guard failure blocks the next profile boot | the opt-in and every escape of 4.2 | medium (Luma firmware change, built like `luma-watchdog`, held-button payload first) | stock `boot.firm`, delete `/luma/no3d/` | yes |
| **S11** | Core 3 for the game, whichever route S2 chose: (a) move SVC, (b) A.1 hook, (c) A.2 worker. One counting thread at a priority below `spi`, 60 s, then the real jobs. Watch bus contention, touch and slider behaviour, `spi` and `qtm` dumps | a useful and safe core 3 | highest of the plan (see ARM9 watchdog design 7.5/7.6) | profile off; supervisor and watchdog ladder | yes |
| **S12** | Game integration: `ctrdk_no3d_query`, use of core 3 and the RAM only if the answers say so; a switch for the A/B test, removed after the test (repo rule) | the end-to-end result | low code risk | switch off | yes |

Open points (all T): which Luma `bootConfig` bit is free; whether GSP tests the model before it calls `qtm:sp` commands; the barrier state without `qtm`; what Kernel11 keeps in `0x200000-0x37FFFF`; whether the move SVCs are real on this kernel; whether a thread on core 3 has any CPU time limit; the real `qtm` ExHeader (S0).
