#!/usr/bin/env python3
"""Static call-tree sizes for I-cache studies (docs/PORT_3DS_ICACHE_CORE0.md).

  icache_reach.py --dis dis.txt --root marioDisp [--depth 4] [--skip REGEX] [--list]

dis.txt = arm-none-eabi-objdump -d --no-show-raw-insn ELF (non-LTO build; one symbol per function). Direct bl/b/blx calls
only (indirect calls are not followed). Prints, per root, the number of functions and bytes reachable within --depth
(call depth), by directory-less name, and optionally the list sorted by size. The size of a function is its nm -S size when --sizes is given (awk '$3~/^[tTwW]$/{print $4,strtonum("0x"$2)}'), else the
span of its instructions. Upper bound: every callee counted once, even if a path is never taken."""
import argparse, re, sys
FN = re.compile(r"^([0-9a-f]{8}) <([^>]+)>:")
INS = re.compile(r"^\s*([0-9a-f]+):\s+(\w+)\s+(.*)$")
TGT = re.compile(r"^([0-9a-f]{6,8})\s+<([^>+]+)(?:\+0x[0-9a-f]+)?>")

def load(path, sizes=None):
    funcs = {}; order = []; cur = None; last = {}
    for ln in open(path, errors="replace"):
        m = FN.match(ln)
        if m:
            cur = m.group(2); funcs[cur] = {"addr": int(m.group(1), 16), "calls": set(), "end": int(m.group(1), 16)}
            order.append(cur); continue
        if cur is None: continue
        m = INS.match(ln)
        if not m: continue
        a = int(m.group(1), 16); op = m.group(2); funcs[cur]["end"] = a + 4
        if op.startswith(("bl", "b")) and not op.startswith(("bic", "bkpt")):
            t = TGT.match(m.group(3).strip())
            if t and t.group(2) != cur and (op.startswith("bl") or op in ("b",) or re.match(r"b(eq|ne|cs|cc|hi|ls|ge|lt|gt|le|mi|pl|vs|vc)$", op)):
                funcs[cur]["calls"].add(t.group(2))
    for i, n in enumerate(order):
        nxt = funcs[order[i + 1]]["addr"] if i + 1 < len(order) else funcs[n]["end"]
        funcs[n]["size"] = min(nxt - funcs[n]["addr"], funcs[n]["end"] - funcs[n]["addr"] + 64)
    if sizes:
        for ln in open(sizes):
            p = ln.split()
            if len(p) == 2 and p[0] in funcs: funcs[p[0]]["size"] = int(p[1])
    return funcs

def reach(funcs, root, depth, skip):
    seen = {root: 0}; fr = [root]
    for d in range(1, depth + 1):
        nf = []
        for f in fr:
            for c in funcs[f]["calls"]:
                if c in funcs and c not in seen and not (skip and skip.search(c)):
                    seen[c] = d; nf.append(c)
        fr = nf
    return seen

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--dis", required=True); ap.add_argument("--root", action="append", required=True)
    ap.add_argument("--depth", type=int, default=3); ap.add_argument("--skip"); ap.add_argument("--sizes", help="file of 'name size' lines (nm -S, text symbols)"); ap.add_argument("--list", action="store_true")
    a = ap.parse_args(); F = load(a.dis, a.sizes); sk = re.compile(a.skip) if a.skip else None
    for r in a.root:
        if r not in F: print(r, "not found"); continue
        s = reach(F, r, a.depth, sk)
        tot = sum(F[n]["size"] for n in s)
        print(f"{r}: {len(s)} functions, {tot} bytes (depth<={a.depth})")
        if a.list:
            for n in sorted(s, key=lambda n: -F[n]["size"]): print(f"  {F[n]['size']:6d} d{s[n]} {n}")
