# Walk a GX setter's path in objdump -d output with the setter word (gx_rec_fast.w, or .fifo) = W and the caller
# not on the translator's stack, until the first conditional branch that does not depend on them (inside the
# inlined gx_rec_call, or the fast body's own compare). Counts instructions and taken branches; follows tail calls.
# usage: walk.py dis.txt W name [name...]
import re, sys
hdr = re.compile(r'^([0-9a-f]+) <([^>]+)>:$'); ins = re.compile(r'^\s+([0-9a-f]+):\t(\S+)\s*(.*)$')
code = {}; sym = {}; cur = None
for line in open(sys.argv[1]):
    m = hdr.match(line)
    if m: sym[m.group(2)] = int(m.group(1), 16); continue
    m = ins.match(line)
    if m: code[int(m.group(1), 16)] = (m.group(2), m.group(3).split('@')[0].strip())
W = int(sys.argv[2])
def cond(c, f):
    t, v = f  # ('val', x) signed compare result of x - imm, or ('tr',) not on translator: C=1
    if t == 'tr': return {'cc': False, 'cs': True, 'bcc': False}.get(c)
    x = v
    return {'eq': x == 0, 'ne': x != 0, 'lt': x < 0, 'ge': x >= 0, 'gt': x > 0, 'le': x <= 0,
            'hi': x > 0, 'ls': x <= 0, 'cc': x < 0, 'cs': x >= 0}.get(c)  # unsigned: W and imm small, >= 0
def walk(addr, depth=0):
    imm1 = False; n = taken = 0; word = set(); trreg = set(); flags = None; seq = []
    sp_regs = set()
    while n < 200:
        if addr not in code: return n, taken, seq, 'lost'
        m, o = code[addr]; n += 1; seq.append(m)
        ops = [x.strip() for x in o.split(',')]
        if m == 'ldr' and re.match(r'\[(r\d+|ip|lr|sl|fp)(, #(0|12))?\]$', ', '.join(ops[1:])) and not word and not 'pc' in o:
            word.add(ops[0])
        elif m == 'mov' and ops[1] == 'sp': sp_regs.add(ops[0])
        elif m == 'sub' and ops[1] in sp_regs: sp_regs.add(ops[0])
        elif m == 'cmp':
            if ops[0] in word and ops[1].startswith('#'): flags = ('val', W - int(ops[1][1:])); imm1 = ops[1] == '#1'
            elif ops[0] in sp_regs: flags = ('tr', None)
            else: flags = ('?',)
        elif m in ('b',):
            t = int(ops[0].split()[0], 16); taken += 1
            if t in sym.values() and depth < 2:
                n2, t2, s2, why = walk(t, depth + 1); return n + n2, taken + t2, seq + s2, why
            addr = t; continue
        elif m.startswith('b') and len(m) == 3 and m not in ('bic', 'blx'):
            c = m[1:]
            r = cond(c, flags) if flags and flags[0] != '?' else None
            if r is None: return n, taken, seq, 'stop'
            if flags[0] == 'val' and imm1 and W == 1 and not r: return n, taken, seq, 'rec'
            if r: taken += 1; addr = int(ops[0].split()[0], 16); continue
        elif m in ('bl', 'blx', 'bx', 'pop'): return n, taken, seq, m
        elif ops and ops[0] in word and m not in ('str', 'strb', 'strh', 'push', 'tst', 'cmn'): word.discard(ops[0])
        addr += 4
    return n, taken, seq, 'long'
for name in sys.argv[3:]:
    if name not in sym: print(name, '-'); continue
    n, t, seq, why = walk(sym[name])
    print(f"{name} {n} {t} {why} {' '.join(seq)}")
