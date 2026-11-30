# Path instruction counts of the hot GX setters (gxfifo), per LTO clone: record path (word 1), apply path
# (word 0 base/new; 1 in 56f59f76), fast path (-1 new; 0 in 56f59f76). Each count runs to the first branch that does
# not depend on the word or the translator test; "t" = a taken branch.
import subprocess, re, sys
import os
D = os.path.dirname(os.path.abspath(__file__))
hot = open(os.path.join(D, 'hot_setters.txt')).read().split()
WALK = os.path.join(D, 'walk.py')
def syms(dis):
    return [l.split('<')[1].split('>')[0] for l in open(dis) if re.match(r'^[0-9a-f]+ <GX', l)]
def run(dis, W, names):
    out = subprocess.run(['python3', WALK, dis, str(W)] + names, capture_output=True, text=True).stdout.split('\n')
    r = {}
    for l in out:
        p = l.split()
        if len(p) >= 4: r[p[0]] = (int(p[1]), int(p[2]), p[3])
    return r
# usage: table.py dis-base.txt dis-first-gxfifo.txt dis-new.txt (objdump -d --no-show-raw-insn of release-LTO ELFs)
cfg = {'base': (sys.argv[1], 1, 0, None), 'f1': (sys.argv[2], 1, 1, 0), 'new': (sys.argv[3], 1, 0, -1)}
res = {}
for k, (dis, wrec, wapply, wfast) in cfg.items():
    s = syms(dis); names = [x for x in s if x.split('.')[0] in hot]
    res[k] = (names, run(dis, wrec, names), run(dis, wapply, names), run(dis, wfast, names) if wfast is not None else {})
def fmt(k, h, which):
    names, rec, app, fast = res[k]
    d = [rec, app, fast][which]
    fs = sorted(n for n in names if n.split('.')[0] == h)
    vals = [f"{d[n][0]}" + ("t" * d[n][1]) for n in fs if n in d]
    return f"{len(fs)}: " + ",".join(vals) if vals else '-'
print("| setter | clones+record path base | new | apply path (C1 gxfifo=0) base | f1 | new | fast path (gxfifo=1) f1 | new |")
print("|---|---|---|---|---|---|---|---|")
for h in hot:
    print(f"| {h} | {fmt('base',h,0)} | {fmt('new',h,0)} | {fmt('base',h,1)} | {fmt('f1',h,1)} | {fmt('new',h,1)} | {fmt('f1',h,2)} | {fmt('new',h,2)} |")
