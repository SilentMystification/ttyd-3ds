/* Host test of port3ds/gcmath/gc_sincosf.c. Build: run_gcref.sh.
 *   gcsincos exhaustive   every one of the 2^32 inputs: gc_sinf, gc_cosf, gc_sincosf against the GameCube
 *                         reference (float)gcm_sin((double)x) (gc_fdlibm.c with C99 fma); slow-path count
 *   gcsincos timing       ns per call: gc_sinf/gc_cosf/gc_sincosf, newlib sinf (transliteration), strict
 *                         fdlibm (float)sin((double)x), the GameCube reference (C99 fma, i.e. hardware FMA)
 * The library is built with GCS_STATS (slow-path counter); build a second copy with -DGCS_ERR_SHIFT=1 to show
 * the error bounds have room (run_gcref.sh does: gcsincos_tight). */
#include <math.h>
#include <omp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gc_sincosf.h"
#include "newlib_sincosf.h"

double gch_sin(double); /* reference: gc_fdlibm.c with C99 fma */
double gch_cos(double);
double msl_sin(double); /* strict fdlibm (MSL C, no fused operations) */
double msl_cos(double);
extern unsigned long long gcs_slow_calls;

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
static inline int same(float a, float b) { return fu(a) == fu(b) || (a != a && b != b); }

static int exhaustive(void) {
    uint64_t bad[4] = {0}, first[4] = {0};
    int have[4] = {0};
    gcs_slow_calls = 0;
#pragma omp parallel
    {
        uint64_t lb[4] = {0};
#pragma omp for schedule(dynamic, 1 << 16)
        for (int64_t i = 0; i < (1ll << 32); i++) {
            float x = uf((uint32_t)i);
            float rs = (float)gch_sin((double)x), rc = (float)gch_cos((double)x);
            float s = gc_sinf(x), c = gc_cosf(x), s2, c2;
            gc_sincosf(x, &s2, &c2);
            int ok[4] = {same(s, rs), same(c, rc), same(s2, rs), same(c2, rc)};
            for (int k = 0; k < 4; k++) {
                if (!ok[k]) {
                    lb[k]++;
#pragma omp critical
                    if (!have[k]) {
                        have[k] = 1;
                        first[k] = (uint64_t)i;
                    }
                }
            }
        }
#pragma omp critical
        for (int k = 0; k < 4; k++) {
            bad[k] += lb[k];
        }
    }
    const char* nm[4] = {"gc_sinf", "gc_cosf", "gc_sincosf sin", "gc_sincosf cos"};
    for (int k = 0; k < 4; k++) {
        printf("%s: %llu of 4294967296 differ from the GameCube", nm[k], (unsigned long long)bad[k]);
        if (have[k]) {
            float x = uf((uint32_t)first[k]);
            printf(" (first x=%a bits %08x: got %08x want %08x)", (double)x, (uint32_t)first[k],
                   fu(k == 0 ? gc_sinf(x) : gc_cosf(x)), fu(k == 0 || k == 2 ? (float)gch_sin(x) : (float)gch_cos(x)));
        }
        printf("\n");
    }
    printf("slow path calls: %llu over 4 x 2^32 results (%.2e per result)\n", gcs_slow_calls,
           gcs_slow_calls / (4.0 * 4294967296.0));
    return (bad[0] | bad[1] | bad[2] | bad[3]) != 0;
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

#define NT 4096
static float xs[NT];

typedef float (*FFn)(float);
static float f_newlib_sin(float x) { return newlib_sinf(x); }
static float f_newlib_cos(float x) { return newlib_cosf(x); }
static float f_strict_sin(float x) { return (float)msl_sin((double)x); }
static float f_strict_cos(float x) { return (float)msl_cos((double)x); }
static float f_gcref_sin(float x) { return (float)gch_sin((double)x); }
static float f_gc_sincos(float x) {
    float s, c;
    gc_sincosf(x, &s, &c);
    return s + c;
}

static void bench(const char* name, FFn f, int div) {
    volatile float sink;
    float acc = 0;
    double best = 1e9;
    for (int rep = 0; rep < 5; rep++) {
        double t0 = now();
        for (int it = 0; it < 2000; it++) {
            for (int i = 0; i < NT; i++) {
                acc += f(xs[i]);
            }
        }
        double t = (now() - t0) / (2000.0 * NT) * 1e9;
        if (t < best) {
            best = t;
        }
    }
    sink = acc;
    (void)sink;
    printf("  %-34s %6.1f ns/call%s\n", name, best, div ? " (both results)" : "");
}

static int timing(void) {
    /* game-like angles: radians in [-2pi, 2pi] */
    uint64_t s = 12345;
    for (int i = 0; i < NT; i++) {
        s = s * 6364136223846793005ull + 1442695040888963407ull;
        xs[i] = (float)(((double)(s >> 11) / 9007199254740992.0) * 4.0 * 3.14159265358979 - 2.0 * 3.14159265358979);
    }
    printf("host, one thread, angles in [-2pi, 2pi]:\n");
    bench("gc_sinf", gc_sinf, 0);
    bench("gc_cosf", gc_cosf, 0);
    bench("gc_sincosf", f_gc_sincos, 1);
    bench("newlib sinf (transliteration)", f_newlib_sin, 0);
    bench("newlib cosf (transliteration)", f_newlib_cos, 0);
    bench("strict fdlibm (float)sin(double)", f_strict_sin, 0);
    bench("strict fdlibm (float)cos(double)", f_strict_cos, 0);
    bench("GameCube reference (hw fma) sin", f_gcref_sin, 0);
    return 0;
}

int main(int argc, char** argv) {
    newlib_sincosf_init();
    const char* m = argc > 1 ? argv[1] : "exhaustive";
    if (!strcmp(m, "timing")) {
        return timing();
    }
    if (!strcmp(m, "sample")) { /* quick: 20M angles in [-2pi, 2pi] and 20M random bit patterns */
        uint64_t s = 99, bad = 0;
        gcs_slow_calls = 0;
        for (int i = 0; i < 40000000; i++) {
            s = s * 6364136223846793005ull + 1442695040888963407ull;
            float x = i & 1 ? uf((uint32_t)(s >> 32))
                            : (float)(((double)(s >> 11) / 9007199254740992.0) * 12.566370614359172 - 6.283185307179586);
            float a = gc_sinf(x), b = (float)gch_sin((double)x), c = gc_cosf(x), d = (float)gch_cos((double)x);
            if (!same(a, b) || !same(c, d)) {
                if (bad++ < 8) {
                    printf("x=%a (%08x): sin %08x want %08x, cos %08x want %08x\n", (double)x, fu(x), fu(a), fu(b),
                           fu(c), fu(d));
                }
            }
        }
        printf("sample: %llu bad of 80M results, slow calls %llu\n", (unsigned long long)bad, gcs_slow_calls);
        return 0;
    }
    return exhaustive();
}
