# gxsplit "decode thread is stuck" crash (console build #1278, gor_01, game frame 5)

## Symptom

```
[CRASH] v1 fatal: gxsplit: the decode thread is stuck at 10650 (waiting for 10654, written 10654)
[CRASH] gpu: render phase 1 rec 5 busy 1 done 3 game frame 4 last gpu call frame_end
```

Evidence: `build/console-session/20261204-161546/steps/R1/attempt1/latest.log`.

## Finding: not a lost wakeup

"written 10654" is `s_wr`, the game thread's own write index. The ring holds one 4-word event (10650 to 10654),
the frame-end `EV_COPYDISP`. The decode thread published `s_rd_pub` = 10650: it had started that event and did not
finish it. The producer published it (`ring_commit` calls `publish()` after every commit, gx_split.c).

The log before the crash shows what the decode thread did with that event:

- `gpu: fence wait for seq 1..4: done seq N-1, busy 1` and `GPU hang (fence wait): reset #1..#3`;
- every reset takes about 2.2 to 2.5 s (2 s fence timeout, a hang dump of 270 ms, `GSPGPU_ResetGpuCore`);
- `the GPU hung again after 3 resets within 10 s: no more resets, the watchdog takes over`.

`EV_COPYDISP` runs `gx_copy_disp_w` on the decode thread: it ends the record (`plat_gpu_frame_end`) and then waits
for the record it refills next (`gpu_fence_wait`, port3ds/plat/gpu.c, "the record refilled next is finished on the GPU").
With a hung GPU that wait does not end for seconds, and the decode thread publishes no read index meanwhile.
The game thread's `wait_pos` (gx_split.c) counted 60 timeouts of 50 ms without progress and 3 s of owned time and
called `plat_fatal`. This is shorter than the GPU hang recovery (2 s timeout + dump + reset per hang, 3 resets), so
the gxsplit detector fired inside a wait that has its own bounds and recovery (and ended with the watchdog).
Root cause of the crash: the console GPU is hung (the game frames 0 to 4 each lost 2+ s). The detector reported it
as a decode-thread stall.

## Every wait checked

| Wait | Sleeps how | Wake | Lost wakeup possible? |
|---|---|---|---|
| Decode thread, ring empty (`dec_main`) | `plat_event_wait_timeout(s_ev_work, 200 ms)` after `s_sleeping=1` (SEQ_CST) and a SEQ_CST re-check of `s_wr_pub` | `publish()`: SEQ_CST store of `s_wr_pub`, then SEQ_CST load of `s_sleeping` (Dekker pair), signal only if it sleeps | No. If the signal were missed, the loop re-reads `s_wr_pub` after 200 ms. |
| Game thread, `wait_pos` | spin, then `plat_event_wait_timeout(s_ev_done, 50 ms)` in a loop that re-reads `s_rd_pub` | decode thread: `s_rd_pub` release store, then `s_want_on` exchange and signal | No. The loop tests `s_rd_pub` on every pass; `s_want_on` is set again after each timeout. A missed signal costs at most 50 ms. |
| Producer ring full (`ring_reserve`) | `wait_pos` | same | Same as above. |

Memory ordering: `s_wr_pub` and `s_rd_pub` are SEQ_CST or release/acquire (barriers on ARMv6/ARM11 MPCore); the entry
words are written before `s_wr_pub` and read after an acquire fence. The ring is ordinary cached memory (inner
shareable on MPCore, coherent through the SCU). No change was needed.

## Fix

- `plat_gpu_fence_waiting()` (port3ds/plat/gpu.c, include/plat/gpu.h): a counter of threads inside `gpu_fence_wait`
  (one relaxed add on entry and exit; the wait already costs a `LightEvent_WaitTimeout` when it blocks).
- `wait_pos`: a 50 ms timeout during which the GPU fence wait is active does not count toward the 3 s limit; the
  fatal message says how many ms were spent there. Hard cap: 30 s in the fence wait (the GPU hang handling and the
  watchdog end it long before).

Hot path: unchanged. `wait_pos` still has its spin, then one sleep per wait; the new code runs only after a 50 ms
timeout. `gpu_fence_wait` gains two relaxed atomic adds per call (a call per frame).

Every wait stays bounded: the GPU fence wait loop is bounded by the GPU hang recovery (3 resets, then the
watchdog, or 10 s with the render thread not in the GPU phase) and the new 30 s cap bounds the game thread's wait.
