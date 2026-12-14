/* libm call counter (Debug mode only; docs/archive/PORT_3DS_SINCOS.md, "Calls per frame").
 *
 * The linker sends the game's calls of the libm entries below here (--wrap=..., non-retail builds only;
 * CMakeLists.txt). Each wrapper counts the call and its call site while Debug mode is on, then calls the
 * library. plat_mathcount_frame() (game/vi.c, once per game frame) writes one line of calls per frame every
 * 300 frames, and the 16 busiest call sites of sin/cos/sinf/cosf and PSMTXRotRad (return addresses: tools addr2line them).
 * Counts are plain increments: two cores may lose an increment now and then (a statistic, not an exact
 * count). With Debug mode off each wrapper costs one load and one branch. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "plat/plat.h"

#ifndef TTYD_RETAIL
double __real_sin(double);
double __real_cos(double);
double __real_tan(double);
double __real_atan(double);
double __real_atan2(double, double);
double __real_acos(double);
double __real_asin(double);
double __real_hypot(double, double);
double __real_pow(double, double);
double __real_log(double);
double __real_sqrt(double);
float __real_sinf(float);
float __real_cosf(float);
float __real_tanf(float);
float __real_atan2f(float, float);
void __real_PSMTXRotRad(float (*m)[4], char axis, float rad);

enum { MC_SIN, MC_COS, MC_SINF, MC_COSF, MC_TAN, MC_TANF, MC_ATAN, MC_ATAN2, MC_ATAN2F, MC_ACOS, MC_ASIN,
       MC_HYPOT, MC_POW, MC_LOG, MC_SQRT, MC_ROTRAD, MC_COUNT };
static const char* const s_names[MC_COUNT] = {"sin", "cos", "sinf", "cosf", "tan", "tanf", "atan", "atan2",
                                              "atan2f", "acos", "asin", "hypot", "pow", "log", "sqrt",
                                              "MTXRotRad"};
static uint32_t s_calls[MC_COUNT];

/* Call sites of sin/cos/sinf/cosf: open addressing on the return address. */
#define SITE_SLOTS 1024u
static uint32_t s_site_ra[SITE_SLOTS];
static uint32_t s_site_n[SITE_SLOTS];
static uint8_t s_site_fn[SITE_SLOTS];

static inline void site(int fn, uint32_t ra) {
    uint32_t h = (ra >> 2) * 2654435761u >> 22; /* 10 bits */
    for (uint32_t i = 0; i < 16u; i++, h = (h + 1u) & (SITE_SLOTS - 1u)) {
        if (s_site_ra[h] == ra) {
            s_site_n[h]++;
            return;
        }
        if (s_site_ra[h] == 0u) {
            s_site_ra[h] = ra;
            s_site_fn[h] = (uint8_t)fn;
            s_site_n[h] = 1u;
            return;
        }
    }
}

#define COUNT(i) \
    do { \
        if (__builtin_expect(!plat_retail(), 1)) { \
            s_calls[i]++; \
        } \
    } while (0)
#define COUNT_SITE(i) \
    do { \
        if (__builtin_expect(!plat_retail(), 1)) { \
            s_calls[i]++; \
            site(i, (uint32_t)(uintptr_t)__builtin_return_address(0)); \
        } \
    } while (0)

double __wrap_sin(double x) { COUNT_SITE(MC_SIN); return __real_sin(x); }
double __wrap_cos(double x) { COUNT_SITE(MC_COS); return __real_cos(x); }
float __wrap_sinf(float x) { COUNT_SITE(MC_SINF); return __real_sinf(x); }
float __wrap_cosf(float x) { COUNT_SITE(MC_COSF); return __real_cosf(x); }
double __wrap_tan(double x) { COUNT(MC_TAN); return __real_tan(x); }
float __wrap_tanf(float x) { COUNT(MC_TANF); return __real_tanf(x); }
double __wrap_atan(double x) { COUNT(MC_ATAN); return __real_atan(x); }
double __wrap_atan2(double y, double x) { COUNT(MC_ATAN2); return __real_atan2(y, x); }
float __wrap_atan2f(float y, float x) { COUNT(MC_ATAN2F); return __real_atan2f(y, x); }
double __wrap_acos(double x) { COUNT(MC_ACOS); return __real_acos(x); }
double __wrap_asin(double x) { COUNT(MC_ASIN); return __real_asin(x); }
double __wrap_hypot(double x, double y) { COUNT(MC_HYPOT); return __real_hypot(x, y); }
double __wrap_pow(double x, double y) { COUNT(MC_POW); return __real_pow(x, y); }
double __wrap_log(double x) { COUNT(MC_LOG); return __real_log(x); }
double __wrap_sqrt(double x) { COUNT(MC_SQRT); return __real_sqrt(x); }
/* PSMTXRotRad (C_MTXRotRad) calls sinf and cosf once each: its call sites say which game code rotates */
void __wrap_PSMTXRotRad(float (*m)[4], char axis, float rad) {
    COUNT_SITE(MC_ROTRAD);
    __real_PSMTXRotRad(m, axis, rad);
}

#define REPORT_FRAMES 300u

void plat_mathcount_frame(const char* map) {
    static uint32_t s_frames;
    if (plat_retail()) {
        return;
    }
    if (++s_frames % REPORT_FRAMES != 0u) {
        return;
    }
    char line[400];
    int n = 0;
    for (int i = 0; i < MC_COUNT && n < (int)sizeof(line) - 32; i++) {
        uint32_t c = s_calls[i];
        if (c != 0u) {
            /* calls per frame with one decimal */
            uint32_t t = (c * 10u + REPORT_FRAMES / 2u) / REPORT_FRAMES;
            n += snprintf(line + n, sizeof(line) - (size_t)n, " %s %lu.%lu", s_names[i], (unsigned long)(t / 10u),
                          (unsigned long)(t % 10u));
        }
    }
    PLOG_I("mathcount: map %s frames %lu..%lu per frame:%s", map != NULL ? map : "-",
           (unsigned long)(s_frames - REPORT_FRAMES), (unsigned long)s_frames, line);
    /* the 16 busiest sites */
    for (int k = 0; k < 16; k++) {
        uint32_t best = 0u, bi = 0u;
        for (uint32_t i = 0; i < SITE_SLOTS; i++) {
            if (s_site_n[i] > best) {
                best = s_site_n[i];
                bi = i;
            }
        }
        if (best == 0u) {
            break;
        }
        uint32_t t = (best * 10u + REPORT_FRAMES / 2u) / REPORT_FRAMES;
        PLOG_I("mathcount: site %08lx %s %lu.%lu/frame", (unsigned long)s_site_ra[bi], s_names[s_site_fn[bi]],
               (unsigned long)(t / 10u), (unsigned long)(t % 10u));
        s_site_n[bi] = 0u;
    }
    memset(s_calls, 0, sizeof(s_calls));
    memset(s_site_ra, 0, sizeof(s_site_ra));
    memset(s_site_n, 0, sizeof(s_site_n));
}
#else
void plat_mathcount_frame(const char* map) { (void)map; }
#endif
