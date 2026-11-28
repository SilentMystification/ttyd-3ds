# new build: instructions from a hot setter's entry to its tail call of X_fast (word -1); 'P' marks a push on the way
import re, sys
import os
D = os.path.dirname(os.path.abspath(__file__))
exec(open(os.path.join(D, 'walk.py')).read().split('def walk')[0].replace('W = int(sys.argv[2])', 'W = -1'))
hot = open(os.path.join(D, 'hot_setters.txt')).read().split()
def pre(addr):
    n = 0; word = set(); flags = None; push = False; sp = set()
    while n < 120:
        m, o = code[addr]; n += 1; ops = [x.strip() for x in o.split(',')]
        if m == 'push': push = True
        if m == 'ldr' and re.match(r'\[(r\d+|ip|lr|sl|fp), #12\]$', ', '.join(ops[1:])) and not word: word.add(ops[0])
        elif m == 'cmp':
            flags = ('val', -1 - int(ops[1][1:])) if ops[0] in word and ops[1].startswith('#') else ('?', 0)
        elif m == 'b':
            t = int(ops[0].split()[0], 16)
            tn = [k for k, v in sym.items() if v == t]
            if tn: return n, push, tn[0]
            addr = t; continue
        elif m.startswith('b') and len(m) == 3 and m != 'bic':
            r = cond(m[1:], flags) if flags and flags[0] == 'val' else None
            if r is None: return n, push, '?'
            if r: addr = int(ops[0].split()[0], 16); continue
        elif ops and ops[0] in word and m not in ('str',): word.discard(ops[0])
        addr += 4
    return n, push, 'long'
for h in hot:
    fs = sorted(k for k in sym if k.split('.')[0] == h)
    print(h, ' '.join(f"{a}{'P' if p else ''}" + ('' if '_fast' in t else '!' + t) for a, p, t in (pre(sym[f]) for f in fs)))
