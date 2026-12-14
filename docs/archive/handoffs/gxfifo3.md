# HANDOFF: wip/gxfifo3 (2026-11-28)

Branch from `wip/gxfifo2` (`56f59f76` gxfifo, `b5409654` docs, `da0a7b69` WIP). This was a code-only session: no game data and no emulator, so nothing has been timed.

## What was done

- Built release-LTO ELFs in Docker for base `6850a415`, `56f59f76`, the WIP `da0a7b69` and each layout I tried. The Dockerfile's makerom/bannertool/ccache downloads are refused by this sandbox's proxy, so the image used here was the pinned devkitARM base under the expected tag. `--no-cia` builds do not need those tools. Locally, use the normal `tools/port3ds/build.sh`.
- Cause of the cold-path cost, from the disassembly. `56f59f76`'s `noinline, noclone` removed LTO's `.constprop` clones of the hot setters (87 symbols to 36). It also put a 7-instruction dispatch with 2 taken branches in front of an out-of-line `X_old`, which then ran its own prologue and `w` test. The `gx_rec_call` inlining trap did not fire. Details and the per-setter table are in docs/archive/PORT_3DS_GX_PERF.md, "gxfifo: the cold-path cost".
- Reviewed the WIP `da0a7b69`. It brought the clones back, but its `fifo < 0` test came before the record test, which put an extra `blt` on the record path. It was otherwise correct; I kept its encoding (`fifo` = `w` when `w` != 0, -1 fast, 3 verify, 0 apply).
- **Fix `cd5f1096`** (`port3ds/game/gx/gx_state.c` only):
  - `FIFO_PUB` makes one load. `> 0` runs the old body inline, with its record test on the same word, so the record path is base's code.
  - `< 0` tail-calls `X_fast`.
  - `0` tail-calls the new `X_apply` (`X_body(2)`: only DD_APPLY and the stores, because `w` is 0 there).
  - `__builtin_expect(!gx_on_translator(), 1)` keeps the record path falling through as in base.
- Evidence (release LTO, `tools/port3ds/gxfifo_paths/table.py`). Record-path instructions to the end of the record test, per setter and per clone, base against new: equal within -1..+2, with no extra taken branch. For example GXSetNumChans 16,15,15 against 16,14,14; GXSetVtxDesc 20tt,19tt.. against 19,19..; GXSetTevOrder 18,18,17,18 against 19,18,16,18. `56f59f76`: 23-33 with 2-4 taken branches.
- Remaining cost, by design:
  - `gxfifo=1` fast prefix is 6-15 instructions against 4 in `56f59f76`. GCC sinks the prologue below the test only for the one-byte setters; the others push first.
  - `gxfifo=0` with nothing recorded (C1) tail-calls `X_apply`, about +5-8 instructions against base's inline apply.
  - Two variants were tried and dropped: an always_inline fast body (record path +6 on ChanAmb/ChanMat), and an asm-hidden word address (no shrink-wrap, +1 everywhere).
- GameCube matching build: not run, because `src/` is unchanged.

## Not done, and checks pending (need Azahar and the disc)

1. Identity: `gxfifo=2` to frame 841 on gor_01, pik_00, usu_00, battle and K, with 0 mismatches expected. Then `map_sweep.py --area tik --story 30 --switches "gxfifo=2"`.
2. `determ_ab.py` shots 780-785, `gxfifo=0` against `1`, in C1, C3 and K. Then `gw_diff` gor_01 1600 frames, `gxfifo=0` against `1` (C1, K).
3. `gx_perf_ab` base `6850a415` against `cd5f1096`, in C1 (`gxfifo=0` and `1`) and C3.
   - Expected: C3 equal to base.
   - Expected: C1 `gxfifo=1` about 0.3-0.5 ms above `56f59f76`'s `gxfifo=1`, still below base.
   - Expected: C1 `gxfifo=0` still above base.
   - If C3 is still +0.7 ms, the instruction count is not the cause. The PERF doc lists the next candidates: image size +134 KB, and in-file callers inlining setters (GXSetTevOp.constprop.0 0.8 to 4.3 KB).

## Proposal: `gxfifo=1` as the default

Once checks 1-3 pass, change the default in `gx_opts_init` (`port3ds/game/gx/gx_draw.c`, `plat_switch_int("gxfifo", 0)` to `1`) and update the switch table in the PERF doc. The case for it:
- With gxfifo=1 the C1 and K core-0 gain is the largest of the gxfifo builds.
- C3 runs the record path either way, so it does not depend on the switch.
- With the default on, `gxfifo=0`'s extra cost only applies to `gxdirty=0` or `gxstatededup=1` runs.

## Tools

`tools/port3ds/gxfifo_paths/`: `walk.py` (a path walker over `objdump -d --no-show-raw-insn`), `table.py dis-base dis-56f59f76 dis-new` (the markdown table), `fastpre.py dis-new` (fast-path prefix), `hot_setters.txt`.
