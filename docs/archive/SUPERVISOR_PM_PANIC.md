# Supervisor and the `pm` kernel panic (2026-12-03): investigation

Status: investigation (2026-12-03). The fix list of section 4 is implemented (items 1-6 in `libs/ctr-devkit/supervisor`, docs in `docs/archive/CTR_DEVKIT_PLAN.md` "Opt-in rule and the 2026-12-03 incident"; untested on hardware). The text below is the analysis as written before the fixes. Evidence levels: **V** verified here (dump bytes, Luma3DS source, a build of Luma's `pm` here), **A** argued from V facts, **T** needs a console test or a file from the SD card. Nothing was run on the console.

## Short answer

1. Dump 26 is **not** a call from our module into `pm`. The 0x28 bytes of stack in the dump show `pm`'s main thread inside its start-up function `initSystem` (the "wait for sm" loop), before `main()`. That happens once per boot, before any `pm:app` request can exist. Nothing in our module runs at that time, and `pm` never reads our module at that time. (V for the stack, A for the conclusion.)
2. The exact faulting `pm` instruction is **not pinned**: the console's `pm` binary is not available here, and a `pm` built from the Luma3DS snapshot does not have the same layout (the dump's `r6=00106468` is outside that build's `.rodata`). What is certain: pc is a result code used as a branch target (`bx`/`blx` to `r4`, ARM mode, bit 1 dropped), and r4 is the `0xD88007FA` that `initSystem` uses as its loop sentinel.
3. Dump 27 (`spi`) has the shape of two earlier dumps from before the supervisor (22 `qtm`, 21 `fs`, 15 `socket`). This console crashes system modules now and then without our module. Cascade of 26 or a second independent fault: not decidable from the dumps.
4. Port 5051: no proof either way, because the module's own log (`sdmc:/3ds/ctrdk/supervisor.log`) was not read. Two design points of the module have no precedent in Luma3DS and are the first suspects: `MemoryType: System` (every Luma3DS sysmodule is `Base`) and a 0x20000 soc buffer (Rosalina, the only sysmodule that does this, uses 0x60000 from `MEMOP_REGION_SYSTEM`). A third: the module sets `srvSetBlockingPolicy(true)`, so `socInit` fails at once when the `soc:U` port is full instead of waiting.

## 1. The `pm` dump (26)

Parsed with `libs/ctr-devkit/devupdate/lumadump.py`, then by hand (file is 188 bytes; header 0x28, registers 0x5c, **code dump size 0**, stack dump 0x28, then name/title).

Why no code: pc `d88007f8` is a kernel-space address, so Luma has no code to dump. The stack dump is exactly `0x10000000 - sp` bytes: `sp = 0fffffd8` is 0x28 below the top of the main thread's stack (0x10000000). So the dump holds the whole used part of the main stack (V).

| sp + | address | word | meaning |
|---|---|---|---|
| 0x00 | 0ffffd8 | 0 | |
| 0x04 | 0ffffdc | `00104f6c` | return address (text) |
| 0x08-0x10 | | 0 | |
| 0x14 | 0ffffec | `00101a24` | return address (text) |
| 0x18-0x20 | 0fffff0-f8 | 0, 0, 0 | r4, r5, r6 as pushed by `initSystem` |
| 0x24 | 0ffffffc | `0010003c` | **the return address of `bl initSystem` in `startup`** |

`0x10003c` is the instruction after `bl initSystem` (at `0x100038`) in `pm`'s `_start`/`startup` code. That code is fixed (clear bss, `bl initSystem`, set up argc/argv, `bx` to main), and my build of `sysmodules/pm` from the Luma3DS snapshot has it at exactly that address (V). `initSystem` pushes `{r4,r5,r6,lr}` at 0xFFFFFFF0..FC. If `main()` had started, its own `push {r4,r5,r6,lr}` would have overwritten 0xFFFFFFFC with the exit-stub address. It did not. So the fault is inside `initSystem`'s call tree: two call levels deep (`00101a24` and `00104f6c` are return addresses into text; lr `00104e24` is a third), 0x28 bytes below the top.

Registers: r4 `d88007fa` equals the literal pool constant of `initSystem` (`for (res = 0xD88007FA; res == 0xD88007FA; svcSleepThread(500 µs)) res = srvPmInit();`, `pm/source/main.c`). In `pm` that value is stored only there (grep of the whole `pm/source`: one place). pc `d88007f8` = r4 with bit 1 dropped: a `bx r4`/`blx r4`-style jump with r4 holding the result, then a prefetch abort at a non-mapped kernel-space address. r0 `d9006407` is a Luma `sm` result: `checkServiceName` in `sm/source/services.c` returns it when the name has a NUL before its stated length (the only place that value is produced). It is a result of an IPC to sm in `pm`'s register r0, nothing more can be derived from it without the binary.

What `0xD88007FA` means: level 27, module 1 (kernel), summary 4 (not found), description 1018: `svcConnectToPort` finds no named port `srv:pm` yet. `docs/archive/CTR_DEVKIT_PLAN.md` and `supervisor/main.c` call it "port full / not ready"; it is "port name not registered" (V: decode of the bits; Luma `loader/plgldrInit` and `pm/initSystem` use it the same way). Every boot passes through it at least once, so this loop is normal; the abort is not.

### What this says about our module

- `pm` runs `initSystem` once, at power-on, as a firm module launched by the kernel. The module's load path (`PMAPP_LaunchTitle` -> `pm` main thread handler -> `loader`) runs on `pm`'s main thread **after** `main()`, at a depth of several hundred bytes, not 0x28. A launch request cannot be what dump 26 shows (A, strong).
- At power-on `pm` launches only NS (`autolaunchSysmodules`, `pm/source/launch.c`). Luma's arm9 reads `sysmodules/<name>.cxi` for the firm modules only by their names (`sm`, `fs`, `pm`, `loader`, `pxi`; `arm9/source/firm.c mergeSection0`): our file `0004013000FD8A02.cxi` is not read there (V). Loader reads `/luma/sysmodules/<TID>.cxi` only when something launches that TID (V, `loader.c`).
- The only boot-time hook is the autostart ExHeader override of the HOME Menu (`/luma/titles/<HOME TID>/exheader.bin`, `supervisor/autostart.c`). It is written only by an explicit `autostart on`, which needs the owner's dump `sdmc:/3ds/ctrdk/autostart_base_exheader.bin` and the module running. Even then PM loads dependencies from `main`/NS, not from `initSystem`. **T**: look for `exheader.bin` under `/luma/titles/` and for `sdmc:/3ds/ctrdk/autostart`.
- So the "module PM race" hypothesis 1 of the plan (PM launching the module while srv does not know it) does not fit the dump. Hypotheses 2 and 4 (two threads calling `pmApp`, terminate during launch) are also main-thread-after-boot events. Hypothesis 3 (PM early exit handling) is also after `main`. All four are unsupported by dump 26.

### What can still link dump 26 to us (A, weak)

- Memory pressure or memory corruption at boot, from a persistent change on the SD or in Luma's behaviour. The unreliable SD slot is a candidate for any process loaded with data from the SD, but `pm` and `spi` load nothing from the SD. Luma's loader patches code of a process at load time from `/luma/titles/<TID>/code.bin|code.ips` and `/luma/sysmodules/<TID>.ips|.cxi` if the files exist and the two Luma options are on. A short or wrong read of such a file can put bad code into **any** module launched at boot. **T**: list `/luma/sysmodules/` and `/luma/titles/` on the card; any `.ips`, `.cxi` or `code.*` file other than ours is a candidate. A card check (`f3`/`h2testw`) rules the card in or out.
- A game crash just before (dump 25, TTYD on core 2, pc `08000000`, lr 0) came first. The game's GPU and DMA work can write to physical memory of other processes if a command list or a copy goes wrong. This is the same class as dumps 15, 21, 22 from earlier. (A; nothing in the dumps proves it.)

### Evidence that separates the causes

| Question | Evidence for module | Evidence for SD or system | Where to get it |
|---|---|---|---|
| Was pm at boot? | n/a | stack words above (V) | done |
| Does our module run at boot? | autostart override present, or the cxi in `/luma/sysmodules/` read by a firm module name | none of those | files on the SD |
| Is this console's baseline unstable? | | dumps 15 (socket), 21 (fs), 22 (qtm) exist, all without the module in the picture | dumps 0-22 (V) |
| Is it repeatable with the module removed? | crash disappears | crash stays | boot 5-10 times with the `.cxi` moved away, no game run, count new dumps |
| Is the SD faulty? | | `f3`/`h2testw` errors; other `.ips`/`.cxi` files on the card | PC |
| Version of `pm` | | | Rosalina menu > System info; or GodMode9 dump of NATIVE_FIRM, then compare with a build from that Luma tag |

Luma's own exception screen counts as "kernel panic" for the owner: the pm abort on core 1 stops the system; the spi dump (27) can come from the same second on core 3, or from another boot.

## 2. Why port 5051 never opened

Facts (V from the code):

- `main` returns at once (process ends, no service) unless `sdmc:/3ds/ctrdk/supervisor.cfg` has `enabled=1` and no kill switch. `ensure()` writes `enabled=1` first. If the owner's "PM said running" came from a process that still existed (an `ensure` seconds earlier), the module was in `main` or later.
- The server thread (`server_main`) only starts after `srvEnableNotification` and `threadCreate`. It then loops `srvIsServiceRegistered("soc:U")`, `socInit(buf, 0x20000)`, and logs each new reason (and every 30 tries) to `supervisor.log`. That file is the one piece of evidence that decides this. It was not read.
- The heap is one `svcControlMemory(MEMOP_ALLOC)` of 0x51000 bytes in the process's own region. `MemoryType: System` in `supervisor.rsf`. Every sysmodule in the Luma3DS tree (`pm`, `sm`, `loader`, `rosalina`) is `MemoryType: Base`, category Other. PM's resource-limit table is built for Base sysmodules ("OTHER (BASE sysmodules)", `pm/source/reslimit.c`). `System` is the type of applets (HOME Menu etc.). I found no source that says System fails; I found none that says it works either (A).
- Rosalina, the one Luma sysmodule that uses `soc:U` (`rosalina/source/minisoc.c`): `srvIsServiceRegistered("soc:U")`, `srvGetServiceHandle`, **`svcControlMemoryEx(MEMOP_ALLOC | MEMOP_REGION_SYSTEM, 0x08000000, 0x60000)`**, `svcCreateMemoryBlock(..., 0, 3)`, `SOCU_Initialize(handle, 0x60000)`. It allocates from the SYSTEM region on purpose (it is a Base process: the Base region is small). Our buffer is a 0x20000 `memalign` out of a 0x51000 System-region heap, with the 0x4000 server stack and other buffers also in it. Size: 0x20000 is a third of the only value known to work in a sysmodule; the minimum the socket module accepts is not known here (T).
- `srvSetBlockingPolicy(true)` in `main` (non-blocking): in Luma's `sm`, `GetServiceHandle` with the non-blocking flag returns `0xD0401834` at once when the service's port has no free session (`sm/source/services.c`, line 187). `soc:U` has few sessions and the game itself (dev server on 5050), `ac`, `nim`, `frd` hold some. The loop would retry each second. A permanent full port is not likely, but a transient "full" costs a second each time and stays silent in a log that was not read.
- The 0xD88007FA retry in `__appInit` is correct. `socInit` needs `soc:U` registered and the `svcCreateMemoryBlock` to work for a block in this process's heap; both are the same calls Rosalina makes.

Known to fail: **no source says our approach cannot work**. What is certain is that it differs from the only working sysmodule example in memory type, region, size and blocking policy. Not proven: which, if any, matters.

Ranked candidates for "5051 never opened" (A, no log):
1. `socInit` or the buffer fails (size 0x20000, System type, allocation from the small fake heap) and the loop retries forever, silently on the SD log.
2. `soc:U` busy or not registered for a long time (game holds sessions); retry loop continues.
3. `main` ended early (config read failed on a flaky SD: `sv_config_load` reads the SD; a read error returns defaults with `enabled=0`, then `return 0` before any service). With "PM said running" taken from a stale PM answer. The SD angle matters here: **one failed `fopen` of `supervisor.cfg` makes the module exit silently**.
4. `srvEnableNotification` or `threadCreate` failed (both `return 0` silently).

## 3. The spi dump (27)

`spi` (`0004013000002302`), core 3, data abort, `far 0000000b`, pc `0010285c`. Code in the dump (disassembled here with `arm-none-eabi-objdump`): at `0x10285c` the driver does `strh r1, [ip]`. `ip` (r12) is `5` and was selected from a literal pool by the carry flag (`ldrcc`/`ldrcs`) just before: the SPI bus register address was never set (a table in `.data`/`.bss` that should hold the bus base was zero or invalid). r4 `1ec42800` (a SPI register page) is correct. This is a driver called with an uninitialised or corrupted per-bus table, not an IPC reply problem (V from the bytes; the cause of the bad table is not shown).

Comparison: dump 22 `qtm`, core 3, null read, same class. It exists before the supervisor ran on this console (the earliest supervisor-related dumps are 23 and 24, loader, NAND route). So "a system module on core 3 reads a null or zero pointer" is not new. Cascade or independent: not decidable. If it was the same boot as dump 26, a common cause (memory corrupted at boot, SD patch data) is as likely as one fault causing the other, because `pm` died in `initSystem` and so launched nothing further, while `spi` is launched by the kernel/firm side before NS. T: dump timestamps on the SD card, and whether the console panicked at boot.

## 4. Fix list for `libs/ctr-devkit/supervisor` (ranked)

None of these is proven to fix the panic, which dump 26 does not tie to the module. They remove differences from working Luma sysmodules and make the next failure readable.

1. **Make the module's state readable after any failure (evidence: the log was never read and decides Q2).** Write a small status file with a `fflush`+`fclose` at each stage (`main` entered, config read result, `enabled`, notif, thread created, each `socInit` try and its result, heap free bytes from `mallinfo`) to `sdmc:/3ds/ctrdk/sv_stage.txt`, and expose the same text through `ctrdk:sv` command 1/2 for the client. Do not use only the append log.
2. **`MemoryType: Base`** (and `ResourceLimitCategory: Other`, as now). All four Luma sysmodules use it; PM's table is made for it. Then allocate the soc buffer as Rosalina does: `svcControlMemoryEx(..., MEMOP_ALLOC | MEMOP_REGION_SYSTEM, ...)` + `svcCreateMemoryBlock(..., 0, 3)` instead of `memalign` from the fake heap. Evidence: `rosalina/source/minisoc.c`, the `.rsf` files. Risk: Base region is small, so keep the process heap small (0x20000 is enough without soc) and put only the soc buffer in the SYSTEM region.
3. **soc buffer 0x60000** (Rosalina's value) until a smaller value is shown to work, with the buffer outside the heap (item 2).
4. **Blocking policy:** call `srvSetBlockingPolicy(false)` (blocking) around `socInit`, or keep non-blocking but log `0xD0401834` as "soc:U full". Evidence: `sm/source/services.c` line 187.
5. **Config read errors must not end the module silently.** In `main`, a failed `sv_config_load` (file present but read fails) should retry 3 times and log to the stage file; "no file" and "enabled=0" stay a quiet exit. Evidence: an unreliable SD turns one failed read into a silent exit that PM later reports as "running" or "gone".
6. **Cap the damage of a bad start:** the game side must never call `ensure()` unless the opt-in switch is on (done in `plat/boot.c`), and on any `PMAPP_LaunchTitle` failure keep the 60 s back-off. Keep the `sv_launch.pending` marker (it works only if the card writes are real: with an unreliable card, `remove(CTRDK_SV_PENDING)` may fail; add `fsync`-like close checks and a read-back).
7. **Fix the docs:** `0xD88007FA` is "named port not registered" (module 1, summary 4), not "port full"; the plan's four hypotheses for `pm` are not supported by dump 26 (stack at `initSystem`); the doc claim "sp near the top of a stack: a thread at its entry, or the main loop calling through a pointer" should say `initSystem`.
8. **Controlled test plan (owner, no module changes needed):**
   - read `sdmc:/3ds/ctrdk/supervisor.log`, `supervisor.cfg`, `sv_launch.pending|failed`, listing of `/luma/sysmodules`, `/luma/titles`;
   - check the card (`f3`/`h2testw`);
   - with the `.cxi` removed and `/3ds/ctrdk` renamed, cold boot 5 times without running the game; see whether `pm`/`spi` dumps recur (they decide "module" vs "base");
   - note the Luma version (Rosalina > System info) and rebuild `pm` from that tag with the same devkitARM: then the register values `r6=00106468`, lr `00104e24` can be mapped to a function (the current build does not match).

## 5. What I did and could not do

- Built `sysmodules/pm` from `~/Documents/GitHub/ftpd/_examples/Luma3DS-master` (docker `devkitpro/devkitarm`, `pm.elf`; `makerom` is not in the image, the ELF is enough), disassembled with `arm-none-eabi-objdump`. `.text` is 0x55ec bytes at 0x100000, bss ends at 0x10b7b0. It matches the dump at `startup` (`0x10003c`) and at the bss end constant `0x10b7ac`, but not in `.rodata` (`r6 = 106468`) or at `lr = 104e24` (that address is the middle of `SRVPM_UnregisterProcess` in this build, not a return address): the console's Luma is not this snapshot, or was built with other tools.
- Disassembled the `spi` code window from dump 27 (0x60 bytes at pc-0x2c).
- Not done: identify the `pm` function (no binary), read any SD file, test anything on the console.

## 6. Recovery from an unreachable console (2026-12-04)

Problem: the console sometimes ends on a black screen with no ping, no FTP and no dev server, and needs a power cycle. Every such event in `build/console-session/{base_1204b,c2prof_1203e,next_1203,tex2_1202}/session.log` ("console unreachable") was in a session run with `--no-supervisor`, mostly at a game start or relaunch. The supervisor was not running, so nothing could act.

### What was wrong with the old watchdog (V, from the code)

- The watchdog ran in `watchdog_tick()` on the **server thread**, between requests, in `sv_serve()`. That thread starts after `socInit` succeeds (`main.c` `server_main`). A hang in `soc:U`, in `socInit` (it blocks while the port is full), in `poll`/`accept`, or in any request (a push, a 15 s receive, a `reboot` that sleeps 30 s) stopped the watchdog with it. **A soc hang meant no tick at all.**
- Stale heartbeat with the process still running meant terminate -> GPU reset -> launch. Ending a process stuck in GSP after a GPU hang is the sequence that crashed the console before (Luma dumps of `loader` and `gsp`).
- After `max_relaunches` it **gave up and disarmed**. The console then stayed black.
- The heartbeat itself is not affected by the network: `hb.c` is its own thread (priority 0x2F) on the `ctrdk:sv` IPC port. It copies two words and the system tick into a locked struct. The watchdog only reads that struct.

### What it does now (`libs/ctr-devkit/supervisor/wd.c`, `policy.c`)

One watchdog thread, created at start only when a game is known and `watch` > 0 (or a post-reboot resume is pending; otherwise no thread, no timer, no load). It waits on a kernel event with a 1 s timeout, copies the newest heartbeat, reads the process list (kernel SVCs only) and applies `policy.c`. It uses no socket, no GSP and no server state. It asks for core 3 (New 3DS; processes of the BASE memory region may create threads on core 2 and 3, libctru `thread.h`); if the kernel refuses it falls back to the default core. The core it really got is in `sv_state.txt` (`core=`) and in `status` (`wd ... core=`).

Ladder, in this order:

| Case | Action |
|---|---|
| Heartbeat fresh, paused (HOME, sleep, power menu, update), recovery | nothing; the hang timer restarts when the pause ends |
| Game process **gone** (not ended by the PC) and `relaunch_on_exit=1`, and a heartbeat was seen since the module started | relaunch: terminate (nothing to end), GPU reset, launch with the last switches; at most `max_relaunches`. Default is off: a clean exit to HOME stays a clean exit. A game that never sent a heartbeat is never launched at boot by the watchdog (only a pending post-reboot resume launches) |
| Game process **gone**, relaunch budget spent | **no reboot** (a stopped game is no hang): the watchdog disarms and logs `disarmed` |
| State unknown (emulator, no process list) | the same relaunch, while the budget lasts |
| Game process **runs** and the frame value did not move for `watch` s (4 x while `loading`, and 4 x before the first heartbeat) | **no terminate.** Reboot ladder |
| State unknown (no process list), budget spent, frame still not moving | reboot ladder |

Reboot ladder, each call on a helper thread with a 5 s bounded wait (so a hung service cannot block the next step), and after a success 20/15/10/10 s of waiting for the console to go down:

1. `NS_RebootToTitle(SD, game)` (boots straight into the game; its `ensure()` starts the supervisor again)
2. `APT_HardwareResetAsync` (own IPC, no `aptInit`: `APT:A` first, `APT:S` as the fallback, which libctru uses; both are in the rsf service list)
3. `PTMSYSM_RebootAsync(0)`
4. `svcKernelSetState(7)` (last, called on the watchdog thread itself: no service, nothing that needs core 1). **Untested**: its effect on hardware is not verified; the breadcrumb for this step says so

Limit: `sdmc:/3ds/ctrdk/sv_reboots.txt` (wall-clock seconds, one per ladder run, written before step 1). At most `reboot_max` (3) per `reboot_window_s` (1800). At the limit the watchdog disarms and logs, and the game is left as it is (it is NOT ended). Delete the file to reset it. An unset RTC counts every entry. A boot loop is therefore impossible: three reboots, then it stops.

Breadcrumbs (only on state changes, never periodic): `sdmc:/3ds/ctrdk/sv_state.txt` (overwritten: `state`, `detail`, `uptime_s`, `wall`, `core`, `resume`, `game`, `switches`) and `sv_crumbs.log` (history, 16 KiB, then `sv_crumbs.old.log`). States: `armed`, `disarmed`, `stale`, `ladder` (each step and its result), `limit`, `failed`, `relaunch`, `relaunched`, `boot` (what the previous run left), `resumed`, `resume-retry`, `resume-failed`, `resume-expired`. The writes run on helper threads with a 3 s bound; the same text also goes to the debug output first.

After the reboot: the ladder sets `resume=1` in `sv_state.txt` before step 1 (config `resume=1`, the default). The next supervisor start that finds it (a) with the game already running (step 1, a title reboot, or a manual start) clears it and logs `resumed`; (b) with the game stopped, waits until 30 s after power-on and launches the game with the saved switches (3 tries, 10 s apart), then clears the flag. A flag older than 15 min (wall clock) is ignored. For the HOME-menu reboots (steps 2 to 4) the supervisor itself has to start at boot, so **autostart must be on** (`devupdate.py supervisor autostart on`; needs the base ExHeader dump and the two Luma options). Without autostart the console reboots to HOME and stays there, with the flag set for the next time the game starts the supervisor.

### HOME, sleep and the power menu (2026-12-04, review of d461ec75)

Owner rule: HOME, sleep and the power menu are normal and must never cause a reset or reboot. While HOME is open or the console sleeps the game's frame counter stops (the game is suspended; the heartbeat client thread, if it still runs, keeps sending the same frame). Four layers keep the watchdog quiet:

1. **Client (`client.c`)**: the heartbeat thread ORs `CTRDK_SV_HB_PAUSED` while suspended. The first `ctrdk_supervisor_heartbeat()` call registers the client's own libctru APT hook (libctru keeps a list of hooks, so the game's `aptHook` calls are not affected). The flag is set from `APTHOOK_ONSUSPEND` to `APTHOOK_ONRESTORE` and from `APTHOOK_ONSLEEP` to `APTHOOK_ONWAKEUP`, each pair cleared only by its own end (a wake into a still-open HOME menu stays paused). Hooks run inside `aptMainLoop()`, so a game that never calls it needs the explicit call below.
2. **Game API (`ctrdk/supervisor.h`)**: `void ctrdk_supervisor_set_suspended(bool suspended)`. The game calls `ctrdk_supervisor_set_suspended(true)` when it gets a suspend or sleep notice (its APT hook for `APTHOOK_ONSUSPEND` and `APTHOOK_ONSLEEP`) and `ctrdk_supervisor_set_suspended(false)` on `APTHOOK_ONRESTORE` and `APTHOOK_ONWAKEUP`. It is a third independent source; the heartbeat is paused while any source is set. Optional when layer 1 works; harmless to call.
3. **Policy (`policy.c`)**: a heartbeat with `PAUSED` or `RECOVERY` holds `change_ms` at the heartbeat time, and the first heartbeat after a pause restarts it, so after a wake the game gets a full `watch` time to move its frame. A beat count that moves with an unchanged frame while `PAUSED` is set is never a hang.
4. **Watchdog thread (`wd.c`)**: `sv_wd_gap()` runs every tick. The module has `RunnableOnSleep: false` and is frozen in sleep; when two ticks are more than 3 s apart the frame timer restarts and that tick does nothing. This works even if the game never reports suspend.

Host tests (`devupdate.py selftest`, supervisor policy): HOME paused for 10 minutes, sleep tick gap, wake with the old frame, a frame that stays frozen after the wake still gets caught one full limit later.

Other fixes from the same review: a stopped game never reboots the console (see the table); helper-thread event handles are closed by exactly one side (atomic `closer` exchange); each concurrent helper thread has its own exception-stack slot (`SV_GUARD_JOB0 + n`); the process-list buffer of `sv_game_state` is on the caller's stack (it was a shared static); helper stacks are 0x3000; the real `svcCreateThread` result for core 3 is probed with a tiny raw thread and logged in the `armed` breadcrumb (`core ... asked: rc`). The rsf `AffinityMask` stays 2; whether the kernel needs bit 3 for a thread on core 3 is not verified (Rosalina uses 3 and runs on core 1; libctru `thread.h` says BASE processes may use core 3 regardless). The `rc` in `sv_state.txt` tells on the first hardware run.

### What can and cannot be recovered

- **Recovered (if the module's threads run):** the game hung in a GPU wait, a load, a deadlock; soc or the server thread hung; the network dead; the game's process gone with the game not back. In all of these the heartbeat service and the watchdog thread keep running, because they use only kernel calls and the SD.
- **Not recovered by any user-mode module:** a hang of the whole kernel or of all cores (nothing runs, including this thread); a hung `pm` or `ns` or `ptm` or `apt` **and** a kernel call that does nothing (all four ladder steps fail: `failed` is written, the watchdog disarms); a hung `fs` or SD card (the limit and breadcrumb writes time out, the ladder goes on after 5 s, but the SD cannot be read back at the next boot); a power-off or a Luma panic (the screen is the exception handler; no module runs after it). The supervisor module itself can die in a kernel panic of a neighbour (dump 26 and 27): then nothing watches. A hardware watchdog does not exist on the 3DS that user mode can arm.
- A supervisor that is not running recovers nothing. The 4 `--no-supervisor` sessions listed above are exactly this case.
- Not verified on hardware (nothing was run on the console): that core 3 is granted, which of the four steps reboots this console (`svcKernelSetState(7)` is documented only by the task, not checked against Luma's kernel), and the boot resume path.

## 7. Core 3 watchdog console test (2026-12-06)

Goal: the fewest console tests that prove, on a real New 3DS, that the supervisor's watchdog thread runs on core 3, that it detects a stalled game and starts its ladder, and that the console ends in a usable state. Manifest: `tools/port3ds/console_session/core3wd.json` (steps W1 and W2). Nothing here was run on the console yet.

### What the test uses

- Opt-in: the game needs the switch `supervisor` and Debug mode (the dev CIA has both), and no kill file (`sdmc:/3ds/ttyd/nosupervisor`, `sdmc:/3ds/ctrdk/nosupervisor`). The manifest sets `supervisor` itself.
- The watchdog is armed by the PC: the loop entry key `watch` sends `watch N` to the module after the launch (`watch 20` here). The thread is created on that call (`sv_wdg_arm`), when a game is known.
- New game switch `svhbstop=N` (Debug mode only, `port3ds/plat/boot.c`): N seconds after the first frame the game stops calling `ctrdk_supervisor_heartbeat`. The game keeps running, so its own watchdogs (`wdog`, `slowdog`) stay quiet. The last heartbeat goes out with flags 0 and logs `svhbstop: heartbeat stopped at frame F after N s`. The library's client thread keeps sending the same frame value, so the module sees a frame that does not move (a stale game that runs).
- New loop key `keep_watch` (`devupdate.py loop`): the loop does not send `watch 0` after the entry. New session step key `expect_files` (`{file: [regex]}`): regexes checked on a collected file. `collect` entries that start with `@` now work: `@ctrdk/x` is read from the supervisor (`@sv/x`) or from the game's server (`@ctrdk/x`, also FTP).
- Crumbs: `sdmc:/3ds/ctrdk/sv_state.txt` (`core=`, `state=`, `switches=`) and `sv_crumbs.log`. The first crumb is `armed: watch 20s game <tid> core 3 (core 3 asked: rc 00000000)`: `core 3` is what `svcGetProcessorID` returned inside the thread, `rc` is the kernel's answer for a probe thread on core 3.
- The module did not change (`wd.c` already logs the core). No module rebuild and no reinstall. Only the game CIA changed (switch `svhbstop`).

### Owner steps (short)

0. Power-cycle if the console was NS-rebooted earlier (memory `ns-reboot-restart-hang`). Start TTYD from HOME. Run `devupdate.py restart "supervisor"` once, then `devupdate.py supervisor ping`: it must answer (the module starts at game frame 180, up to 10 s later). Check that `sdmc:/3ds/ctrdk/sv_reboots.txt` has fewer than 3 entries from the last 30 min (delete it for a clean run).
1. W1: `session.py run --manifest tools/port3ds/console_session/core3wd.json --ip 192.168.8.221 --only W1 --owner-go`. It pushes the dev CIA, starts the game with `supervisor`, arms `watch 20`, waits for `supervisor: frame 600: running` and collects both files. PASS means: `core=3` in `sv_state.txt` and the `armed ... core 3 (core 3 asked: rc 00000000)` crumb.
2. W2 only after W1 PASS. Same command with `--only W2`. It launches the game again with `supervisor svhbstop=20`, arms `watch 20` and keeps it armed. The step ends when the game logs the heartbeat stop. About 20 s later (`watch`) the watchdog fires. Do not touch the console and do not send any command to it (no `restart`, no `push`, no `supervisor terminate`).
3. Ladder step 0 is `NS_RebootToTitle`: the console reboots into the game without switches (about 40 to 60 s). Wait 90 s. Then only read: `devupdate.py files get @ctrdk/sv_crumbs.log` and `devupdate.py files get @ctrdk/sv_state.txt`. After this reboot NEVER send `restart` to that game.
4. End: press HOME and close the game (a clean exit), or hold the power button if the console is on a black screen. The supervisor is not running after step 3 (the game was started without the switch), so nothing watches the console any more; that is expected.

### Expected crumbs (W2, in order)

```
armed: watch 20s game <tid> core 3 (core 3 asked: rc 00000000) ...
stale: frame F flags 0 unchanged 2xxxx ms, game running (not ended), relaunches 0 of 2, beats N
ladder: step 0 ns (counter written, resume=1)
ladder: step 0 ns returned rc=00000000
```

`sv_state.txt` then shows `state=ladder`, `resume=1`. The `resume` flag is harmless: it expires after 15 min (wall clock), or the next supervisor start with the game running clears it (`resumed`).

### What each outcome means

| Outcome | Meaning | Next |
|---|---|---|
| W1: `core=3`, `rc 00000000` | Core 3 works for the watchdog thread. Proof (1) done. | W2 |
| W1: `core=` not 3 and `rc` not 0 (the crumb gives the kernel's result) | The kernel refused core 3 for this process; the thread runs on the system core. The watchdog still works, but not on core 3. | Fix `wd.c` / `supervisor.rsf` (AffinityMask 2, try 3 in the rsf) and reinstall the module |
| W1: `core=3` but `rc` not 0 | Probe failed, real thread worked (`-3` means the opposite). Read the crumb text. | Report |
| W1: no `sv_state.txt` or no `armed` line | The thread did not start: no game id, or the heartbeat service is not registered (`supervisor.log`: `watchdog not started`). | `devupdate.py supervisor log --sv` |
| W1: step FAIL, `supervisor: frame 600` missing | The game did not run 600 frames with the switch `supervisor`: look at `latest.log` | Report |
| W2: no `stale` crumb after 60 s, console unchanged | The watchdog did not see a stale heartbeat: `watch` not armed (the loop log shows `watch 20: ...`), or the frame flags paused/loading. | Read `devupdate.py supervisor status` (`wd` line) |
| W2: `stale`, then `ladder step 0 ns returned rc=` not 0 | NS refused (or no answer in 5 s). The ladder goes on to step 1 (APT reset), then step 2 (PTM reboot), then step 3 (`svcKernelSetState(7)`, untested). Each reboots the console to HOME or restarts it. Read the crumbs afterwards. | Note which step rebooted; this is the finding |
| W2: `ladder step 0 ns: no reboot 20 s after it` | NS returned success but nothing happened; step 1 follows | Same |
| W2: `failed: every reboot step failed` | No reboot step works on this console; the watchdog disarmed and the game is left as it is. A real finding. | Close the game with HOME |
| W2: console dead (black, no ping) 3 min after `stale` | A ladder step hung the console | Power cycle; read crumbs, they name the last step; report |
| W2: `limit` crumb | `sv_reboots.txt` has 3 entries in 30 min: no reboot by design | Delete the file and run again |

Which step reboots: step 0 (NS) reboots straight into the game (title reboot). Steps 1 and 2 (APT hardware reset, PTM reboot) do a full console reboot to HOME; step 3 is the kernel state call. No step sends `restart`; the session itself sends nothing after W2.

Proof summary: (1) `core=3` and `rc 00000000` (W1, and again in the `armed` crumb of W2); (2) `stale` and `ladder step 0 ...` crumbs after the stall; (3) the console boots into the game (step 0) or to HOME (steps 1 to 3) and answers on 5050 (`devupdate.py ping`).
