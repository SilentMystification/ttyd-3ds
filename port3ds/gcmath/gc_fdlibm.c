/* The GameCube's double sin and cos, operation for operation (docs/archive/PORT_3DS_SINCOS.md).
 *
 * MSL's sin/cos are Sun fdlibm 5.x (libs/msl/src/MSL_C.PPCEABI.bare.H.a), built by CodeWarrior with
 * "-fp_contract on": the compiler fused many a*b+c into one PowerPC fmadd/fmsub/fnmsub, which rounds once.
 * A C compiler that does not fuse (the port's newlib build, VFPv2 has no fused multiply-add) gives a
 * different last bit now and then. This file follows the original object code (build/G8ME01/asm, files
 * k_sin.s, k_cos.s, e_rem_pio2.s, s_sin.s, s_cos.s): every fused instruction is a GCM_FMA here, every
 * other operation is a plain C operation. Compile it with -ffp-contract=off.
 *
 * __kernel_rem_pio2 (|x| >= 2^20 * pi/2) also has fmadds, but all their products are exact (24-bit by
 * 24-bit pieces), so the plain C of the original source gives the same values.
 *
 * GCM_FMA: the host test defines GCM_HOST_FMA (C99 fma, correctly rounded); otherwise gcm_fma below, an
 * integer emulation, correctly rounded to nearest for normal operands and a normal result (the only cases
 * these routines meet; the host test checks it against fma()).
 *
 * This is the slow path of gc_sincosf.c and the reference of the host test (tools/port3ds/sinstudy). */
#include <stdint.h>
#include <string.h>

#include "gc_fdlibm.h"

static inline uint32_t hi_word(double x) {
    uint64_t u;
    memcpy(&u, &x, 8);
    return (uint32_t)(u >> 32);
}
static inline double from_words(uint32_t hi, uint32_t lo) {
    uint64_t u = (uint64_t)hi << 32 | lo;
    double x;
    memcpy(&x, &u, 8);
    return x;
}

#ifdef GCM_HOST_FMA
#include <math.h>
#define GCM_FMA(a, b, c) fma((a), (b), (c))
#else
#define GCM_FMA(a, b, c) gcm_fma((a), (b), (c))
#endif

/* ---- correctly rounded a*b+c from integers (no fused instruction on VFPv2) ---- */

typedef struct {
    uint64_t hi, lo;
} U128;

static inline U128 mul64(uint64_t a, uint64_t b) {
    uint64_t a0 = (uint32_t)a, a1 = a >> 32, b0 = (uint32_t)b, b1 = b >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    U128 r;
    r.lo = (mid << 32) | (uint32_t)p00;
    r.hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    return r;
}
static inline U128 shl128(U128 v, int s) { /* 0 <= s < 128 */
    U128 r;
    if (s == 0) {
        return v;
    }
    if (s >= 64) {
        r.hi = v.lo << (s - 64);
        r.lo = 0;
    } else {
        r.hi = (v.hi << s) | (v.lo >> (64 - s));
        r.lo = v.lo << s;
    }
    return r;
}
static inline U128 shr128_sticky(U128 v, int s) { /* bits shifted out are ORed into bit 0 */
    U128 r;
    uint64_t lost;
    if (s == 0) {
        return v;
    }
    if (s >= 128) {
        r.hi = 0;
        r.lo = (v.hi | v.lo) != 0;
        return r;
    }
    if (s >= 64) {
        lost = v.lo | (s > 64 ? v.hi << (128 - s) : 0);
        r.lo = v.hi >> (s - 64);
        r.hi = 0;
    } else {
        lost = v.lo << (64 - s);
        r.lo = (v.lo >> s) | (v.hi << (64 - s));
        r.hi = v.hi >> s;
    }
    r.lo |= lost != 0;
    return r;
}
static inline int clz128(U128 v) {
    return v.hi ? __builtin_clzll(v.hi) : 64 + __builtin_clzll(v.lo);
}

double gcm_fma(double a, double b, double c) {
    uint64_t ua, ub, uc;
    memcpy(&ua, &a, 8);
    memcpy(&ub, &b, 8);
    memcpy(&uc, &c, 8);
    int ea = (int)(ua >> 52 & 0x7ff), eb = (int)(ub >> 52 & 0x7ff), ec = (int)(uc >> 52 & 0x7ff);
    /* zero, subnormal, infinite or NaN operands: the plain operations give the same value here */
    if (ea == 0 || eb == 0 || ea == 0x7ff || eb == 0x7ff || ec == 0x7ff) {
        return a * b + c;
    }
    int sp = (int)((ua ^ ub) >> 63);
    uint64_t ma = (ua & 0xfffffffffffffull) | 0x10000000000000ull;
    uint64_t mb = (ub & 0xfffffffffffffull) | 0x10000000000000ull;
    U128 p = mul64(ma, mb); /* 105 or 106 bits */
    int xp = ea + eb - 1075 - 1075; /* p * 2^xp */
    if (ec == 0) {                  /* c == 0 (subnormal c does not occur): round the product */
        if ((uc << 1) != 0) {
            return a * b + c;
        }
    }
    int sh = clz128(p) - 2; /* top bit to bit 125 */
    p = shl128(p, sh);
    xp -= sh;
    if (ec != 0) {
        int sc = (int)(uc >> 63);
        U128 q;
        q.hi = 0;
        q.lo = (uc & 0xfffffffffffffull) | 0x10000000000000ull;
        q = shl128(q, 73); /* top bit to bit 125 */
        int xq = ec - 1075 - 73;
        int x;
        if (xp >= xq) {
            q = shr128_sticky(q, xp - xq);
            x = xp;
        } else {
            p = shr128_sticky(p, xq - xp);
            x = xq;
        }
        U128 s;
        if (sp == sc) {
            s.lo = p.lo + q.lo;
            s.hi = p.hi + q.hi + (s.lo < p.lo);
        } else {
            if (p.hi > q.hi || (p.hi == q.hi && p.lo >= q.lo)) {
                s.lo = p.lo - q.lo;
                s.hi = p.hi - q.hi - (p.lo < q.lo);
            } else {
                s.lo = q.lo - p.lo;
                s.hi = q.hi - p.hi - (q.lo < p.lo);
                sp = sc;
            }
            if ((s.hi | s.lo) == 0) {
                return 0.0; /* exact zero: +0 when rounding to nearest */
            }
        }
        p = s;
        xp = x;
    }
    /* normalise to top bit 127, keep 53 bits, round to nearest even */
    int z = clz128(p);
    p = shl128(p, z);
    xp -= z;
    uint64_t m = p.hi >> 11;
    uint64_t rest = (p.hi & 0x7ff);
    int round_bit = (int)(rest >> 10 & 1);
    int sticky = (rest & 0x3ff) != 0 || p.lo != 0;
    if (round_bit && (sticky || (m & 1))) {
        m++;
        if (m >> 53) {
            m >>= 1;
            xp++;
        }
    }
    int e = xp + 1150; /* value = m * 2^(xp + 75) = m * 2^(e - 1075) */
    if (e <= 0 || e >= 0x7ff) {
        return a * b + c; /* outside the normal range: not met by these routines */
    }
    uint64_t r = ((uint64_t)sp << 63) | ((uint64_t)e << 52) | (m & 0xfffffffffffffull);
    double d;
    memcpy(&d, &r, 8);
    return d;
}

/* ---- k_sin.s ---- */
static const double half = 0.5, one = 1.0, S1 = -1.66666666666666324348e-01, S2 = 8.33333333332248946124e-03,
                    S3 = -1.98412698298579493134e-04, S4 = 2.75573137070700676789e-06,
                    S5 = -2.50507602534068634195e-08, S6 = 1.58969099521155010221e-10;

static double k_sin(double x, double y, int iy) {
    uint32_t ix = hi_word(x) & 0x7fffffff;
    if (ix < 0x3e400000 && (int)x == 0) {
        return x;
    }
    double z = x * x;
    double v = z * x;
    double r = GCM_FMA(z, GCM_FMA(z, GCM_FMA(z, GCM_FMA(S6, z, S5), S4), S3), S2);
    if (iy == 0) {
        return GCM_FMA(v, GCM_FMA(z, r, S1), x);
    }
    double t = GCM_FMA(half, y, -(v * r));
    t = GCM_FMA(z, t, -y);
    t = GCM_FMA(-S1, v, t);
    return x - t;
}

/* ---- k_cos.s ---- */
static const double C1 = 4.16666666666666019037e-02, C2 = -1.38888888888741095749e-03,
                    C3 = 2.48015872894767294178e-05, C4 = -2.75573143513906633035e-07,
                    C5 = 2.08757232129817482790e-09, C6 = -1.13596475577881948265e-11;

static double k_cos(double x, double y) {
    uint32_t ix = hi_word(x) & 0x7fffffff;
    if (ix < 0x3e400000 && (int)x == 0) {
        return one;
    }
    double z = x * x;
    double r = z * GCM_FMA(z, GCM_FMA(z, GCM_FMA(z, GCM_FMA(z, GCM_FMA(C6, z, C5), C4), C3), C2), C1);
    if (ix < 0x3fd33333) {
        double t = GCM_FMA(z, r, -(x * y));
        return one - GCM_FMA(half, z, -t);
    }
    double qx = ix > 0x3fe90000 ? 0.28125 : from_words(ix - 0x00200000, 0);
    double xy = x * y;
    double hz = GCM_FMA(half, z, -qx);
    double t = GCM_FMA(z, r, -xy);
    double a = one - qx;
    return a - (hz - t);
}

/* ---- e_rem_pio2.s (+ k_rem_pio2.c) ---- */
static const int32_t two_over_pi[] = {
    0xA2F983, 0x6E4E44, 0x1529FC, 0x2757D1, 0xF534DD, 0xC0DB62, 0x95993C, 0x439041, 0xFE5163, 0xABDEBB, 0xC561B7,
    0x246E3A, 0x424DD2, 0xE00649, 0x2EEA09, 0xD1921C, 0xFE1DEB, 0x1CB129, 0xA73EE8, 0x8235F5, 0x2EBB44, 0x84E99C,
    0x7026B4, 0x5F7E41, 0x3991D6, 0x398353, 0x39F49C, 0x845F8B, 0xBDF928, 0x3B1FF8, 0x97FFDE, 0x05980F, 0xEF2F11,
    0x8B5A0A, 0x6D1F6D, 0x367ECF, 0x27CB09, 0xB74F46, 0x3F669E, 0x5FEA2D, 0x7527BA, 0xC7EBE5, 0xF17B3D, 0x0739F7,
    0x8A5292, 0xEA6BFB, 0x5FB11F, 0x8D5D08, 0x560330, 0x46FC7B, 0x6BABF0, 0xCFBC20, 0x9AF436, 0x1DA9E3, 0x91615E,
    0xE61B08, 0x659985, 0x5F14A0, 0x68408D, 0xFFD880, 0x4D7327, 0x310606, 0x1556CA, 0x73A8C9, 0x60E27B, 0xC08C6B,
};
static const uint32_t npio2_hw[] = {
    0x3FF921FB, 0x400921FB, 0x4012D97C, 0x401921FB, 0x401F6A7A, 0x4022D97C, 0x4025FDBB, 0x402921FB,
    0x402C463A, 0x402F6A7A, 0x4031475C, 0x4032D97C, 0x40346B9C, 0x4035FDBB, 0x40378FDB, 0x403921FB,
    0x403AB41B, 0x403C463A, 0x403DD85A, 0x403F6A7A, 0x40407E4C, 0x4041475C, 0x4042106C, 0x4042D97C,
    0x4043A28C, 0x40446B9C, 0x404534AC, 0x4045FDBB, 0x4046C6CB, 0x40478FDB, 0x404858EB, 0x404921FB,
};
static const double zero = 0.0, two24 = 1.67772160000000000000e+07, twon24 = 5.96046447753906250000e-08,
                    invpio2 = 6.36619772367581382433e-01, pio2_1 = 1.57079632673412561417e+00,
                    pio2_1t = 6.07710050650619224932e-11, pio2_2 = 6.07710050630396597660e-11,
                    pio2_2t = 2.02226624879595063154e-21, pio2_3 = 2.02226624871116645580e-21,
                    pio2_3t = 8.47842766036889956997e-32;
static const double PIo2[] = {
    1.57079625129699707031e+00, 7.54978941586159635335e-08, 5.39030252995776476554e-15,
    3.28200341580791294123e-22, 1.27065575308067607349e-29, 1.22933308981111328932e-36,
    2.73370053816464559624e-44, 2.16741683877804819444e-51,
};

/* ldexp/floor for the values k_rem_pio2 meets (normal results, |z| < 2^53) */
static double gcm_ldexp(double x, int n) {
    uint64_t u;
    if (x == 0.0) {
        return x;
    }
    memcpy(&u, &x, 8);
    int e = (int)(u >> 52 & 0x7ff) + n;
    u = (u & ~(0x7ffull << 52)) | ((uint64_t)e << 52);
    memcpy(&x, &u, 8);
    return x;
}
static double gcm_floor(double x) { /* x >= 0 here */
    double t = (double)(int64_t)x;
    return t > x ? t - 1.0 : t;
}

static int k_rem_pio2(double* x, double* y, int e0, int nx) {
    /* MSL k_rem_pio2.c with prec = 2 (jk = 4) */
    int jz, jx, jv, jp, jk, carry, n, iq[20], i, j, k, m, q0, ih;
    double z, fw, f[20], fq[20], q[20];

    jk = 4;
    jp = jk;
    jx = nx - 1;
    jv = (e0 - 3) / 24;
    if (jv < 0) {
        jv = 0;
    }
    q0 = e0 - 24 * (jv + 1);
    j = jv - jx;
    m = jx + jk;
    for (i = 0; i <= m; i++, j++) {
        f[i] = (j < 0) ? zero : (double)two_over_pi[j];
    }
    for (i = 0; i <= jk; i++) {
        for (j = 0, fw = 0.0; j <= jx; j++) {
            fw += x[j] * f[jx + i - j];
        }
        q[i] = fw;
    }
    jz = jk;
recompute:
    for (i = 0, j = jz, z = q[jz]; j > 0; i++, j--) {
        fw = (double)((int)(twon24 * z));
        iq[i] = (int)(z - two24 * fw);
        z = q[j - 1] + fw;
    }
    z = gcm_ldexp(z, q0);
    z -= 8.0 * gcm_floor(z * 0.125);
    n = (int)z;
    z -= (double)n;
    ih = 0;
    if (q0 > 0) {
        i = (iq[jz - 1] >> (24 - q0));
        n += i;
        iq[jz - 1] -= i << (24 - q0);
        ih = iq[jz - 1] >> (23 - q0);
    } else if (q0 == 0) {
        ih = iq[jz - 1] >> 23;
    } else if (z >= 0.5) {
        ih = 2;
    }
    if (ih > 0) {
        n += 1;
        carry = 0;
        for (i = 0; i < jz; i++) {
            j = iq[i];
            if (carry == 0) {
                if (j != 0) {
                    carry = 1;
                    iq[i] = 0x1000000 - j;
                }
            } else {
                iq[i] = 0xffffff - j;
            }
        }
        if (q0 > 0) {
            switch (q0) {
                case 1: iq[jz - 1] &= 0x7fffff; break;
                case 2: iq[jz - 1] &= 0x3fffff; break;
            }
        }
        if (ih == 2) {
            z = one - z;
            if (carry != 0) {
                z -= gcm_ldexp(one, q0);
            }
        }
    }
    if (z == zero) {
        j = 0;
        for (i = jz - 1; i >= jk; i--) {
            j |= iq[i];
        }
        if (j == 0) {
            for (k = 1; iq[jk - k] == 0; k++) {
            }
            for (i = jz + 1; i <= jz + k; i++) {
                f[jx + i] = (double)two_over_pi[jv + i];
                for (j = 0, fw = 0.0; j <= jx; j++) {
                    fw += x[j] * f[jx + i - j];
                }
                q[i] = fw;
            }
            jz += k;
            goto recompute;
        }
    }
    if (z == 0.0) {
        jz -= 1;
        q0 -= 24;
        while (iq[jz] == 0) {
            jz--;
            q0 -= 24;
        }
    } else {
        z = gcm_ldexp(z, -q0);
        if (z >= two24) {
            fw = (double)((int)(twon24 * z));
            iq[jz] = (int)(z - two24 * fw);
            jz += 1;
            q0 += 24;
            iq[jz] = (int)fw;
        } else {
            iq[jz] = (int)z;
        }
    }
    fw = gcm_ldexp(one, q0);
    for (i = jz; i >= 0; i--) {
        q[i] = fw * (double)iq[i];
        fw *= twon24;
    }
    for (i = jz; i >= 0; i--) {
        for (fw = 0.0, k = 0; k <= jp && k <= jz - i; k++) {
            fw += PIo2[k] * q[i + k];
        }
        fq[jz - i] = fw;
    }
    fw = 0.0;
    for (i = jz; i >= 0; i--) {
        fw += fq[i];
    }
    y[0] = (ih == 0) ? fw : -fw;
    fw = fq[0] - fw;
    for (i = 1; i <= jz; i++) {
        fw += fq[i];
    }
    y[1] = (ih == 0) ? fw : -fw;
    return n & 7;
}

static int rem_pio2(double x, double* y) {
    uint32_t hx = hi_word(x), ix = hx & 0x7fffffff;
    int neg = (int32_t)hx < 0;
    double z, w, t, r, fn;
    int n;
    if (ix < 0x4002d97c) { /* |x| < 3pi/4 */
        if (!neg) {
            z = x - pio2_1;
            if (ix != 0x3ff921fb) {
                y[0] = z - pio2_1t;
                y[1] = (z - y[0]) - pio2_1t;
            } else {
                z -= pio2_2;
                y[0] = z - pio2_2t;
                y[1] = (z - y[0]) - pio2_2t;
            }
            return 1;
        }
        z = x + pio2_1;
        if (ix != 0x3ff921fb) {
            y[0] = z + pio2_1t;
            y[1] = (z - y[0]) + pio2_1t;
        } else {
            z += pio2_2;
            y[0] = z + pio2_2t;
            y[1] = (z - y[0]) + pio2_2t;
        }
        return -1;
    }
    if (ix <= 0x413921fb) { /* |x| <= 2^19 pi/2 */
        t = neg ? -x : x;
        n = (int)GCM_FMA(invpio2, t, half);
        fn = (double)n;
        r = GCM_FMA(-pio2_1, fn, t);
        w = pio2_1t * fn;
        if (n < 32 && ix != npio2_hw[n - 1]) {
            y[0] = r - w;
        } else {
            int j = (int)(ix >> 20), i;
            y[0] = r - w;
            i = j - (int)(hi_word(y[0]) >> 20 & 0x7ff);
            if (i > 16) {
                t = r;
                w = pio2_2 * fn;
                r = t - w;
                w = GCM_FMA(pio2_2t, fn, -((t - r) - w));
                y[0] = r - w;
                i = j - (int)(hi_word(y[0]) >> 20 & 0x7ff);
                if (i > 49) {
                    t = r;
                    w = pio2_3 * fn;
                    r = t - w;
                    w = GCM_FMA(pio2_3t, fn, -((t - r) - w));
                    y[0] = r - w;
                }
            }
        }
        y[1] = (r - y[0]) - w;
        if (neg) {
            y[0] = -y[0];
            y[1] = -y[1];
            return -n;
        }
        return n;
    }
    /* large: 24-bit pieces of |x| */
    {
        double tx[3];
        int e0 = (int)(ix >> 20) - 1046, nx, i;
        uint64_t u;
        memcpy(&u, &x, 8);
        z = from_words(ix - ((uint32_t)e0 << 20), (uint32_t)u);
        for (i = 0; i < 2; i++) {
            tx[i] = (double)((int)z);
            z = (z - tx[i]) * two24;
        }
        tx[2] = z;
        nx = 3;
        while (tx[nx - 1] == zero) {
            nx--;
        }
        n = k_rem_pio2(tx, y, e0, nx);
        if (neg) {
            y[0] = -y[0];
            y[1] = -y[1];
            return -n;
        }
        return n;
    }
}

double gcm_sin(double x) {
    uint32_t ix = hi_word(x) & 0x7fffffff;
    double y[2];
    if (ix <= 0x3fe921fb) {
        return k_sin(x, 0.0, 0);
    }
    if (ix >= 0x7ff00000) {
        return x - x;
    }
    switch (rem_pio2(x, y) & 3) {
        case 0: return k_sin(y[0], y[1], 1);
        case 1: return k_cos(y[0], y[1]);
        case 2: return -k_sin(y[0], y[1], 1);
        default: return -k_cos(y[0], y[1]);
    }
}

double gcm_cos(double x) {
    uint32_t ix = hi_word(x) & 0x7fffffff;
    double y[2];
    if (ix <= 0x3fe921fb) {
        return k_cos(x, 0.0);
    }
    if (ix >= 0x7ff00000) {
        return x - x;
    }
    switch (rem_pio2(x, y) & 3) {
        case 0: return k_cos(y[0], y[1]);
        case 1: return -k_sin(y[0], y[1], 1);
        case 2: return -k_cos(y[0], y[1]);
        default: return k_sin(y[0], y[1], 1);
    }
}
