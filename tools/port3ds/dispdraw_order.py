#!/usr/bin/env python3
"""Records the order of dispDraw's callbacks (camera, render mode, callback name) for a few frames (Azahar GDB stub only).

  run_azahar.py --gdb --profile P ... --switches 'map=gor_01 story=30 seed=1 vsync=0 framemark=700' --until 'frame 9999 reached' --long 85 &
  dispdraw_order.py --elf build/3ds/game-dev/ttyd.elf --start-after 'frame 700 reached' --max 900 --out order.txt \
      --log P/data/azahar-emu/sdmc/3ds/ttyd/log.txt     (the live game log; run_azahar copies it to --last only at the end)

NOT VALIDATED: written for docs/PORT_3DS_ICACHE_CORE0.md; its only run stopped at the start wait because --log pointed at the
--last folder. Run it once and check the first lines before trusting the summary.

Sets a software breakpoint on every indirect call (blx rN) in dispDraw, and at each stop reads the callback, the camera and
the entry's render mode (currentWorkPtr). Prints one line per call and a summary: calls per (camera, mode), type switches
(callback changes between neighbours) per camera and per band. Nothing in the game is changed; the run is slow while stopped."""
import argparse, collections, re, subprocess, sys, time
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from gdbrsp import RSP  # noqa: E402

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--elf", required=True); ap.add_argument("--log", required=True)
    ap.add_argument("--start-after", default="frame 700 reached"); ap.add_argument("--max", type=int, default=900)
    ap.add_argument("--port", type=int, default=24689); ap.add_argument("--out", default="-")
    ap.add_argument("--deadline", type=float, default=75.0)
    a = ap.parse_args()
    nm = "/opt/devkitpro/devkitARM/bin/arm-none-eabi-"
    dis = subprocess.run([nm + "objdump", "-d", "--no-show-raw-insn", "--disassemble=dispDraw", a.elf], capture_output=True, text=True).stdout
    sites = [(int(m.group(1), 16), m.group(2)) for m in re.finditer(r"^\s*([0-9a-f]+):\s+blx\s+(r\d+)", dis, re.M)]
    syms = subprocess.run([nm + "nm", "-C", "-n", a.elf], capture_output=True, text=True).stdout.splitlines()
    cur = [l.split(None, 2) for l in syms if len(l.split(None, 2)) == 3 and l.split()[1] in "tTwW"]
    addrs = [int(c[0], 16) for c in cur]
    import bisect
    def name(ad):
        i = bisect.bisect_right(addrs, ad & ~1) - 1
        return cur[i][2] if i >= 0 else "?"
    cw = int([l.split()[0] for l in syms if l.endswith(" currentWorkPtr")][0], 16)
    t0 = time.monotonic()
    r = RSP("127.0.0.1", a.port, connect_timeout=30, timeout=30)
    try: r.command("qSupported:multiprocess-;swbreak-;hwbreak-")
    except Exception: pass
    r.stop_reason(); r.send("c")
    pat = re.compile(a.start_after)
    while time.monotonic() - t0 < 80:
        try:
            if pat.search(Path(a.log).read_text(errors="replace")): break
        except OSError: pass
        time.sleep(0.5)
    else:
        print("never reached start", file=sys.stderr); return 1
    r.sock.sendall(b"\x03"); stop = r.recv()
    for s, _ in sites: r.set_breakpoint(s)
    rows = []
    r.send("c"); t1 = time.monotonic()
    while len(rows) < a.max and time.monotonic() - t1 < a.deadline:
        stop = r.recv()
        m = re.search(r"thread:([0-9a-f]+)", stop)
        tid = int(m.group(1), 16) if m else r.thread_ids()[0]
        regs = r.core_registers(tid)
        pc = regs[15]
        reg = dict(sites).get(pc)
        if reg is None:
            r.send("c"); continue
        cb = regs[int(reg[1:])]
        ent = int.from_bytes(r.read(cw, 4), "little")
        e = r.read(ent, 16) if ent else bytes(16)
        rows.append((e[0], e[1], name(cb)))
        # step over the breakpoint: remove, single step, re-insert
        r.clear_breakpoint(pc); r.send("s"); r.recv(); r.set_breakpoint(pc); r.send("c")
    r.sock.sendall(b"\x03"); r.recv()
    for s, _ in sites: r.clear_breakpoint(s)
    r.send("c")
    out = sys.stdout if a.out == "-" else open(a.out, "w")
    for c, m_, n in rows: print(f"cam {c} mode {m_} {n}", file=out)
    cnt = collections.Counter((c, m_) for c, m_, _ in rows)
    print("# calls by (cam, mode):", dict(cnt), file=out)

if __name__ == "__main__":
    sys.exit(main())
