/* sinf/cosf equal to the GameCube's (float)sin((double)x) and (float)cos((double)x), bit for bit, with no
 * double operation on the common path (docs/archive/PORT_3DS_SINCOS.md). Not linked into the game yet.
 *
 * Method (the CORE-MATH pattern, in 32-bit integer arithmetic for the ARM11):
 *  1. |x| < 2^-12: sin x rounds to x and cos x to 1 (the GameCube gives the same).
 *  2. Reduction: x * 2/pi from the 24-bit mantissa and a 96-bit window of 2/pi (three 32x32->64 products, any
 *     exponent: Payne-Hanek and Cody-Waite in one), giving n (quadrant) and r in [-1/2, 1/2] with 64
 *     fraction bits.
 *  3. |r| = k/64 + d, |d| <= 1/128; a 33-entry table holds sin, cos of k pi/128 (and times pi/2) with 63
 *     fraction bits; with delta = d pi/2:
 *       sin = S - S c2 + (Cp |d| - C s3) sgn d      cos = C - C c2 - (Sp |d| - S s3) sgn d
 *     c2 = 1 - cos delta, s3 = |delta| - sin |delta| in 32-bit fixed point (their size is below 2^-13).
 *     The result has an absolute error below err (63 fraction bits; bound per case below).
 *  4. Rounding test: when the interval [v - err, v + err] holds no rounding boundary (a float midpoint), the
 *     rounded v is the correctly rounded value, and the GameCube's value too (its double result is within
 *     2^-52 relative of the true value, far inside err). Otherwise (about 1 call in 10^5) the slow path
 *     returns (float)gcm_sin((double)x): the GameCube's double computation itself (gc_fdlibm.c).
 * tools/port3ds/sinstudy/gcsincos_test.c checks every one of the 2^32 inputs on the host. */
#include <stdint.h>
#include <string.h>

#include "gc_fdlibm.h"
#include "gc_sincosf.h"

typedef struct {
    uint64_t s, c, sp, cp;
} GcsEntry;
#include "gc_sincosf_tables.h"

#ifndef GCS_INLINE
#define GCS_INLINE static inline __attribute__((always_inline))
#endif

static inline uint32_t f2u(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}
static inline float u2f(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}
static inline uint64_t mul32(uint32_t a, uint32_t b) { return (uint64_t)a * b; } /* one umull */

/* (a * b) >> 64, low 32x32 product left out: three umulls, error below 3 */
static inline uint64_t mulhi64(uint64_t a, uint64_t b) {
    uint32_t ah = (uint32_t)(a >> 32), al = (uint32_t)a, bh = (uint32_t)(b >> 32), bl = (uint32_t)b;
    return mul32(ah, bh) + (mul32(ah, bl) >> 32) + (mul32(al, bh) >> 32);
}

typedef struct {
    uint32_t q;   /* quadrant of |x| (n mod 4) */
    uint32_t neg; /* 1: r < 0 */
    uint32_t k;   /* table index */
    uint32_t dneg;
    uint64_t ad;  /* |d|, 64 fraction bits, <= 2^57 */
} GcsRed;

/* x = m 2^e, m 24-bit; e >= -35 (|x| >= 2^-12) */
GCS_INLINE void gcs_reduce(uint32_t ax, GcsRed* o) {
    int e = (int)(ax >> 23) - 150;
    uint32_t m = (ax & 0x7fffffu) | 0x800000u;
    uint32_t w2, w1, w0;
    int shift;
    if (e < 2) {
        w2 = gcs_2opi[0];
        w1 = gcs_2opi[1];
        w0 = gcs_2opi[2];
        shift = 32 - e; /* 31..67 */
    } else {
        int off = e - 2, wi = off >> 5, sh = off & 31;
        if (sh == 0) {
            w2 = gcs_2opi[wi];
            w1 = gcs_2opi[wi + 1];
            w0 = gcs_2opi[wi + 2];
        } else {
            w2 = (gcs_2opi[wi] << sh) | (gcs_2opi[wi + 1] >> (32 - sh));
            w1 = (gcs_2opi[wi + 1] << sh) | (gcs_2opi[wi + 2] >> (32 - sh));
            w0 = (gcs_2opi[wi + 2] << sh) | (gcs_2opi[wi + 3] >> (32 - sh));
        }
        shift = 30;
    }
    /* P = m * (w2:w1:w0), 120 bits as hi:lo */
    uint64_t p0 = mul32(m, w0), p1 = mul32(m, w1), p2 = mul32(m, w2);
    uint64_t t = (p0 >> 32) + (uint32_t)p1;
    uint64_t lo = (t << 32) | (uint32_t)p0;
    uint64_t hi = p2 + (p1 >> 32) + (t >> 32);
    uint64_t frac;
    uint32_t ip;
    if (shift < 64) {
        frac = (lo >> shift) | (hi << (64 - shift));
        ip = (uint32_t)(hi >> shift);
    } else {
        frac = hi >> (shift - 64);
        ip = 0;
    }
    /* nearest quadrant: r = frac - 1 when frac >= 1/2 */
    uint32_t up = (uint32_t)(frac >> 63);
    o->q = (ip + up) & 3u;
    o->neg = up;
    uint64_t ar = up ? (uint64_t)0 - frac : frac; /* |r|, <= 2^63 */
    uint32_t k = (uint32_t)((ar + (1ull << 57)) >> 58);
    int64_t d = (int64_t)(ar - ((uint64_t)k << 58));
    o->k = k;
    o->dneg = d < 0;
    o->ad = d < 0 ? (uint64_t)0 - (uint64_t)d : (uint64_t)d;
}

/* c2 = 1 - cos delta (45 fraction bits), s3 = |delta| - sin |delta| (50 fraction bits) */
GCS_INLINE void gcs_corr(uint64_t ad, uint32_t* c2, uint32_t* s3) {
    uint32_t dd = (uint32_t)(ad >> 26);                         /* |d|, 38 fraction bits */
    uint32_t de = (uint32_t)(mul32(dd, GCS_PIO2_Q31) >> 31);    /* delta, 38 */
    uint32_t z = (uint32_t)(mul32(de, de) >> 32);               /* delta^2, 44 */
    uint32_t a = GCS_K24 - (uint32_t)(mul32(z, GCS_K720) >> 48); /* 1/24 - z/720, 36 */
    uint32_t b = 0x80000000u - (uint32_t)(mul32(z, a) >> 48);    /* 1/2 - z a, 32 */
    *c2 = (uint32_t)(mul32(z, b) >> 31);                         /* z b, 45 */
    uint32_t d3 = (uint32_t)(mul32(de, z) >> 32);               /* delta^3, 50 */
    uint32_t f = GCS_K6 - (uint32_t)(mul32(z, GCS_K120) >> 48);  /* 1/6 - z/120, 34 */
    *s3 = (uint32_t)(mul32(d3, f) >> 34);                        /* 50 */
}

/* v * c2 (c2 with 45 fraction bits): two umulls */
static inline uint64_t mul_c2(uint64_t v, uint32_t c2) {
    return (mul32((uint32_t)(v >> 32), c2) + (mul32((uint32_t)v, c2) >> 32)) >> 13;
}
/* v * s3 (s3 with 50 fraction bits), top word of v only: one umull */
static inline uint64_t mul_s3(uint64_t v, uint32_t s3) { return mul32((uint32_t)(v >> 32), s3) >> 18; }

/* Host test hooks: GCS_STATS counts the slow calls; GCS_ERR_SHIFT shrinks every error bound by 2^shift (the
 * test runs with 1: bounds / 2 still pass; / 4 fails on 2 inputs). Neither is defined in a game build. */
#ifdef GCS_STATS
unsigned long long gcs_slow_calls;
#define GCS_COUNT_SLOW() __atomic_fetch_add(&gcs_slow_calls, 1, __ATOMIC_RELAXED)
#else
#define GCS_COUNT_SLOW() ((void)0)
#endif
#ifndef GCS_ERR_SHIFT
#define GCS_ERR_SHIFT 0
#endif

__attribute__((noinline)) static float gcs_slow_sin(float x) {
    GCS_COUNT_SLOW();
    return (float)gcm_sin((double)x);
}
__attribute__((noinline)) static float gcs_slow_cos(float x) {
    GCS_COUNT_SLOW();
    return (float)gcm_cos((double)x);
}

/* sin |theta|, cos |theta| with 63 fraction bits; error bounds in the same units */
GCS_INLINE uint64_t gcs_sin_q63(const GcsEntry* t, const GcsRed* r, uint32_t c2, uint32_t s3, uint32_t* err) {
    uint64_t lin = mulhi64(t->cp, r->ad) - mul_s3(t->c, s3);
    uint64_t v = t->s - mul_c2(t->s, c2);
    *err = (0x10000u + (uint32_t)(t->s >> 41)) >> GCS_ERR_SHIFT;
    return r->dneg ? v - lin : v + lin;
}
GCS_INLINE uint64_t gcs_cos_q63(const GcsEntry* t, const GcsRed* r, uint32_t c2, uint32_t s3, uint32_t* err) {
    uint64_t lin = mulhi64(t->sp, r->ad) - mul_s3(t->s, s3);
    uint64_t v = t->c - mul_c2(t->c, c2);
    *err = (0x10000u + (uint32_t)(t->c >> 41)) >> GCS_ERR_SHIFT;
    return r->dneg ? v + lin : v - lin;
}

/* Rounds v (63 fraction bits, 0 < v <= 1) to a float's bits; 0 when [v - err, v + err] holds a midpoint. */
GCS_INLINE uint32_t gcs_round(uint64_t v, uint32_t err) {
    if (v == 0) {
        return 0;
    }
    int lz = __builtin_clzll(v);
    if (lz > 40) {
        return 0;
    }
    uint64_t mv = v << lz;
    uint64_t em = (uint64_t)err << lz;
    uint64_t low = mv & 0xffffffffffull;
    uint64_t dist = low >= 0x8000000000ull ? low - 0x8000000000ull : 0x8000000000ull - low;
    if (dist <= em) {
        return 0;
    }
    uint32_t mant = (uint32_t)(mv >> 40) + (low > 0x8000000000ull);
    return ((uint32_t)(126 - lz) << 23) + mant; /* mant 2^24 carries into the exponent */
}


float gc_sinf(float x) {
    uint32_t u = f2u(x), ax = u & 0x7fffffffu;
    if (ax < 0x39800000u) { /* |x| < 2^-12 */
        return x;
    }
    if (ax >= 0x7f800000u) {
        return x - x;
    }
    GcsRed r;
    gcs_reduce(ax, &r);
    const GcsEntry* t = &gcs_tab[r.k];
    uint32_t c2, s3, err, bits;
    gcs_corr(r.ad, &c2, &s3);
    uint32_t neg = (u >> 31) ^ (r.q >> 1);
    if ((r.q & 1u) == 0) {
        uint64_t v = gcs_sin_q63(t, &r, c2, s3, &err);
        bits = gcs_round(v, err);
        neg ^= r.neg;
    } else {
        uint64_t v = gcs_cos_q63(t, &r, c2, s3, &err);
        bits = gcs_round(v, err);
    }
    if (__builtin_expect(bits == 0, 0)) {
        return gcs_slow_sin(x);
    }
    return u2f(bits | neg << 31);
}

float gc_cosf(float x) {
    uint32_t u = f2u(x), ax = u & 0x7fffffffu;
    if (ax < 0x39800000u) {
        return 1.0f;
    }
    if (ax >= 0x7f800000u) {
        return x - x;
    }
    GcsRed r;
    gcs_reduce(ax, &r);
    const GcsEntry* t = &gcs_tab[r.k];
    uint32_t c2, s3, err, bits;
    gcs_corr(r.ad, &c2, &s3);
    /* cos(pi/2 (q + r)): q 0 cos, 1 -sin, 2 -cos, 3 sin */
    uint32_t neg = ((r.q + 1u) >> 1) & 1u;
    if ((r.q & 1u) == 0) {
        uint64_t v = gcs_cos_q63(t, &r, c2, s3, &err);
        bits = gcs_round(v, err);
    } else {
        uint64_t v = gcs_sin_q63(t, &r, c2, s3, &err);
        bits = gcs_round(v, err);
        neg ^= r.neg;
    }
    if (__builtin_expect(bits == 0, 0)) {
        return gcs_slow_cos(x);
    }
    return u2f(bits | neg << 31);
}

void gc_sincosf(float x, float* sp, float* cp) {
    uint32_t u = f2u(x), ax = u & 0x7fffffffu;
    if (ax < 0x39800000u) {
        *sp = x;
        *cp = 1.0f;
        return;
    }
    if (ax >= 0x7f800000u) {
        *sp = *cp = x - x;
        return;
    }
    GcsRed r;
    gcs_reduce(ax, &r);
    const GcsEntry* t = &gcs_tab[r.k];
    uint32_t c2, s3, es, ec;
    gcs_corr(r.ad, &c2, &s3);
    uint64_t vs = gcs_sin_q63(t, &r, c2, s3, &es); /* sin |theta| */
    uint64_t vc = gcs_cos_q63(t, &r, c2, s3, &ec); /* cos |theta| */
    uint32_t bs = gcs_round(vs, es);
    uint32_t bc = gcs_round(vc, ec);
    uint32_t sneg = r.neg, xs = u >> 31;
    uint32_t sinb, cosb, sinneg, cosneg;
    switch (r.q) {
        case 0: sinb = bs; sinneg = sneg; cosb = bc; cosneg = 0; break;
        case 1: sinb = bc; sinneg = 0; cosb = bs; cosneg = sneg ^ 1u; break;
        case 2: sinb = bs; sinneg = sneg ^ 1u; cosb = bc; cosneg = 1; break;
        default: sinb = bc; sinneg = 1; cosb = bs; cosneg = sneg; break;
    }
    *sp = __builtin_expect(sinb == 0, 0) ? gcs_slow_sin(x) : u2f(sinb | (sinneg ^ xs) << 31);
    *cp = __builtin_expect(cosb == 0, 0) ? gcs_slow_cos(x) : u2f(cosb | cosneg << 31);
}
