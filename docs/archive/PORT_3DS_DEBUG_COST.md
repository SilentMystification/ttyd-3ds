# Debug pipeline cost (Debug mode, measured runs)

All console numbers (core 0 work, GPU ms per frame) are taken in Debug mode with the debug pipeline on. This note
lists what that pipeline does, what it should cost, what was changed, and the console A/B that decides whether the
cost is real. Azahar does not model syscall, IPC or network cost, so every figure here is an estimate until the A/B
runs.

## Inventory

Cost units: an SVC such as `svcGetSystemTick` is about 0.3 to 0.5 us on the N3DS ARM11. A `vsnprintf` of a 150 byte
stats line is about 15 to 40 us. A soc or fs IPC call is 20 to 100 us for the caller, more when the sysmodule is busy.

| Thread / hook | Core, priority | Wakes | Work per wake | Syscalls per wake |
| --- | --- | --- | --- | --- |
| Log writer (`plat/log.c`) | core 1, 0x3F (lowest) | on the first line of a burst, else every 250 ms | copy queued lines, `write` to latest.log, ring copy, `send` to the live client, console copy; fsync once a second; `accept` (now twice a second) | `write` (fs IPC), `send` and `accept` (soc IPC), fsync (fs IPC), svcGetSystemTick x2 |
| devupdate server (`libs/ctr-devkit/devupdate`, port 5050) | core 1 (sysmodule core) | `poll` with a 500 ms timeout, 2 per second idle | `du_queue_tick`, accept on a connection | `poll` (soc IPC) 2/s |
| ctrdk supervisor heartbeat client (`supervisor/client.c`) | app core, 0x3F, lowest | 1 per second | one IPC to `ctrdk:sv` | `svcSendSyncRequest`, `svcSleepThread` |
| ctrdk supervisor service `ctrdk:sv` (`hb.c`) | supervisor process, not the game | on each heartbeat | copy two words | none in the game |
| crash watchdog (`crash.c`) | low priority | 1 per second (10 per second after a crash) | compare two counters | `svcSleepThread`, `svcGetSystemTick` |
| crash guard (`crash.c guard_main`) | low priority | 4 per second | compare a deadline | `svcSleepThread`, uptime read |
| vblank thread (`plat/vblank.c`) | core 1, 0x20 (high) | 60 per second | `plat_gpu_pace_vblank` (Debug): `gspIsPresentPending`, counters; a pace line every 60 vblanks | `svcGetSystemTick`, arbiter signal, `gspIsPresentPending` is shared memory |
| game thread `plat_frame_poll` | core 0, per game frame | per frame | `plat_wd_progress`, heartbeat store, `plat_devupdate_frame` (one flag read) | `svcGetSystemTick` x2 |
| gx stats (`gxthreadstats=60`) | game thread (core 0), render thread (core 2) | per fence (about 1 per frame), per frame at `gx_frame_copydisp` | tick pairs, counters; every 60 frames about 40 lines of formatting | `svcGetSystemTick` x3 to 6 per frame |

Debug mode off: none of these run (checked below).

### Hot path

`plat_debug()` is a compile-time-inlined check of a flag. All the per-draw counters are gated by switches that are
off in the measured runs (`gxperf`, `gxown`, `gametime`, `mapcost`, `gxsplitstat`, `fogcount`, `posecnt`). A grep of
the `plat_ticks()` sites in `game/gx` found the per-draw ones under `gx_perf_on > 0` (switch `gxstats`), `gx_bbox_active`
(a feature, not debug) or a bbox build (once per cache entry). With only `gxthreadstats=60` the per-frame cost on the
game thread is about 6 tick reads (3 us) and plain counter increments. The counters in `gx_tex.c` (`s_stats_every`,
switch `texstats`) are off. So the hot-path cost of the stats is small: well under 0.05 ms per frame.

Formatting: `vsnprintf` runs on the thread that logs (game thread core 0, render thread core 2), not on the
writer. This was done twice per line (into a stack buffer, then `snprintf` into the slot). It is now one pass into
the slot. A `gxthreadstats=60` window has about 30 to 44 lines of 100 to 250 bytes: about 1.0 to 1.5 ms of formatting
on the game thread per window, i.e. 20 us per frame at 60 frames per window. At a 50 ms frame this is 0.04 percent.

### Top costs, ranked (estimates)

1. **PC polling of latest.log (`session.py --no-supervisor`, `devupdate.py log`).** Every `log_poll_s` (3 s in most
   manifests) the PC downloads the whole latest.log through port 5050. The file grows to 70 KB and more in a run:
   one SD read through `plat/sdio.c` (core 1) plus a soc transfer, every 3 s, with the server thread and the log
   writer competing for the SD sysmodule. No game thread waits, but core 1 sysmodule time (fs, soc) is shared with
   the GPU driver and with the OS. Estimated 5 to 30 ms of sysmodule time per poll. The A/B step E tests this.
   **Changed (logtail):** `files get PATH OFFSET [LENGTH]` returns only the bytes from OFFSET and the file size
   (one seek, one read of the range on the read-only root; the old whole-file get is unchanged). `session.py` and
   `livetools.py` keep a local latest.log copy per attempt (`devupdate.py log -o FILE --append`: the local size is
   the offset) and each poll moves only the new lines, by estimate a few KB (the lines of one 3 s poll) instead of the
   whole file (not measured on the console); the first fetches until the boot line is seen are whole, and one last incremental fetch ends the
   step. Only whole lines are kept until their newline arrives; a file smaller than the offset (new run) starts
   again at 0. `devupdate.py loop` polls the same way (`LogTail`). Not changed: `devupdate.py log` without
   `--append` and `supervisor log` still fetch the whole file (one-shot reads), as do `azsv.py`'s status polls
   (`up_log`, a test fake) and the collect steps. The A/B step E still measures the remaining cost (reads of a
   few KB now).
2. **Stats formatting on the game thread**: 1 to 1.5 ms per 60 frame window (above). Negligible per frame, but it is
   a 1 ms hitch in one frame of the window.
3. **Log writer SD writes**: one `write` per drain (about 4 per second before, fewer now), one fsync per second. All
   on core 1. An fsync on the card can take tens of ms but the game threads never wait for it.
4. **Idle polls**: devupdate `poll` 2 per second, `accept` 2 per second (was 4), supervisor heartbeat 1 per second,
   watchdog 1 per second, guard 4 per second. About 10 SVC or IPC per second in total: below 1 ms per second.
5. **Per-frame tick reads and counters of the stats**: about 6 per frame, 3 us per frame.

The live log socket (port 17492) has no reader in the console sessions: the session tools poll latest.log. With no
client `send` is not called at all. A reader (run_hw.py, the livelog tools) makes one `send` per drain.

## What was changed

- `plat/log.c`: lines are formatted straight into the queue slot (one pass).
- `plat/log.c`: the writer sleeps 25 ms after a wake so a burst goes out as one SD `write` and one `send`; `accept`
  runs twice a second, not at each 250 ms wake.
- `plat/log.c`, `plat/gpu.c`: cost counters and the line `dbgcost:` (only with `gxthreadstats` or the switch
  `dbgcost`, and Debug mode). Once per 4 s: log lines and bytes, microseconds the logging threads spent inside the
  log call (and per game frame), log writer wakes and busy us, accepts, sends and bytes, SD writes. It reads two
  ticks per line only when on.
- `tools/port3ds/console_session/session.py`: baseline step options `no_stats` (no `gxthreadstats`, windows end on
  `vsync0:` lines) and `no_livelog`.
- `tools/port3ds/console_session/dbgcost.json`: the A/B (below).

### Log cleanup (second commit)

Lines in a `gxthreadstats=60` window of gor_01 (counted in `build/console-session/vsync0_1202/.../SP0` latest.log;
the window is the lines between two `vsync0:` lines, 3 pace lines at 20 fps are included):

| | before | after |
| --- | --- | --- |
| lines per 60 frame window | 44 | 31 (plus 0.75 `dbgcost` line when counted at 20 fps) |
| boot lines before the first game frame | 80 | 73 |

Changes: the 8 `options: GC x <- 3DS y` boot lines are one line; `gxone` class lines (4) are one; `npcmemo` (5)
are one; the two `statecache` lines are one; `nspr caller` lines are one; `gxdirect` lines 1 and 2, the second
`gxonehop` line and `gpuarena` are printed only when they carry data (the gxone path leaves the gxdirect counters
at zero; `render words` moved into the first `gxonehop` line). Lines that tools parse keep their format
(`gxthread ...`, `gxbatch`, `gxchunk` verify line, `gxone ... mismatches N missed`, `vsync0:`, `pace`, `bench`).
Not changed: the `[MEM] placed` and `[MEM] x used of` boot pairs and the 17 `heap:` boot lines (candidates for a
later merge), `mathcount: site` lines (32 per run).

## Debug mode off

Checked: `plat_devupdate_enabled()` returns 0 in retail mode unless `retailkeep=devupdate`; the supervisor
heartbeat thread starts only from `plat_frame_poll` when `supervisor_wanted()` (which needs devupdate); the log
writer is not created when `s_off` (retail, no `retailkeep=log`); the vblank pace path is under `plat_debug()`;
the watchdog and the guard thread stay (crash handlers). The new cost counters are gated by `plat_debug()`. No
violation found.

## Log sinks (2026-12-02)

Console numbers before this change: the log writer thread (core 1) was busy 1.4-3.2 s of every 4 s doing 6-8 SD writes
(blocked in SD IPC), and the game and render threads spent 15-24 us per game frame formatting log lines. Now:

| Sink | When | Notes |
| --- | --- | --- |
| RAM log buffer, 128 KB ring, byte count since boot | always in Debug mode (heap, not QTM; none in retail mode) | backlog for a live-log client, the file the PC reads over devupdate, the context kept at a crash |
| live log socket (TCP 17492) | `livelog` switch, a client connected | first line `@@ livelog offset N`, then the last 32 KB, then every batch |
| bottom console | as before | |
| `latest.log` on the card | OFF; `logsd=1` or Debug option "Log to SD card" | one write per batch, `fsync` every 3 s; `previous.log` rotation only then |
| crash path | always | `crash.txt` (crash library) and, when `latest.log` is off, `crashlog.txt`: the last 64 KB of the RAM log and the crash lines, written by the crashing thread with plain `open`/`write` (no allocation, no lock). Lines with a float argument still queued are written unformatted at a crash |

`devupdate` serves `@/latest.log` from the RAM buffer while `logsd` is off (`DevUpdateConfig.virtual_read`, plat_log_virtual_read):
the byte offsets are the monotonic count, so `files get @/latest.log OFFSET` and the PC's `--append` keep working; bytes the ring
overwrote come back as one `[log: N bytes lost]` line of the same length. With `logsd=1` the real file is read as before.

Deferred formatting: `plat_vlog` on the game and render threads reserves a slot, copies the format pointer and the raw
arguments (`plat/logfmt.c`; `%s` by value) and returns; the log writer thread renders the text (one `snprintf` per
conversion) and does the I/O. A format that is not a string literal (outside the program image), has `*`, `%n`, `%L`, `%lc`,
`%ls`, or arguments that do not fit in a slot, is formatted at call time as before (one `log: format not deferred` line shows
the first). The `dbgcost` line now ends with the estimate of what call-time formatting would have cost (every 8th line is
also formatted and timed) next to the real figure, and the number of deferred and call-time lines. Host test of the
formatter: `python3 -m unittest -q tools/port3ds/test_logfmt.py`. Not measured on hardware yet.

## The A/B

`tools/port3ds/console_session/dbgcost.json`, gor_01, `vsync=0`, 2 windows, `seed=1`, the default config in every run:

| Step | Switches | Tests |
| --- | --- | --- |
| A | `gxthreadstats=60 livelog` | the usual measured run |
| B | `gxthreadstats=60` | cost of the live log socket |
| C | `livelog` | cost of the stats (fps from `vsync0:` only) |
| D | none | minimum debug: devupdate, heartbeat, log file stay |
| E | as A, PC polls latest.log every 15 s | cost of the PC log polling |

Order A B C D E then E D C B A (drift check). The `vsync0: 60 game frames in N ms` line is printed with
`vsync=0` in Debug mode and does not depend on `gxthreadstats`. Compare the fps of A and D: that is the pipeline
overhead on the measured frame time. A against E isolates the polling. Read `dbgcost:` in A, B, E for the
pipeline's own numbers.

Run: `python3 tools/port3ds/console_session/session.py run --manifest tools/port3ds/console_session/dbgcost.json
--ip 192.168.8.221 --owner-go --no-supervisor`. Grep the fps: `grep -h "vsync0:" build/console-session/<run>/steps/*/attempt1/latest.log`.

Decision: if A and D differ by less than the run to run noise (compare the repeats), the pipeline is free and no
further work is needed. If E is faster than A, change the session tools to fetch only the new bytes
(`files get` with an offset, a change to `libs/ctr-devkit/devupdate/files.c`) or poll less often. If B is faster
than A, the live socket costs something and the livelog switch should be dropped from measured runs.
