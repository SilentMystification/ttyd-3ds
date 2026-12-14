/* port_sincosf(x, &s, &c): sin and cos of one float angle with one shared range reduction.
 * docs/archive/PORT_3DS_SINCOS.md, "The fast candidate". Float only (no double, no divide, no fused operation:
 * the file is built with -ffp-contract=off and must stay that way, the error-free sums below need it).
 *
 *  1. k = round(x * 2/pi) with the 1.5 * 2^23 trick; the low two bits of the rounded float are k mod 4.
 *  2. Cody-Waite: r = x - k*pi/2 from parts of pi/2 whose products with k are exact floats
 *     (tier A, |k| <= 63: three 18-bit parts; tier B, |k| < 2^16: six 8-bit parts), the sums kept as an
 *     unevaluated pair (hi, lo) by error-free two_sum steps. |x| <= 65536 only; larger x, NaN, Inf: newlib.
 *  3. Minimax polynomials in z = r*r on |r| <= 0.82: sin r = r + r*z*S(z), cos r = 1 - z/2 + z*z*C(z).
 *  4. The quadrant picks and signs the two values by a table (no branch). */
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "plat/port_sincosf.h"

#define MAGIC 12582912.0f /* 1.5 * 2^23 */
#define INV_PIO2 0.63661975f

/* pi/2 = PA1 + PA2 + PA3 + PAT (18-bit parts: k*PAn exact for |k| < 64) */
#define PA1 1.5707931518554688f
#define PA2 3.1749368645250797e-06f
#define PA3 2.5633384304057927e-12f
#define PAT 5.721188916458728e-18f
/* pi/2 = PB1 + ... + PB6 + PBT (8-bit parts: k*PBn exact for |k| < 2^16) */
#define PB1 1.5703125f
#define PB2 0.000484466552734375f
#define PB3 (-6.407499313354492e-07f)
#define PB4 9.89530235528946e-10f
#define PB5 2.5579538487363607e-12f
#define PB6 5.384581669432009e-15f
#define PBT 5.721188916458728e-18f

/* sin r = r + r*z*(S1 + z*(S2 + z*(S3 + z*(S4 + z*S5)))) */
#define S1 (-0.1666666716337204f)
#define S2 0.008333333767950535f
#define S3 (-0.00019841265748254955f)
#define S4 2.7555699944059597e-06f
#define S5 (-2.4780769436461014e-08f)
/* cos r = 1 - z/2 + z*z*(C1 + z*(C2 + z*(C3 + z*C4))) */
#define C1 0.0416666679084301f
#define C2 (-0.0013888886896893382f)
#define C3 2.4800376195344143e-05f
#define C4 (-2.7274717240288737e-07f)

static const float k_sgn_s[4] = {1.0f, 1.0f, -1.0f, -1.0f};
static const float k_sgn_c[4] = {1.0f, -1.0f, -1.0f, 1.0f};

static inline void two_sum(float a, float b, float* s, float* e) {
    float t = a + b;
    float bb = t - a;
    *e = (a - (t - bb)) + (b - bb);
    *s = t;
}

void port_sincosf(float x, float* sp, float* cp) {
    float ax = fabsf(x);
    float hi, lo;
    uint32_t q;

    if (ax < 0.78539816f) { /* pi/4: no reduction */
        hi = x;
        lo = 0.0f;
        q = 0;
    } else if (ax < 98.0f) { /* tier A */
        float fk = x * INV_PIO2 + MAGIC;
        uint32_t bits;
        float k, t, e;
        memcpy(&bits, &fk, 4);
        q = bits & 3u;
        k = fk - MAGIC;
        t = x - k * PA1; /* exact */
        two_sum(t, -(k * PA2), &hi, &e);
        lo = e - (k * PA3 + k * PAT);
    } else if (ax < 65536.0f) { /* tier B */
        float fk = x * INV_PIO2 + MAGIC;
        uint32_t bits;
        float k, s, e;
        memcpy(&bits, &fk, 4);
        q = bits & 3u;
        k = fk - MAGIC;
        hi = x - k * PB1; /* exact */
        lo = 0.0f;
#define STEP(P) \
    two_sum(hi, -(k * (P)), &s, &e); \
    two_sum(s, e + lo, &hi, &lo)
        STEP(PB2);
        STEP(PB3);
        STEP(PB4);
        STEP(PB5);
        STEP(PB6);
#undef STEP
        two_sum(hi, lo - k * PBT, &hi, &lo);
    } else { /* |x| >= 65536, NaN, Inf */
        *sp = sinf(x);
        *cp = cosf(x);
        return;
    }

    {
        float z = hi * hi;
        float ps = S1 + z * (S2 + z * (S3 + z * (S4 + z * S5)));
        float pc = C1 + z * (C2 + z * (C3 + z * C4));
        float hz = 0.5f * z;
        float w = 1.0f - hz;
        float v[2];
        v[0] = hi + ((hi * z) * ps + lo * w);                                     /* sin r */
        v[1] = w + (((1.0f - w) - hz) + ((z * z) * pc - hi * lo));                /* cos r */
        *sp = v[q & 1u] * k_sgn_s[q];
        *cp = v[(q & 1u) ^ 1u] * k_sgn_c[q];
    }
}
