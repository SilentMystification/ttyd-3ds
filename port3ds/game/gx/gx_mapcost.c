/* Map draw cost timers (port3ds/mapcost.h; Debug mode only, no switch; logged with gxthreadstats=N).
 * Lap timing inside the map draw callbacks of src/driver/mapdrv.c: see the header. Game thread only. */
#include <stdlib.h>
#include <string.h>

#include "gx_internal.h"
#include "plat/plat.h"
#include "port3ds/mapcost.h"

#undef mc_on
int mc_on;
int mc_act;
int mc_rl;
uint64_t mc_last;
uint64_t mc_tk[MC_N];
uint32_t mc_n[MC_N], mc_x[MCX_N];
uint32_t mc_pend_set, mc_pend_list;
uint64_t mc_md_tk;
uint32_t mc_md_n, mc_md_walk, mc_md_q;
static u32 s_mc_s[MC_N], s_mc_l[MC_N], s_mc_d[MC_N];
static u32 s_mc_d0;
static u64 s_mc_cal; /* ticks one lap costs (measured at init) */

static const char* const k_mc_names[MC_N] = {
    "glue (callback + between objects)", "group blend/z setters", "matrices (concat + loads)", "cull + fog",
    "nmap lookup", "nmap build (first draw)", "native: gx_ret_ctx", "part: texmtx + last-stage blend",
    "lit: mapSetLight + key", "native: light objects", "native: apply deltas", "native: classes", "native: mesh draw",
    "native: ctx_after + count", "GX fallback: display-list part", "GX fallback: lit part", "GX fallback: rebake",
    "nmap verify", "object without nmap record", "tail (depth bias, tev reset)", "sync + bbox (_off)",
    "mesh: preamble+check+prev close", "mesh: bat_open checks", "mesh: batch_begin returned (light/const rows, cull)", "mesh: batch_begin: ensure_state", "mesh: batch_begin: vsh_state", "mesh: batch_begin: route", "mesh: close to chunk draw",
    "mesh: gx_draw_batch_end", "mesh: close rest + return", "mesh: batch_begin: light block", "mesh: batch_begin: uniform block", "calibration"};

__attribute__((noinline)) void mc_lap_slow(int b) {
    u64 t = plat_ticks();
    u32 d = gx_draws_total();
    mc_tk[b] += t - mc_last;
    mc_n[b]++;
    s_mc_s[b] += mc_pend_set;
    s_mc_l[b] += mc_pend_list;
    s_mc_d[b] += d - s_mc_d0;
    mc_pend_set = mc_pend_list = 0;
    s_mc_d0 = d;
    mc_last = plat_ticks(); /* the next interval starts after this lap's own work */
}

void mc_begin_slow(void) {
    mc_act = 1;
    mc_x[MCX_CB]++;
    mc_pend_set = mc_pend_list = 0;
    s_mc_d0 = gx_draws_total();
    mc_last = plat_ticks();
}

void mc_init(void) {
#ifndef TTYD_RETAIL
    if (!plat_debug() || plat_switch_int("gxthreadstats", plat_switch_int("gxstats", 0)) <= 0) {
        return;
    }
    mc_on = 1;
    /* the lap's own cost: 2000 laps back to back */
    mc_act = 1;
    mc_last = plat_ticks();
    s_mc_d0 = gx_draws_total();
    mc_tk[MC_DUMMY] = 0;
    for (int i = 0; i < 2000; i++) {
        mc_lap_slow(MC_DUMMY);
    }
    /* what an empty interval charges: the lap restarts its clock after its own work, so only the part of a lap before its
     * tick read is left in each interval (the bias every bucket's lap carries) */
    s_mc_cal = mc_tk[MC_DUMMY] / 2000u;
    mc_act = 0;
    memset(mc_tk, 0, sizeof(mc_tk));
    memset(mc_n, 0, sizeof(mc_n));
    memset(s_mc_d, 0, sizeof(s_mc_d));
    PLOG_I("mapcost: map draw timers on, one lap costs %lu ticks (%lu ns)", (unsigned long)s_mc_cal,
           (unsigned long)(s_mc_cal * 1000000000ull / PLAT_TICKS_PER_SEC));
#endif
}

/* microseconds * 100, per f, of a tick sum */
static u64 us100(u64 ticks, u32 f) { return ticks * 100000000ull / PLAT_TICKS_PER_SEC / f; }
#define MS_FMT "%lu.%03lu"
#define MS_ARG(v) (unsigned long)((v) / 100000), (unsigned long)((v) / 100 % 1000)

void mc_log(u32 f) {
    if (!mc_on || f == 0) {
        return;
    }
    u64 sum = 0, sum_net = 0, laps = 0;
    PLOG_I("mapcost %lu frames, per frame: callbacks %lu objects %lu parts %lu matrix loads %lu (one lap %lu ticks)",
           (unsigned long)f, (unsigned long)(mc_x[MCX_CB] / f), (unsigned long)(mc_x[MCX_OBJ] / f),
           (unsigned long)(mc_x[MCX_PARTS] / f), (unsigned long)(mc_x[MCX_MTXLOAD] / f), (unsigned long)s_mc_cal);
    for (int b = 0; b < MC_DUMMY; b++) {
        u64 cost = (u64)mc_n[b] * s_mc_cal;
        u64 net = mc_tk[b] > cost ? mc_tk[b] - cost : 0;
        sum += mc_tk[b];
        sum_net += net;
        laps += mc_n[b];
        if (mc_n[b] == 0) {
            continue;
        }
        u64 per = us100(net, mc_n[b]);
        PLOG_I("mapcost b%02d %-34s ms/frame raw " MS_FMT " net " MS_FMT " | laps %lu setters %lu list calls %lu draws %lu "
               "| net us/lap %lu.%02lu",
               b, k_mc_names[b], MS_ARG(us100(mc_tk[b], f)), MS_ARG(us100(net, f)), (unsigned long)(mc_n[b] / f),
               (unsigned long)(s_mc_s[b] / f), (unsigned long)(s_mc_l[b] / f), (unsigned long)(s_mc_d[b] / f),
               (unsigned long)(per / 100), (unsigned long)(per % 100));
    }
    PLOG_I("mapcost sum of buckets per frame: raw " MS_FMT " ms, net " MS_FMT " ms (%lu laps, lap cost " MS_FMT " ms)",
           MS_ARG(us100(sum, f)), MS_ARG(us100(sum_net, f)), (unsigned long)(laps / f), MS_ARG(us100(sum - sum_net, f)));
    PLOG_I("mapcost mapDisp (queue + cull, outside the callbacks) per frame: " MS_FMT " ms, calls %lu, objects walked %lu, "
           "dispEntry calls %lu",
           MS_ARG(us100(mc_md_tk, f)), (unsigned long)(mc_md_n / f), (unsigned long)(mc_md_walk / f),
           (unsigned long)(mc_md_q / f));
    memset(mc_tk, 0, sizeof(mc_tk));
    memset(mc_n, 0, sizeof(mc_n));
    memset(mc_x, 0, sizeof(mc_x));
    memset(s_mc_s, 0, sizeof(s_mc_s));
    memset(s_mc_l, 0, sizeof(s_mc_l));
    memset(s_mc_d, 0, sizeof(s_mc_d));
    mc_md_tk = 0;
    mc_md_n = mc_md_walk = mc_md_q = 0;
}
