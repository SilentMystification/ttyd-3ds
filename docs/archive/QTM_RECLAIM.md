# Can the game get more of the QTM RAM?

Research only (2026-12-04). No code, build, console or emulator was used. Question from the owner: if stereo 3D and head tracking are dropped, can the game map more than the 2 MiB it has now at `0x1E800000`?

Short answer: at most 1.5 MiB more, CPU only, and nobody has shown that it is free. Nothing on 3dbrew or in libctru says that stopping head tracking frees it. Treat the extra 1.5 MiB as owned by `qtm` until a read-only experiment shows otherwise.

## Sources

| Source | Used for |
|---|---|
| 3dbrew "Memory layout" (raw) | physical and virtual ranges, who uses the 0x200000+ part, GPU reach |
| 3dbrew "QTM Services" (raw) | the commands and the sessions |
| 3dbrew "NCCH/Extended_Header" (raw; "ExHeader" is a redirect to it) | the MapIO / MapStatic descriptors |
| 3dbrew "New 3DS", "Title list" (raw) | what the New 3DS added, qtm title ID, that qtm is the only New 3DS module started at boot |
| libctru `os.h` and `qtm.h` (local devkitPro copy) | `OS_QTMRAM_*`, the qtm.h text |
| Luma3DS master: `sysmodules/loader/source/loader.c`, `patcher.c`, `hbldr.c` | what Luma does with ExHeaders and kernel capabilities |
| Azahar `src/core/memory.h`, `src/core/hle/kernel/memory.cpp` | an emulator's model of the same region (not hardware proof) |
| This repo: `port3ds/rsf/ttyd.rsf`, commit `f1e55283`, `docs/PORT_3DS_PLAN.md` 5.7, `docs/console_pulls/20261130_qtmbench/README.md` | what the port does and what was seen |

The 3dbrew page "QTM" (raw) is empty; the real page is "QTM Services".

## 1. Layout

| Item | Value | Source |
|---|---|---|
| Physical | `0x1F000000`, 4 MiB ("New 3DS additional memory") | 3dbrew Memory layout; libctru `OS_QTMRAM_PADDR`, `OS_QTMRAM_SIZE` |
| Virtual in a process | `0x1E800000`, 4 MiB, only if the ExHeader maps it | 3dbrew ("access to this is specified by the exheader"); `OS_QTMRAM_VADDR` |
| Application part (retail titles, the port) | offsets `0x000000-0x1FFFFF` | port docs; 3dbrew implies it (the rest is "used by QTM") |
| qtm and kernel part | offsets `0x200000-0x37FFFF` (`0x180000` = 1.5 MiB) | 3dbrew: "used by QTM Services and Kernel11, starting at offset 0x200000, size 0x180000" |
| Kernel only | the last 128 KiB, offsets `0x380000-0x3FFFFF` | libctru `os.h` ("last 128 KiB reserved by kernel"); Azahar maps `size - 0x20000` |
| GPU reach (New 3DS) | only the first `0x200000` | 3dbrew. The PICA reads our 2 MiB correctly (qtmbench). GSP has `vaddr->paddr` code for the whole region, but the GPU cannot reach offsets 0x200000+ |
| Cache attribute | whatever the ExHeader descriptor says. Our `.rsf` `MemoryMapping` range with no `:r` is a static (cacheable) mapping. Bit 20 of the second descriptor is "static (cacheable), otherwise IO" | 3dbrew Extended_Header |

So the possible gain is 1.5 MiB (`0x1EA00000-0x1EB7FFFF`), and the GPU could not use it. For the port that means CPU-side buffers only (the gx record, `gx ring`, logs), not textures, command lists, vertices or indices. The texture pool and `gx index` would stay in the first 2 MiB.

What `qtm` uses the 1.5 MiB for is not documented. The only hint is in `qtm.h`: `singletonQtmPtr` is "in QTM's .bss, located in N3DS extra memory". That suggests the qtm process keeps its writable data (and maybe its heap) in that RAM. Camera frames and face-tracking buffers are a guess, not a fact. A New 3DS XL's `qtm` needs this memory for the head tracker.

## 2. Who owns the rest at run time

- `qtm` is the only New 3DS-specific module that starts at boot (Title list; title `0004013020004202`). A system module's memory is set up when it starts and stays until the module ends. No source describes a mapping that comes and goes with tracking.
- Nothing documents a command that stops tracking and frees memory. The `qtm:u`, `qtm:s`, `qtm:sp` commands (QTM Services, libctru) are: get tracking data, manual IR LED control, barrier position and auto barrier control, camera lux, calibration, `SetQtmStatus` (enabled, SS3D disabled, unavailable), and the `qtm:sp` LCD notifications (mode change, power on, power off, `IsExpanderInUse`). `SetQtmStatus(QTM_STATUS_UNAVAILABLE)` is the "blacklist" state: all QTM functions off, but it is a flag, not a release of RAM. There is no "EnableManualIod", "SetCameraLedState" or "QTM_SetIrLedCheck" command in the sources; the closest are `EnableManualIrLedControl` and `SetIrLedStatus`.
- Tracking starts when a client asks and the camera is free ("Head tracking is not usable when any other process is using any of the cameras", error `0xC8A18008`). Whether `qtm` frees its buffers when the camera or the 3D slider is off is **not documented**. The barrier thread runs with the 3D slider independent of head tracking (qtm.h: the expander thread, "SS3D"). GSP always holds a `qtm:sp` session, so qtm cannot be ended (see `docs/archive/ARM9_WATCHDOG_DESIGN.md`: never end a system module).

Conclusion: assume qtm holds the 1.5 MiB at all times, including with 3D off.

## 3. Can the ExHeader map more

- The ExHeader descriptor `0b11111111100x` pair (start, end) maps a range; 28 descriptors per process. `0x1E800000-0x1EBDFFFF` fits the 4 MiB window. Page granularity.
- Overlap with another process: static mappings of one physical range by several processes are normal (VRAM, DSP RAM). Azahar checks only that the range lies inside a known area (`N3DS_EXTRA_RAM_*` minus `0x20000`). The real kernel is closed source; no source says it rejects overlap or limits the size to 2 MiB. The 2 MiB limit of retail titles is a convention, not a documented check.
- Luma: `loader.c` `LoadProcessImpl` passes the ExHeader's descriptors to `svcCreateProcess` unchanged; for applications it only changes the memory type and system mode (the `memoryOverrideConfig` options). `hbldr.c` builds descriptors for 3dsx titles and gives them no QTM mapping (VRAM read-only, DSP, IO only). I found no QTM-specific patch. `/luma/titles/<TID>/exheader.bin` (`loadTitleExheaderInfo`) replaces the ExHeader, needs "Enable game patching", and aborts the module on a size mismatch. Our CIA does not need it: we change our own `.rsf` (`port3ds/rsf/ttyd.rsf`, `MemoryMapping`), and a CIA carries its ExHeader.
- To test, change `1e800000-1e9fffff` to a larger range, or add a second read-only range `1ea00000-1eb7ffff:r`. A read-only mapping cannot corrupt qtm.

## 4. Risks

- The qtm sysmodule crashed when the port wrote from `0x1EA00000` (commit `f1e55283`, 2026-11-22; "mapping more crashed the qtm sysmodule" in `ttyd.rsf`). That hardware log is not in the repo, so the failure mode (fault in `qtm`, GSP hang, console reset) is unknown. Dump 22 (`qtm`) also exists without our writes (SUPERVISOR_PM_PANIC.md): the console's baseline is not clean, so a qtm crash proves little without a control run.
- A qtm crash can hit GSP (it holds `qtm:sp` and calls it on LCD power and mode changes). This is the same class as the loader and gsp dumps 28 and 29. Expect a frozen top screen or a console that needs a power cycle, and no clean HOME exit.
- HOME menu, 3D-using system applets and the sleep path run with `qtm` alive. If our process overwrites qtm's data, the crash can come after the game ended. Our process cannot restore qtm's state; a read-only mapping is safe, a write is not.
- Dropping 3D alone does not stop qtm (it starts at boot). The game cannot take qtm's memory "politely": there is no handshake.
- Even if the RAM were free, the GPU cannot use it, so the 60 fps goals for textures and GPU data gain nothing. The one candidate for 1.5 MiB of CPU-only RAM is a larger `gx record` or `gx ring`; check first that this A/B is wanted (`place=gx_record:heap` against QTM already is an open A/B).

## 5. Staged experiment plan

Every console step needs the owner's go. Do the steps in order and stop at the first surprise.

| Step | What | Risk | Needs the owner's go |
|---|---|---|---|
| 0 | Desk: read `qtm`'s ExHeader from a NAND or title dump (title `0004013020004202`, e.g. with GodMode9, or Luma's `loader` custom command `0x102`) and read its `MemoryMapping` list and its segment addresses. That shows which virtual range `qtm` maps and where its `.bss` is. Also check with a map walk (`svcQueryMemory`) of the game process for `0x1E800000-0x1EC00000` now. | none | for the dump only (read-only, SD file) |
| 1 | Read-only mapping: add `1ea00000-1eb7ffff:r` (second `MemoryMapping` line), boot, query it, then read the 1.5 MiB. Copy it to SD at boot (a snapshot A), again 10 s later (B) in the title, after the HUD shows head tracking on or off. Compare A and B offline. Run once with 3D slider up and head tracking busy (a qtm client such as a lenny example or Mii Maker), once with the slider off and no camera client, once after HOME and back. No writes. | low: a read cannot corrupt qtm; the risk is that the CIA ExHeader is rejected at launch (then it simply does not start) | yes, a console run |
| 2 | Analysis of step 1: which bytes change with tracking on, off, slider down. All-zero or constant = unused or idle; changing = live data. Only an all-zero, constant region in every state is a candidate. If the whole 1.5 MiB changes, stop: the answer is no. | none | no |
| 3 | A write test on a small piece of the candidate (4 KiB at the top of the range, never the kernel's last 128 KiB): write a pattern, wait 60 s, check it, restore the old bytes. 3D off, no camera client, supervisor off. Watch for a `qtm` dump and for the top screen. | medium: a qtm crash can need a power cycle; repeat only once | yes, explicit |
| 4 | Widen to the whole candidate and run the normal game (60 s) with a checksum of qtm's bytes before and after. Then HOME, sleep and wake. | medium | yes |
| 5 | Only if step 4 passes: the port uses the extra range only for CPU-only buffers, behind a switch (the repo's switch rule: removed after the test). | code change | yes |

Not recommended, whatever the result: stopping or replacing `qtm` (Luma `/luma/sysmodules/` replacement, `PMAPP_TerminateTitle`) to free memory. GSP holds a `qtm:sp` session, and a replacement that does nothing leaves GSP waiting (`docs/archive/ARM9_WATCHDOG_DESIGN.md`).

## Open facts that no source gave

1. What exactly `qtm` keeps in offsets 0x200000-0x37FFFF, and whether it ever unmaps or zeroes it.
2. Whether the real kernel limits the ExHeader range to 2 MiB or rejects overlap with `qtm`'s mapping.
3. What the 2026-11-22 hardware crash was (fault address, dump number).
4. The exact `qtm` ExHeader `MemoryMapping` list (step 0).
