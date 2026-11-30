#!/usr/bin/env python3
"""Constants for port3ds/game/port_sincosf.c (run once; paste the output).
   pi/2 split into float parts whose products with an integer k are exact, and the sin/cos polynomials."""
import numpy as np
from fractions import Fraction

# pi to ~330 bits (Machin)
def atan_inv(n, bits):
    one = 1 << bits
    x = one // n
    s = x
    n2 = n * n
    k = 1
    sign = -1
    while x:
        x //= n2
        k += 2
        s += sign * (x // k)
        sign = -sign
    return s
B = 400
pi = 4 * (4 * atan_inv(5, B) - atan_inv(239, B))
PIO2 = Fraction(pi, 2 << B)

def round_bits(fr, nb):
    """round fr to nb significant bits"""
    if fr == 0:
        return Fraction(0)
    sgn = 1 if fr > 0 else -1
    a = abs(fr)
    e = 0
    while a >= 2:
        a /= 2; e += 1
    while a < 1:
        a *= 2; e -= 1
    m = round(a * (1 << (nb - 1)))
    return sgn * Fraction(m, 1 << (nb - 1)) * Fraction(2) ** e

def parts(nb, n):
    rem = PIO2
    out = []
    for _ in range(n):
        p = round_bits(rem, nb)
        out.append(p)
        rem -= p
    tail = float(np.float32(float(rem)))
    return out, tail

def cf(fr):
    f = np.float32(float(fr))
    assert Fraction(float(f)) == fr, "not exact in float"
    return float(f)

def show(name, vals):
    print("static const float %s[] = {" % name)
    for v in vals:
        print("    %sf," % float(np.float32(v)).hex() if False else "    %.9ef," % float(np.float32(v)))
    print("};")

A, At = parts(18, 3)
B8, Bt = parts(8, 6)
print("/* tier A: 18-bit parts */")
for p in A: print("#define PA %s" % repr(cf(p)))
print("tail", repr(At))
print("/* tier B: 8-bit parts */")
for p in B8: print(repr(cf(p)))
print("tail", repr(Bt))
print("invpio2", repr(float(np.float32(2 / float(PIO2 * 2)))))

# polynomials in z = r^2 on [0, 0.82^2]
zmax = 0.82 ** 2
def fit(f, deg, w=None):
    n = 4000
    t = np.cos(np.pi * (np.arange(n) + 0.5) / n)
    z = (t + 1) / 2 * zmax
    z = z[z > 0.0025]
    r = np.sqrt(z)
    y = f(r)
    V = np.vander(z, deg, increasing=True)
    wt = 1.0 / (r ** (0 if w is None else w))
    c, *_ = np.linalg.lstsq(V * wt[:, None], y * wt, rcond=None)
    return c
import sys
ds = int(sys.argv[1]) if len(sys.argv) > 1 else 5
dc = int(sys.argv[2]) if len(sys.argv) > 2 else 4
# sin r = r + r^3 * S(z)
S = fit(lambda r: (np.sin(r) - r) / r ** 3, ds, 0)
# cos r = 1 - z/2 + z^2 * C(z)
C = fit(lambda r: (np.cos(r) - 1 + r * r / 2) / r ** 4, dc, 0)
print("S", [repr(float(np.float32(c))) for c in S])
print("C", [repr(float(np.float32(c))) for c in C])
