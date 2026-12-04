#!/usr/bin/env python3
"""Maps the cb@xxxxxx rows of a [GAMEPROF] log (switch gameprof=N, port3ds/game/gameprof.c) to function names.

  gameprof_names.py --log game_log.txt --elf build/3ds/game-dev/ttyd.elf [--nm]

The addresses are the dispDraw callback functions' addresses (bit 0 cleared). Default: arm-none-eabi-addr2line -f -C
on the ELF of the build that ran; --nm uses arm-none-eabi-nm instead (symbol at or below the address). The log lines
are printed again with the name after the address. --selftest checks the parser."""
import argparse
import re
import shutil
import subprocess
import sys

CB = re.compile(r"cb@([0-9a-f]{8})")


def tool(name):
    for cand in (f"arm-none-eabi-{name}", f"/opt/devkitpro/devkitARM/bin/arm-none-eabi-{name}", name):
        p = shutil.which(cand)
        if p:
            return p
    return None


def resolve_a2l(elf, addrs):
    a2l = tool("addr2line")
    out = {a: "?" for a in addrs}
    if not a2l or not addrs:
        return out
    res = subprocess.run([a2l, "-e", elf, "-f", "-C"] + [f"{a:x}" for a in addrs], capture_output=True, text=True)
    lines = res.stdout.splitlines()
    for i, a in enumerate(addrs):
        if 2 * i + 1 < len(lines):
            fn, loc = lines[2 * i], lines[2 * i + 1]
            loc = re.sub(r"^.*?/(src|port3ds|include)/", r"\1/", loc)
            out[a] = fn + (" " + loc if "?" not in loc else "")
    return out


def resolve_nm(elf, addrs):
    nm = tool("nm")
    out = {a: "?" for a in addrs}
    if not nm:
        return out
    res = subprocess.run([nm, "-C", "-n", elf], capture_output=True, text=True)
    syms = []
    for ln in res.stdout.splitlines():
        m = re.match(r"([0-9a-f]+) [tTwW] (.+)", ln)
        if m:
            syms.append((int(m.group(1), 16) & ~1, m.group(2)))
    for a in addrs:
        best = None
        for s, n in syms:
            if s <= a:
                best = n
            else:
                break
        out[a] = best or "?"
    return out


def annotate(lines, names):
    return [CB.sub(lambda m: f"{m.group(0)} {names.get(int(m.group(1), 16), '?')}", ln) for ln in lines]


def selftest():
    ln = "[GAMEPROF]  cb@00123456 us 10"
    assert CB.search(ln).group(1) == "00123456"
    out = annotate([ln], {0x123456: "npcDisp"})[0]
    assert "cb@00123456 npcDisp" in out
    print("selftest ok")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--log")
    ap.add_argument("--elf")
    ap.add_argument("--nm", action="store_true")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        selftest()
        return
    if not a.log or not a.elf:
        ap.error("--log and --elf")
    lines = [ln.rstrip("\n") for ln in open(a.log, errors="replace") if "[GAMEPROF]" in ln]
    addrs = sorted({int(m, 16) for ln in lines for m in CB.findall(ln)})
    names = (resolve_nm if a.nm else resolve_a2l)(a.elf, addrs)
    print("\n".join(annotate(lines, names)))


if __name__ == "__main__":
    sys.exit(main())
