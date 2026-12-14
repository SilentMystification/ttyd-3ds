#!/usr/bin/env python3
"""Stack frame sizes of the functions in an ARM ELF, from the disassembly (no compiler flag needed).

    stack_frames.py --elf build/3ds/game-dev/ttyd.elf [--min 2048] [--match REGEX] [--objdump PATH]

For each function the frame is the sum of what its prologue takes: the registers of every `push` / `vpush` and
every `sub sp, sp, #N` (or `sub sp, sp, rX` with rX loaded from a literal or a `mov`) in its first 24 instructions.
A frame made later in the function (alloca, a variable-length array) is not seen. Functions with a frame of --min
bytes or more are printed, largest first. Use it to find large stack arrays before they meet a small thread stack
(docs/archive/PORT_3DS_SANITY.md, "Thread stacks").

Exit status 0 always (a report, not a gate).
"""
import argparse
import os
import re
import subprocess
import sys

FUNC = re.compile(r"^([0-9a-f]+) <([^>]+)>:$")
INSN = re.compile(r"^\s*([0-9a-f]+):\s+([0-9a-f]{8})\s+(\S+)\s*(.*)$")


def find_objdump(arg):
    if arg:
        return arg
    for p in (os.environ.get("DEVKITARM", "") + "/bin/arm-none-eabi-objdump", "/opt/devkitpro/devkitARM/bin/arm-none-eabi-objdump",
              "arm-none-eabi-objdump"):
        if p and (os.path.isabs(p) and os.path.exists(p)):
            return p
    return "arm-none-eabi-objdump"


def reg_count(ops):
    """Registers in a push / vpush operand list like {r4, r5, lr} or {d8-d15}."""
    m = re.search(r"\{([^}]*)\}", ops)
    if not m:
        return 0, 4
    n, size = 0, 4
    for part in m.group(1).split(","):
        part = part.strip()
        if not part:
            continue
        if part[0] == "d":
            size = 8
        r = re.match(r"([a-z]+)(\d+)-([a-z]+)(\d+)", part)
        n += int(r.group(4)) - int(r.group(2)) + 1 if r else 1
    return n, size


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--elf", required=True)
    ap.add_argument("--min", type=int, default=2048, help="smallest frame printed, bytes")
    ap.add_argument("--match", default=None, help="only functions whose name matches this regular expression")
    ap.add_argument("--objdump", default=None)
    args = ap.parse_args()
    p = subprocess.Popen([find_objdump(args.objdump), "-d", "--no-show-raw-insn", args.elf], stdout=subprocess.PIPE, text=True,
                         errors="replace")
    funcs = []  # (name, [(addr, mnemonic, operands)])
    cur = None
    words = {}
    line_re = re.compile(r"^\s*([0-9a-f]+):\s+(\S+)\s*(.*)$")
    for line in p.stdout:
        line = line.rstrip("\n")
        m = FUNC.match(line)
        if m:
            cur = (m.group(2), [])
            funcs.append(cur)
            continue
        m = line_re.match(line)
        if not m or cur is None:
            continue
        addr, mn, ops = int(m.group(1), 16), m.group(2), m.group(3)
        if mn == ".word":
            try:
                words[addr] = int(ops.split()[0], 16)
            except ValueError:
                pass
            continue
        if len(cur[1]) < 24:
            cur[1].append((addr, mn, ops))
    p.wait()
    want = re.compile(args.match) if args.match else None
    out = []
    for name, insns in funcs:
        if want and not want.search(name):
            continue
        frame = 0
        regs = {}
        for addr, mn, ops in insns:
            base = mn.split(".")[0]
            if base in ("push", "vpush"):
                n, size = reg_count(ops)
                frame += n * size
            elif base == "stmfd" or (base == "stmdb" and ops.startswith("sp!")):
                n, size = reg_count(ops)
                frame += n * 4
            elif base == "str" and re.search(r"\[sp, #-(\d+)\]!", ops):
                frame += int(re.search(r"\[sp, #-(\d+)\]!", ops).group(1))
            elif base == "ldr":
                m = re.match(r"(\w+), \[pc.*?(?:@|;) (?:0x)?([0-9a-f]+)", ops)
                if m and int(m.group(2), 16) in words:
                    regs[m.group(1)] = words[int(m.group(2), 16)]
            elif base in ("mov", "movw"):
                m = re.match(r"(\w+), #(\d+)", ops)
                if m:
                    regs[m.group(1)] = int(m.group(2))
            elif base == "sub":
                m = re.match(r"sp, sp, #(\d+)", ops)
                if m:
                    frame += int(m.group(1))
                else:
                    m = re.match(r"sp, sp, (\w+)$", ops)
                    if m and m.group(1) in regs:
                        frame += regs[m.group(1)]
            elif base in ("bl", "blx", "bx", "b", "pop"):
                break
        if frame >= args.min:
            out.append((frame, name))
    out.sort(reverse=True)
    for frame, name in out:
        print(f"{frame:8d}  {name}")
    print(f"{len(out)} functions with a frame of {args.min} bytes or more ({len(funcs)} functions read)", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
