/* Core-0 profiler (Debug mode only, switch gameprof=N; port3ds/include/port3ds/gamepar.h, docs/PORT_3DS_SWITCHES.md).
 *
 * Hierarchical scopes on the game thread. A scope is entered and left through port_gp_begin / port_gp_end; every enter
 * and leave is one "charge": one read of the ARM11 counters (CCNT and two events, ctrdk lean read: one SVC with the
 * backdoor, three with the SVC backend; no svcGetSystemTick, the cycle counter is the clock) and the difference to the
 * previous read goes to the scope on top of the stack. So a scope's time is EXCLUSIVE (the children have their own
 * rows). The cost of one charge (read plus bookkeeping, measured at start on an empty scope) is taken off every charge.
 * Cycles become us with the window's own ratio (CCNT cycles over wall ticks), so a clock change shows nowhere.
 *
 * Budget: a frame takes at most gameprofmax (default 3000) charges. Level-1 scopes (the marioStMain slots, camDraw, the
 * frame-end calls) are always taken; dispDraw callbacks (class 2), GT2 sites (class 3) and the sub-scopes (class 4)
 * have a share of the budget (55%, 25%, 100%) and are dropped beyond it (their time stays in the parent); the dropped
 * counts are in the header line. A callback takes 2 charges: a frame with 200 callbacks needs 400 of the 1650 (the old
 * default of 300 dropped 130 callbacks per frame in gor_01).
 *
 * Sub-scopes (port3ds/gpsub.h): regions inside the callbacks (one anim node, one map object, one shadowDisp call) with
 * GPL(id) marks that end a segment; one read per mark. Off unless gameprofsub=N (N>=1) is given; it takes every Nth anim/map region only and scales the
 * sub rows by N at the log (the callback row gets the unsampled share back).
 *
 * Without the counters (Azahar, or pmu=N on) the clock is svcGetSystemTick and the events read 0.
 * Log (every N frames): one header line, one line per scope (largest first), a total line. See the formats below. */
#include <stdio.h>
#include <string.h>

#include "plat/plat.h"
#include "plat/pmu.h"
#include "port3ds/gamepar.h"
#include "port3ds/mapcost.h"

#ifdef TTYD_RETAIL
int port_gp_on; /* retail build: never probed, every hook is a dead branch */
int port_gp_probe(void) { return 0; }
int port_gp_begin(int id, int cls) { (void)id; (void)cls; return 0; }
int port_gp_cb_begin(const void* callback) { (void)callback; return 0; }
void port_gp_end(void) {}
void port_gp_wait(int why, u64 ticks) { (void)why; (void)ticks; }
void port_gp_frame(void) {}
int port_gp_sub;
int port_gp_rl;
int port_gp_sub_begin(int kind) { (void)kind; return 0; }
void port_gp_sub_end(void) {}
void port_gp_sub_lap(int id) { (void)id; }
int port_gp_sub_open(int id) { (void)id; return 0; }
#else

_Static_assert((int)MC_N <= (int)GPS_M_CULL, "mapcost buckets overlap the gameprof sub ids");
_Static_assert(GP_N < 256, "gameprof scope ids are u8");

#define GP_DEPTH 24
#define GP_TOP 56 /* rows per log */

int port_gp_on = -1;
/* " hwb=TAG" (the console session's run tag, switch hwb=) or empty. The RAM log is a 128 KB ring: a gor_01 run pushes the
 * boot line out before the PC's first fetch, and the session then found no start. Every window header carries the tag, so
 * any window in the ring proves the new boot (session.py tag_line_rx). */
static char s_hwb[72];

typedef struct {
    s64 c;     /* cycles x 1000 (the charge cost is a fraction of a cycle) */
    s64 e0, e1; /* events x 1000 */
    s64 sc, se0, se1; /* a callback row: what the sub-scopes (regions) took out of it, x1000 (the sampling correction) */
    u32 calls;
    u8 par;    /* the scope it was first entered from */
    u8 kind;   /* a callback row: the kind of its sub-scope regions (1 anim, 2 map, 3 shadow) */
} Acc;

static Acc s_acc[GP_N];
static u8 s_stk[GP_DEPTH];
static u32 s_sp = 1;
static u32 s_prev[3];
static int s_pmu;
static const char *s_ev0 = "-", *s_ev1 = "-";
static s64 s_cal[3];      /* cycles, event 0, event 1 of one charge, x 1000 */
static u32 s_read_cyc;    /* cycles of one plain read, x1 */
static u32 s_read_ns;     /* ns of one plain read (wall) */
static u32 s_every, s_win;
static u32 s_cap_total = 3000, s_cap2, s_cap3, s_cap4;
static u32 s_fr_reads, s_fr_r2, s_fr_r3, s_fr_r4;
static u64 s_reads_win, s_drop2, s_drop3, s_drop4, s_dropdepth;
int port_gp_sub;
int port_gp_rl;
static u32 s_sub_n = 1, s_sub_rng = 12345u;
static s64 s_lc, s_le0, s_le1; /* the last charge, x1000 (after the charge cost) */
static s64 s_pc, s_pe0, s_pe1;  /* charged to the callback by a nested scope's start inside a region, still to be labelled */
static u64 s_sub_regions, s_sub_taken;
static u32 s_reads_max;
static u64 s_raw_cyc, s_win_t0;
static u32 s_cpus_x1000 = 804000; /* cycles per us x 1000 (the last window's; the first guess N3DS) */
static __thread char s_tl_mark;
static const void* s_tl_game;

static const void* s_cbkey[GP_NCB];

static inline void rd(u32 v[3]) {
    if (s_pmu) {
        if (!plat_pmu_prof_read(v)) {
            v[1] = v[2] = 0;
        }
    } else {
        v[0] = (u32)plat_ticks();
        v[1] = v[2] = 0;
    }
}

static __attribute__((noinline)) void charge(void) {
    u32 v[3];
    rd(v);
    const u32 dc = v[0] - s_prev[0], d0 = v[1] - s_prev[1], d1 = v[2] - s_prev[2];
    s_prev[0] = v[0];
    s_prev[1] = v[1];
    s_prev[2] = v[2];
    s_fr_reads++;
    s_raw_cyc += dc;
    s_lc = (s64)dc * 1000 - s_cal[0];
    s_le0 = (s64)d0 * 1000 - s_cal[1];
    s_le1 = (s64)d1 * 1000 - s_cal[2];
    u32 t = s_sp - 1u;
    Acc* a = &s_acc[s_stk[t]];
    a->c += s_lc;
    a->e0 += s_le0;
    a->e1 += s_le1;
    if (s_stk[t] >= GP_SUB) { /* a nested sub-scope: its time is also counted on the callback it sits in */
        while (t > 1u && s_stk[t] >= GP_SUB) {
            t--;
        }
        Acc* r = &s_acc[s_stk[t]];
        r->sc += s_lc;
        r->se0 += s_le0;
        r->se1 += s_le1;
    }
}

static __attribute__((noinline)) int push(int id) {
    const int nest = port_gp_sub && id >= GP_SUB && s_stk[s_sp - 1u] < GP_SUB;
    charge();
    if (nest) { /* inside a region: the segment up to here belongs to the next mark, not to the callback */
        s_pc += s_lc;
        s_pe0 += s_le0;
        s_pe1 += s_le1;
    }
    s_acc[id].calls++;
    if (s_acc[id].par == 0) {
        s_acc[id].par = s_stk[s_sp - 1u];
    }
    s_stk[s_sp++] = (u8)id;
    return 1;
}

int port_gp_begin(int id, int cls) {
    if ((const void*)&s_tl_mark != s_tl_game) {
        return 0; /* another thread (a job worker): the scope stack is the game thread's */
    }
    if (s_sp >= GP_DEPTH) {
        s_dropdepth++;
        return 0;
    }
    if (cls == 2) {
        if (s_fr_r2 >= s_cap2) {
            s_drop2++;
            return 0;
        }
        s_fr_r2 += 2;
    } else if (cls == 3) {
        if (s_fr_r3 >= s_cap3) {
            s_drop3++;
            return 0;
        }
        s_fr_r3 += 2;
    } else if (cls == 4) {
        if (s_fr_r4 >= s_cap4) {
            s_drop4++;
            return 0;
        }
        s_fr_r4 += 2;
    }
    return push(id);
}

int port_gp_cb_begin(const void* callback) {
    const u32 a = (u32)(uintptr_t)callback;
    u32 i = ((a >> 2) ^ (a >> 9)) & (GP_NCB - 1u);
    for (u32 n = 0; n < GP_NCB; n++, i = (i + 1u) & (GP_NCB - 1u)) {
        if (s_cbkey[i] == callback) {
            return port_gp_begin(GP_CB + (int)i, 2);
        }
        if (s_cbkey[i] == NULL) {
            if ((const void*)&s_tl_mark != s_tl_game) {
                return 0;
            }
            s_cbkey[i] = callback;
            return port_gp_begin(GP_CB + (int)i, 2);
        }
    }
    return port_gp_begin(GP_CBOVF, 2);
}

void port_gp_end(void) {
    charge();
    if (s_sp > 1u) {
        s_sp--;
    }
}

void port_gp_wait(int why, u64 ticks) {
    if ((const void*)&s_tl_mark != s_tl_game || (unsigned)why >= GP_NFENCE) {
        return;
    }
    charge(); /* the wait is in the top scope's segment: move it */
    const s64 w = (s64)((ticks * s_cpus_x1000 * 1000u) / 268112u); /* ticks -> cycles x 1000 */
    Acc* top = &s_acc[s_stk[s_sp - 1u]];
    Acc* f = &s_acc[GP_FENCE + why];
    top->c -= w;
    f->c += w;
    f->calls++;
    if (f->par == 0) {
        f->par = s_stk[s_sp - 1u];
    }
}

/* ---- sub-scope regions (gpsub.h) ---- */
int port_gp_sub_begin(int kind) {
    if (s_sub_n == 0u || (const void*)&s_tl_mark != s_tl_game || port_gp_sub != 0) {
        return 0;
    }
    s_sub_regions++;
    if (kind != 3 && s_sub_n > 1u) {
        s_sub_rng = s_sub_rng * 1664525u + 1013904223u;
        if (((s_sub_rng >> 16) % s_sub_n) != 0u) {
            return 0;
        }
    }
    if (s_fr_r4 + 40u > s_cap4) {
        s_drop4++;
        return 0;
    }
    if (s_sp >= GP_DEPTH) {
        return 0;
    }
    charge(); /* what ran before the region is the callback's */
    s_pc = s_pe0 = s_pe1 = 0;
    s_fr_r4++;
    s_sub_taken++;
    s_acc[s_stk[s_sp - 1u]].kind = (u8)kind;
    port_gp_sub = kind;
    return 1;
}

void port_gp_sub_end(void) {
    if (port_gp_sub == 0 || (const void*)&s_tl_mark != s_tl_game) {
        return;
    }
    charge(); /* the rest after the last mark stays with the callback */
    s_fr_r4++;
    port_gp_sub = 0;
}

void port_gp_sub_lap(int id) {
    if ((const void*)&s_tl_mark != s_tl_game || (unsigned)id >= GPS_NSLOT) {
        return;
    }
    charge();
    s_fr_r4++;
    const u32 top = s_stk[s_sp - 1u];
    if (top >= GP_SUB) {
        return; /* inside a nested scope: not a mark of the region */
    }
    const s64 c = s_lc + s_pc, e0 = s_le0 + s_pe0, e1 = s_le1 + s_pe1;
    s_pc = s_pe0 = s_pe1 = 0;
    Acc* r = &s_acc[top];
    r->c -= c;
    r->e0 -= e0;
    r->e1 -= e1;
    r->sc += c;
    r->se0 += e0;
    r->se1 += e1;
    Acc* a = &s_acc[GP_SUB + id];
    a->c += c;
    a->e0 += e0;
    a->e1 += e1;
    a->calls++;
    if (a->par == 0) {
        a->par = (u8)top;
    }
}

int port_gp_sub_open(int id) {
    if (port_gp_sub != 1 && port_gp_sub != 2) {
        return 0;
    }
    return port_gp_begin(GP_SUB + id, 4);
}

static void clear(void) {
    memset(s_acc, 0, sizeof(s_acc));
    s_raw_cyc = 0;
    s_win = 0;
    s_drop2 = s_drop3 = s_drop4 = s_dropdepth = 0;
    s_sub_regions = s_sub_taken = 0;
    s_reads_win = 0;
    s_reads_max = 0;
}

static void calibrate(void) {
    u32 v[3];
    /* one plain read, in cycles and in wall time */
    const u64 t0 = plat_ticks();
    rd(v);
    const u32 c0 = v[0];
    for (int i = 0; i < 1000; i++) {
        rd(v);
    }
    const u32 c1 = v[0];
    const u64 t1 = plat_ticks();
    s_read_cyc = (c1 - c0) / 1000u;
    s_read_ns = (u32)((t1 - t0) * 1000u / (PLAT_TICKS_PER_SEC / 1000000u) / 1000u);
    /* one charge: an empty scope pair, the segment each leave charges to the scope */
    s_cal[0] = s_cal[1] = s_cal[2] = 0;
    s_sp = 1;
    s_stk[0] = GP_ROOT;
    clear();
    rd(s_prev);
    for (int i = 0; i < 500; i++) {
        push(GP_CAL);
        port_gp_end();
    }
    s_cal[0] = s_acc[GP_CAL].c / 500;
    s_cal[1] = s_acc[GP_CAL].e0 / 500;
    s_cal[2] = s_acc[GP_CAL].e1 / 500;
    clear();
    memset(s_acc, 0, sizeof(s_acc)); /* (also the calls and parents) */
    s_sp = 1;
}

int port_gp_probe(void) {
    const int n = plat_debug() ? plat_switch_int("gameprof", 0) : 0;
    if (n <= 0) {
        port_gp_on = 0;
        return 0;
    }
    s_every = (u32)n;
    int mx = plat_switch_int("gameprofmax", 3000);
    s_cap_total = mx < 20 ? 20u : (u32)mx;
    s_cap2 = s_cap_total * 55u / 100u;
    s_cap3 = s_cap_total * 25u / 100u;
    s_cap4 = s_cap_total;
    {
        int sn = plat_switch_int("gameprofsub", 0); /* 0: no sub-scopes (the default: the callback rows stay as before) */
        s_sub_n = sn < 0 ? 0u : (sn > 64 ? 64u : (u32)sn);
    }
    s_tl_game = (const void*)&s_tl_mark;
    if (plat_switch_value("hwb", s_hwb + 5, sizeof(s_hwb) - 5) && s_hwb[5] != '\0') {
        memcpy(s_hwb, " hwb=", 5);
    } else {
        s_hwb[0] = '\0';
    }
    PLOG_I("[GAMEPROF] probe: counters next (gameprofev), then the calibration");
    s_pmu = plat_pmu_prof_open("gameprofev", &s_ev0, &s_ev1);
    if (!s_pmu) {
        s_ev0 = s_ev1 = "-";
    }
    s_cpus_x1000 = s_pmu ? (plat_is_new3ds() ? 804000u : 268000u) : 268112u;
    calibrate();
    s_win_t0 = plat_ticks();
    rd(s_prev);
    s_fr_reads = s_fr_r2 = s_fr_r3 = s_fr_r4 = 0;
    PLOG_I("[GAMEPROF] on: log every %lu frames, %s [%s %s], one read %lu cyc %lu ns, one charge %ld.%03ld cyc %ld.%03ld/%ld.%03ld events, max %lu charges/frame, sub-scopes (gameprofsub): %s %lu",
           (unsigned long)s_every, s_pmu ? "ARM11 counters" : "svcGetSystemTick (no counters)", s_ev0, s_ev1,
           (unsigned long)s_read_cyc, (unsigned long)s_read_ns, (long)(s_cal[0] / 1000), (long)(s_cal[0] % 1000),
           (long)(s_cal[1] / 1000), (long)(s_cal[1] % 1000), (long)(s_cal[2] / 1000), (long)(s_cal[2] % 1000),
           (unsigned long)s_cap_total, s_sub_n ? "sample every" : "off, value", (unsigned long)s_sub_n);
    port_gp_on = 1;
    return 1;
}

static const char* name_of(int id, char* buf, size_t n) {
    if (id < GT_NSLOT) {
        return port_gt_name[id];
    }
    if (id >= GP_SUB) {
        static const char* const mcn[GPS_MCN] = {"m.glue", "m.groupset", "m.mtx", "m.cullfog", "m.lookup", "m.build", "m.ctx", "m.psetup", "m.lightsel",
                                                 "m.n_light", "m.n_apply", "m.n_class", "m.n_mesh", "m.n_after", "m.gx_dl", "m.gx_lit", "m.rebake",
                                                 "m.verify", "m.old", "m.tail", "m.sync", "m.b_prev", "m.b_chk", "m.b_begin", "m.bb_ens", "m.bb_vsh",
                                                 "m.bb_route", "m.b_chunk", "m.b_end", "m.b_rest", "m.bb_light", "m.bb_const", "m.dummy", "m.cull", "m.texmtx"};
        static const char* const sn[GPS_NSLOT - GPS_MCN] = {"a.node", "a.dispcb", "a.mtx", "a.mtxload", "a.setup", "a.light", "a.tex", "a.blend", "a.tev",
                                                            "a.paper", "a.layout", "a.draw", "s.poly", "s.setup", "s.cyl", "s.tex", "s.coll", "s.proj",
                                                            "s.begin", "s.end", "x.stateev"};
        const int k = id - GP_SUB;
        const char* nm = k < GPS_MCN ? mcn[k] : sn[k - GPS_MCN];
        return nm != NULL ? nm : "m.?";
    }
    switch (id) {
        case GP_BEFORE: return "DEMOBeforeRender";
        case GP_DONE: return "DEMODoneRender";
        case GP_ROOT: return "(root)";
        case GP_CAL: return "(cal)";
        case GP_CBOVF: return "cb@overflow";
        default: break;
    }
    if (id >= GP_L2 && id < GP_FENCE) {
        return port_gt_name2[id - GP_L2];
    }
    if (id >= GP_FENCE && id < GP_CB) {
        static const char* const fn[GP_NFENCE] = {"wait:sync", "wait:drawdone", "wait:readback", "wait:release",
                                                   "wait:full", "wait:verify", "wait:6", "wait:7"};
        return fn[id - GP_FENCE];
    }
    snprintf(buf, n, "cb@%08lx", (unsigned long)(uintptr_t)s_cbkey[id - GP_CB] & ~1ul);
    return buf;
}

/* Sampling: the sub rows of a region kind are scaled by N; the callback takes the unsampled share of what the regions took. */
static void sub_scale(void) {
    if (s_sub_n <= 1u) {
        return;
    }
    const s64 n = (s64)s_sub_n;
    for (int i = 0; i < GP_SUB; i++) {
        Acc* r = &s_acc[i];
        if (r->sc != 0 && r->kind != 3) {
            r->c -= (n - 1) * r->sc;
            r->e0 -= (n - 1) * r->se0;
            r->e1 -= (n - 1) * r->se1;
        }
    }
    for (int i = GP_SUB; i < GP_N; i++) {
        const int k = i - GP_SUB;
        if (k >= GPS_S_POLY && k <= GPS_S_END) {
            continue; /* shadow regions are all taken */
        }
        s_acc[i].c *= n;
        s_acc[i].e0 *= n;
        s_acc[i].e1 *= n;
        s_acc[i].calls *= (u32)n;
    }
}

static void log_window(void) {
    sub_scale();
    const u32 f = s_win ? s_win : 1u;
    const u64 wall = plat_ticks() - s_win_t0;
    const u64 wall_us = wall / (PLAT_TICKS_PER_SEC / 1000000u);
    if (wall_us != 0 && s_raw_cyc != 0) {
        s_cpus_x1000 = (u32)(s_raw_cyc * 1000u / wall_us);
    }
    const u32 cpus = s_cpus_x1000 ? s_cpus_x1000 : 1u;
    s64 tot = 0;
    for (int i = 0; i < GP_N; i++) {
        tot += s_acc[i].c > 0 ? s_acc[i].c : 0;
    }
    if (tot <= 0) {
        tot = 1;
    }
    PLOG_I("[GAMEPROF] %lu frames: frame %lu us, %lu.%03lu cycles/us, %lu charges/frame (max %lu), dropped/frame cb %lu gt2 %lu sub %lu depth %lu, sub regions/frame %lu taken %lu [%s %s]%s",
           (unsigned long)f, (unsigned long)(wall_us / f), (unsigned long)(cpus / 1000u), (unsigned long)(cpus % 1000u),
           (unsigned long)(s_reads_win / f), (unsigned long)s_reads_max, (unsigned long)(s_drop2 / f),
           (unsigned long)(s_drop3 / f), (unsigned long)(s_drop4 / f), (unsigned long)(s_dropdepth / f),
           (unsigned long)(s_sub_regions / f), (unsigned long)(s_sub_taken / f), s_ev0, s_ev1, s_hwb);
    u8 done[GP_N];
    memset(done, 0, sizeof(done));
    s64 shown = 0;
    for (int row = 0; row < GP_TOP; row++) {
        int best = -1;
        for (int i = 0; i < GP_N; i++) {
            if (!done[i] && s_acc[i].calls != 0 && (best < 0 || s_acc[i].c > s_acc[best].c)) {
                best = i;
            }
        }
        if (best < 0 || s_acc[best].c <= 0) {
            break;
        }
        done[best] = 1;
        const Acc* a = &s_acc[best];
        char nb[24], pb[24];
        const u64 us = (u64)a->c / cpus; /* x1000 / x1000: us over the window */
        const u64 cm = (u64)a->c;       /* cycles x1000 */
        const u64 e0 = a->e0 > 0 ? (u64)a->e0 : 0, e1 = a->e1 > 0 ? (u64)a->e1 : 0;
        const u32 r0 = cm ? (u32)(e0 * 10000u / cm) : 0; /* events per Kcycle x 10 */
        const u32 r1 = cm ? (u32)(e1 * 10000u / cm) : 0;
        const u32 permille = (u32)((u64)a->c * 1000u / (u64)tot);
        shown += a->c;
        PLOG_I("[GAMEPROF]  %-18s us %5lu calls %5lu us/call %5lu share %2lu.%lu%% Kcyc %6lu %s %6lu (%lu.%lu/Kcyc) %s %6lu (%lu.%lu/Kcyc) in %s",
               name_of(best, nb, sizeof(nb)), (unsigned long)(us / f), (unsigned long)((a->calls + f / 2u) / f),
               (unsigned long)(a->calls ? us / a->calls : 0), (unsigned long)(permille / 10u), (unsigned long)(permille % 10u),
               (unsigned long)(cm / 1000u / f / 1000u), s_ev0, (unsigned long)(e0 / 1000u / f), (unsigned long)(r0 / 10u),
               (unsigned long)(r0 % 10u), s_ev1, (unsigned long)(e1 / 1000u / f), (unsigned long)(r1 / 10u),
               (unsigned long)(r1 % 10u), a->par ? name_of(a->par, pb, sizeof(pb)) : "-");
    }
    PLOG_I("[GAMEPROF] rows cover %lu us of %lu us/frame (rest below the row limit)", (unsigned long)((u64)shown / cpus / f),
           (unsigned long)((u64)tot / cpus / f));
}

void port_gp_frame(void) {
    if ((const void*)&s_tl_mark != s_tl_game) {
        return;
    }
    charge(); /* the frame's last segment, to the scope that is open at the hook */
    s_reads_win += s_fr_reads;
    if (s_fr_reads > s_reads_max) {
        s_reads_max = s_fr_reads;
    }
    s_fr_reads = s_fr_r2 = s_fr_r3 = s_fr_r4 = 0;
    port_gp_sub = 0;
    if (++s_win < s_every) {
        return;
    }
    log_window();
    clear();
    for (int i = 0; i < GP_N; i++) {
        s_acc[i].par = 0;
    }
    s_win_t0 = plat_ticks();
    rd(s_prev); /* the log's own time is nobody's */
}

#endif /* TTYD_RETAIL */
