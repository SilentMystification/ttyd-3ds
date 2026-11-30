/* devkitARM newlib sinf and cosf (ARM optimized-routines sincosf), operation order as in libm_a-sinf.o and
 * the optimized-routines source of cosf (vmla/vmls on VFPv2 are unfused: product rounded, then the add).
 * Tables: tables.h (from libm_a-sincosf_data.o). Call newlib_sincosf_init() once. */
#include <stdint.h>
#include <string.h>

#include "tables.h"

typedef struct {
    double sign[4], hpi_inv, hpi, c0, c1, c2, c3, c4, s1, s2, s3;
} NewlibSincosT;
static NewlibSincosT nl_tab[2];
static uint32_t nl_inv[24];

static void newlib_sincosf_init(void) {
    memcpy(nl_tab, tab_bytes, sizeof nl_tab);
    memcpy(nl_inv, inv_bytes, sizeof nl_inv);
}

static inline uint32_t nl_asu(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

/* reduce_large: |y| >= 120 */
static inline double nl_reduce_large(uint32_t u, uint32_t* n4) {
    uint32_t idx = (u >> 26) & 15;
    uint32_t a0 = nl_inv[idx], a1 = nl_inv[idx + 4], a2 = nl_inv[idx + 8];
    uint32_t m = (u & 0x007fffffu) | 0x800000u;
    m <<= (u >> 23) & 7;
    uint32_t hi = a0 * m;
    uint32_t lo = (uint32_t)(((uint64_t)m * a2) >> 32);
    uint64_t res = ((uint64_t)hi << 32 | lo) + (uint64_t)m * a1;
    uint32_t h = (uint32_t)(res >> 32) + 0x20000000u;
    *n4 = h >> 30;
    h &= 0xc0000000u;
    uint32_t hw = (uint32_t)(res >> 32) - h;
    int64_t sres = (int64_t)((uint64_t)hw << 32 | (uint32_t)res);
    double c;
    uint64_t cb = 0x3c1921fb54442d18ull;
    memcpy(&c, &cb, 8);
    return (double)sres * c;
}

static inline float nl_poly(double x, double x2, const NewlibSincosT* p, int n) {
    if ((n & 1) == 0) {
        double t = x * x2;
        double u2 = p->s2 + x2 * p->s3;
        double r = x + t * p->s1;
        double w = x2 * t;
        return (float)(r + u2 * w);
    }
    double r = p->c0 + x2 * p->c1;
    double x4 = x2 * x2;
    double x6 = x2 * x4;
    double c34 = p->c3 + x2 * p->c4;
    r = r + x4 * p->c2;
    return (float)(r + c34 * x6);
}

static float newlib_sinf(float y) {
    uint32_t u = nl_asu(y), top = (u >> 20) & 0x7ff;
    double x = (double)y, x2;
    uint32_t n4 = 0;
    int n = 0;
    if (top < 0x3f4) {
        x2 = x * x;
        if (top < 0x398) {
            return y;
        }
        double x3 = x * x2;
        double s = x + x3 * nl_tab[0].s1;
        double x5 = x2 * x3;
        double t = nl_tab[0].s2 + x2 * nl_tab[0].s3;
        return (float)(s + t * x5);
    } else if (top < 0x42f) {
        double r = x * nl_tab[0].hpi_inv;
        n = (int)((int32_t)r + 0x800000) >> 24;
        n4 = (uint32_t)n;
        x = x - (double)n * nl_tab[0].hpi;
    } else if (top <= 0x7f7) {
        x = nl_reduce_large(u, &n4);
        n = (int)(n4 + (u >> 31));
    } else {
        float z = y - y;
        return z / z;
    }
    x2 = x * x;
    const NewlibSincosT* p = (n & 2) ? &nl_tab[1] : &nl_tab[0];
    return nl_poly(x * nl_tab[0].sign[n & 3], x2, p, (int)(n4 & 1));
}

static float newlib_cosf(float y) {
    uint32_t u = nl_asu(y), top = (u >> 20) & 0x7ff;
    double x = (double)y, x2;
    uint32_t n4 = 0;
    int n = 0;
    if (top < 0x3f4) {
        x2 = x * x;
        if (top < 0x398) {
            return 1.0f;
        }
        return nl_poly(x, x2, &nl_tab[0], 1);
    } else if (top < 0x42f) {
        double r = x * nl_tab[0].hpi_inv;
        n = (int)((int32_t)r + 0x800000) >> 24;
        x = x - (double)n * nl_tab[0].hpi;
    } else if (top <= 0x7f7) {
        x = nl_reduce_large(u, &n4);
        n = (int)n4;
    } else {
        float z = y - y;
        return z / z;
    }
    const NewlibSincosT* p = (n & 2) ? &nl_tab[1] : &nl_tab[0];
    return nl_poly(x * nl_tab[0].sign[n & 3], x * x, p, n ^ 1);
}
