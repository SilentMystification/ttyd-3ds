/* Host test of port3ds/game/port_sincosf.c: exhaustive over all finite floats |x| <= 2^16 against double sin/cos.
 *   gcc -O2 -fopenmp -ffp-contract=off -Iport3ds/include -Itools/port3ds/sinstudy -o build/sincosfast_test tools/port3ds/sinstudy/sincosfast_test.c port3ds/game/port_sincosf.c -lm
 *   build/sincosfast_test exhaustive | timing
 * Error unit: ulp of the correctly rounded float result, measured against the double value (error <= 0.5 for a
 * correctly rounded result). "wrong" counts results that are not the correctly rounded float. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "plat/port_sincosf.h"
#include "newlib_sincosf.h" /* the devkitARM newlib sinf/cosf as the console runs them (host double math) */

static double ulp_err(float got, double ref) {
    float r = (float)ref;
    if (r == 0.0f || !isfinite(r)) {
        return got == r ? 0.0 : 1e9;
    }
    int e;
    frexpf(r, &e);
    double ulp = ldexp(1.0, e - 24);
    if (fabsf(r) < 1.17549435e-38f) {
        ulp = ldexp(1.0, -149);
    }
    return fabs((double)got - ref) / ulp;
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static int exhaustive(void) {
    /* all float bit patterns with |x| <= 65536: 0x00000000 .. 0x47800000 and the negatives */
    double maxs = 0, maxc = 0, maxs_x = 0, maxc_x = 0;
    uint64_t gt1s = 0, gt1c = 0, gt2s = 0, gt2c = 0, wrongs = 0, wrongc = 0, n = 0;
#pragma omp parallel
    {
        double ms = 0, mc = 0, msx = 0, mcx = 0;
        uint64_t a1s = 0, a1c = 0, a2s = 0, a2c = 0, ws = 0, wc = 0;
#pragma omp for schedule(static)
        for (int64_t i = 0; i <= 0x47800000LL; i++) {
            for (int sg = 0; sg < 2; sg++) {
                uint32_t u = (uint32_t)i | (sg ? 0x80000000u : 0u);
                float x;
                memcpy(&x, &u, 4);
                float s, c;
                port_sincosf(x, &s, &c);
                double es = ulp_err(s, sin((double)x)), ec = ulp_err(c, cos((double)x));
                if (es > ms) { ms = es; msx = x; }
                if (ec > mc) { mc = ec; mcx = x; }
                a1s += es > 1.0; a1c += ec > 1.0;
                a2s += es > 2.0; a2c += ec > 2.0;
                ws += es > 0.5; wc += ec > 0.5;
            }
        }
#pragma omp critical
        {
            if (ms > maxs) { maxs = ms; maxs_x = msx; }
            if (mc > maxc) { maxc = mc; maxc_x = mcx; }
            gt1s += a1s; gt1c += a1c; gt2s += a2s; gt2c += a2c; wrongs += ws; wrongc += wc;
        }
    }
    n = 2ull * (0x47800000ull + 1);
    printf("inputs %llu (|x| <= 65536, both signs, incl. +-0)\n", (unsigned long long)n);
    printf("sin: max %.4f ulp at x=%.9g (%a); >0.5 ulp %llu, >1 ulp %llu, >2 ulp %llu\n", maxs, maxs_x, maxs_x,
           (unsigned long long)wrongs, (unsigned long long)gt1s, (unsigned long long)gt2s);
    printf("cos: max %.4f ulp at x=%.9g (%a); >0.5 ulp %llu, >1 ulp %llu, >2 ulp %llu\n", maxc, maxc_x, maxc_x,
           (unsigned long long)wrongc, (unsigned long long)gt1c, (unsigned long long)gt2c);
    return (maxs > 2.0 || maxc > 2.0);
}

static volatile float g_sink;

static void timing(void) {
    enum { N = 20000000 };
    static float xs[4096];
    uint32_t seed = 12345;
    const float ranges[3] = {6.2831853f, 100.0f, 30000.0f};
    for (int rg = 0; rg < 3; rg++) {
        for (int i = 0; i < 4096; i++) {
            seed = seed * 1664525u + 1013904223u;
            xs[i] = ((float)(seed >> 8) / 8388608.0f - 1.0f) * ranges[rg];
        }
        double t0 = now();
        float acc = 0;
        for (int i = 0; i < N; i++) {
            float s, c;
            port_sincosf(xs[i & 4095], &s, &c);
            acc += s + c;
        }
        double t1 = now();
        g_sink = acc;
        acc = 0;
        for (int i = 0; i < N; i++) {
            float x = xs[i & 4095];
            acc += sinf(x) + cosf(x);
        }
        double t2 = now();
        g_sink = acc;
        acc = 0;
        for (int i = 0; i < N; i++) {
            float x = xs[i & 4095];
            acc += newlib_sinf(x) + newlib_cosf(x);
        }
        double t3 = now();
        g_sink = acc;
        printf("  newlib transliteration sinf+cosf %.2f ns/call\n", (t3 - t2) * 1e9 / N);
        printf("x in [-%g, %g]: port_sincosf %.2f ns/call, libm sinf+cosf %.2f ns/call\n", ranges[rg], ranges[rg],
               (t1 - t0) * 1e9 / N, (t2 - t1) * 1e9 / N);
    }
}

int main(int argc, char** argv) {
    newlib_sincosf_init();
    if (argc > 1 && !strcmp(argv[1], "timing")) {
        timing();
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "exhaustive")) {
        return exhaustive();
    }
    fprintf(stderr, "usage: sincosfast_test exhaustive|timing\n");
    return 2;
}
