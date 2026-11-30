/* Host checks of the GameCube sin/cos reference (port3ds/gcmath/gc_fdlibm.c). Build and run: run_gcref.sh.
 *   gcref fma        software gcm_fma against C99 fma (random operands, many cancellations)
 *   gcref xcheck     gcm_sin/gcm_cos (operation-for-operation transcription of the GameCube object code)
 *                    against MSL's C compiled by GCC with -ffp-contract=fast -mfma (an independent guess of the
 *                    same fusions): every float input, double results
 *   gcref soft       gc_fdlibm with C99 fma against gc_fdlibm with gcm_fma: every float input, double results
 *   gcref compare    every float input x, GameCube (float)sin((double)x) and (float)cos((double)x) against
 *                    (a) newlib sinf/cosf (the port's sinf/cosf) and (b) strict fdlibm (the port's sin/cos,
 *                    no fused operations), as float results; and (c) double results of (b) against the GameCube
 * Numbers are printed; nothing is asserted. */
#include <math.h>
#include <omp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "newlib_sincosf.h"

double gcm_sin(double);  /* gc_fdlibm.c, C99 fma (GCM_HOST_FMA) */
double gcm_cos(double);
double gcs_sin(double);  /* gc_fdlibm.c, software fma (symbols renamed) */
double gcs_cos(double);
double gcs_fma(double, double, double);
double msl_sin(double);  /* MSL C, -ffp-contract=off: strict fdlibm */
double msl_cos(double);
double fu_sin(double);   /* MSL C, -ffp-contract=fast -mfma */
double fu_cos(double);

static inline uint64_t du(double d) {
    uint64_t u;
    memcpy(&u, &d, 8);
    return u;
}
static inline uint32_t fu(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}
static inline float uf(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}
static inline double ud(uint64_t u) {
    double d;
    memcpy(&d, &u, 8);
    return d;
}

static uint64_t rng(uint64_t* s) {
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return *s;
}

static int test_fma(void) {
    uint64_t bad = 0, n = 0;
#pragma omp parallel reduction(+ : bad, n)
    {
        uint64_t s = 0x9e3779b97f4a7c15ull ^ (uint64_t)omp_get_thread_num() * 0x1234567ull;
#pragma omp for
        for (int it = 0; it < 400000000; it++) {
            uint64_t ua = rng(&s), ub = rng(&s), uc = rng(&s);
            /* exponents near each other so products and c overlap and cancel */
            int ea = 1023 + (int)(ua % 120) - 60, eb = 1023 + (int)(ub % 120) - 60;
            int ec = ea + eb - 1023 + (int)(uc % 140) - 70;
            if (ec < 1 || ec > 2046) {
                continue;
            }
            double a = ud((ua & 0x800fffffffffffffull) | (uint64_t)ea << 52);
            double b = ud((ub & 0x800fffffffffffffull) | (uint64_t)eb << 52);
            double c = ud((uc & 0x800fffffffffffffull) | (uint64_t)ec << 52);
            if (it % 4 == 0) { /* c close to -a*b: deep cancellation */
                c = -(a * b);
                if (it % 8 == 0) {
                    c = ud(du(c) ^ (uc >> 40 & 7));
                }
            }
            double r1 = fma(a, b, c), r2 = gcs_fma(a, b, c);
            n++;
            if (du(r1) != du(r2) && !(r1 == 0 && r2 == 0)) {
                bad++;
            }
        }
    }
    printf("fma: %llu cases, %llu differ from C99 fma\n", (unsigned long long)n, (unsigned long long)bad);
    return 0;
}

typedef double (*DFn)(double);

static void cmp_double(const char* name, DFn a, DFn b) {
    uint64_t diff = 0, first = 0;
    int have = 0;
#pragma omp parallel for schedule(dynamic, 1 << 16) reduction(+ : diff)
    for (int64_t i = 0; i < (1ll << 32); i++) {
        float x = uf((uint32_t)i);
        if (x != x) {
            continue;
        }
        double ra = a((double)x), rb = b((double)x);
        if (du(ra) != du(rb) && !(ra != ra && rb != rb)) {
            diff++;
#pragma omp critical
            if (!have) {
                have = 1;
                first = (uint64_t)i;
            }
        }
    }
    printf("%s: %llu float inputs give a different double", name, (unsigned long long)diff);
    if (have) {
        printf(" (one: x=%a)", (double)uf((uint32_t)first));
    }
    printf("\n");
}

static double gc_sinf_ref(float x) { return gcm_sin((double)x); }

static void compare(void) {
    /* per function: [0] newlib float != gc float, [1] strict float != gc float, [2] strict double != gc double,
       [3] gc float != correctly rounded (sinl) float (sample estimate only: sinl is not an oracle) */
    uint64_t c[2][3] = {{0}}, hist[2][2][64] = {{{0}}};
#pragma omp parallel
    {
        uint64_t lc[2][3] = {{0}}, lh[2][2][64] = {{{0}}};
#pragma omp for schedule(dynamic, 1 << 16)
        for (int64_t i = 0; i < (1ll << 32); i++) {
            uint32_t u = (uint32_t)i;
            float x = uf(u);
            if (x != x || isinf(x)) {
                continue;
            }
            int eb = (int)((u >> 23) & 0xff) - 127 + 32; /* histogram bucket: binary exponent + 32 */
            if (eb < 0) {
                eb = 0;
            }
            if (eb > 63) {
                eb = 63;
            }
            for (int f = 0; f < 2; f++) {
                double g = f ? gcm_cos((double)x) : gcm_sin((double)x);
                double s = f ? msl_cos((double)x) : msl_sin((double)x);
                float gf = (float)g;
                float nf = f ? newlib_cosf(x) : newlib_sinf(x);
                if (fu(nf) != fu(gf)) {
                    lc[f][0]++;
                    lh[f][0][eb]++;
                }
                if (fu((float)s) != fu(gf)) {
                    lc[f][1]++;
                    lh[f][1][eb]++;
                }
                if (du(s) != du(g)) {
                    lc[f][2]++;
                }
            }
        }
#pragma omp critical
        for (int f = 0; f < 2; f++) {
            for (int k = 0; k < 3; k++) {
                c[f][k] += lc[f][k];
            }
            for (int k = 0; k < 2; k++) {
                for (int e = 0; e < 64; e++) {
                    hist[f][k][e] += lh[f][k][e];
                }
            }
        }
    }
    const char* nm[2] = {"sin", "cos"};
    for (int f = 0; f < 2; f++) {
        printf("%s, every finite float x (4278190080), against the GameCube (float)%s((double)x):\n", nm[f], nm[f]);
        printf("  newlib %sf differs:            %llu (%.4f%%)\n", nm[f], (unsigned long long)c[f][0],
               100.0 * c[f][0] / 4278190080.0);
        printf("  strict fdlibm (float) differs: %llu\n", (unsigned long long)c[f][1]);
        printf("  strict fdlibm double differs:  %llu (%.4f%%)\n", (unsigned long long)c[f][2],
               100.0 * c[f][2] / 4278190080.0);
        for (int k = 0; k < 2; k++) {
            printf("  %s by binary exponent of x:", k ? "strict" : "newlib");
            for (int e = 0; e < 64; e++) {
                if (hist[f][k][e]) {
                    printf(" %s2^%d:%llu", e == 0 ? "<=" : (e == 63 ? ">=" : ""), e - 32,
                           (unsigned long long)hist[f][k][e]);
                }
            }
            printf("\n");
        }
    }
}

int main(int argc, char** argv) {
    newlib_sincosf_init();
    const char* m = argc > 1 ? argv[1] : "compare";
    if (!strcmp(m, "fma")) {
        return test_fma();
    }
    if (!strcmp(m, "xcheck")) {
        cmp_double("sin transcription vs GCC-fused MSL C", gcm_sin, fu_sin);
        cmp_double("cos transcription vs GCC-fused MSL C", gcm_cos, fu_cos);
        return 0;
    }
    if (!strcmp(m, "soft")) {
        cmp_double("sin C99 fma vs software fma", gcm_sin, gcs_sin);
        cmp_double("cos C99 fma vs software fma", gcm_cos, gcs_cos);
        return 0;
    }
    if (!strcmp(m, "strict")) {
        cmp_double("sin GameCube vs strict fdlibm", gcm_sin, msl_sin);
        cmp_double("cos GameCube vs strict fdlibm", gcm_cos, msl_cos);
        return 0;
    }
    compare();
    (void)gc_sinf_ref;
    return 0;
}
