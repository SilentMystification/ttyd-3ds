/* Core-0 profiler (Debug mode only, switch gameprof=N; port3ds/include/port3ds/gamepar.h, docs/PORT_3DS_SWITCHES.md).
 *
 * Hierarchical scopes on the game thread. A scope is entered and left through port_gp_begin / port_gp_end; every enter
 * and leave is one "charge": one read of the ARM11 counters (CCNT and two events, ctrdk lean read: one SVC with the
 * backdoor, three with the SVC backend; no svcGetSystemTick, the cycle counter is the clock) and the difference to the
 * previous read goes to the scope on top of the stack. So a scope's time is EXCLUSIVE (the children have their own
 * rows). The cost of one charge (read plus bookkeeping, measured at start on an empty scope) is taken off every charge.
 * Cycles become us with the window's own ratio (CCNT cycles over wall ticks), so a clock change shows nowhere.
 *
 * Budget: a frame takes at most gameprofmax (default 300) charges. Level-1 scopes (the marioStMain slots, camDraw, the
 * frame-end calls) are always taken; dispDraw callbacks (class 2) and GT2 sites (class 3) have a share of the budget
 * (55% and 25%) and are dropped beyond it (their time stays in the parent); the dropped counts are in the header line.
 *
 * Without the counters (Azahar, or pmu=N on) the clock is svcGetSystemTick and the events read 0.
 * Log (every N frames): one header line, one line per scope (largest first), a total line. See the formats below. */
#include <stdio.h>
#include <string.h>

#include "plat/plat.h"
#include "plat/pmu.h"
#include "port3ds/gamepar.h"

#ifdef TTYD_RETAIL
int port_gp_on; /* retail build: never probed, every hook is a dead branch */
int port_gp_probe(void) { return 0; }
int port_gp_begin(int id, int cls) { (void)id; (void)cls; return 0; }
int port_gp_cb_begin(const void* callback) { (void)callback; return 0; }
void port_gp_end(void) {}
void port_gp_wait(int why, u64 ticks) { (void)why; (void)ticks; }
void port_gp_frame(void) {}
#else

#define GP_DEPTH 24
#define GP_TOP 56 /* rows per log */

int port_gp_on = -1;

typedef struct {
    s64 c;     /* cycles x 1000 (the charge cost is a fraction of a cycle) */
    s64 e0, e1; /* events x 1000 */
    u32 calls;
    u8 par;    /* the scope it was first entered from */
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
static u32 s_cap_total = 300, s_cap2, s_cap3;
static u32 s_fr_reads, s_fr_r2, s_fr_r3;
static u64 s_reads_win, s_drop2, s_drop3, s_dropdepth;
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
    Acc* a = &s_acc[s_stk[s_sp - 1u]];
    a->c += (s64)dc * 1000 - s_cal[0];
    a->e0 += (s64)d0 * 1000 - s_cal[1];
    a->e1 += (s64)d1 * 1000 - s_cal[2];
}

static __attribute__((noinline)) int push(int id) {
    charge();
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

static void clear(void) {
    memset(s_acc, 0, sizeof(s_acc));
    s_raw_cyc = 0;
    s_win = 0;
    s_drop2 = s_drop3 = s_dropdepth = 0;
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
    int mx = plat_switch_int("gameprofmax", 300);
    s_cap_total = mx < 20 ? 20u : (u32)mx;
    s_cap2 = s_cap_total * 55u / 100u;
    s_cap3 = s_cap_total * 25u / 100u;
    s_tl_game = (const void*)&s_tl_mark;
    s_pmu = plat_pmu_prof_open("gameprofev", &s_ev0, &s_ev1);
    if (!s_pmu) {
        s_ev0 = s_ev1 = "-";
    }
    s_cpus_x1000 = s_pmu ? (plat_is_new3ds() ? 804000u : 268000u) : 268112u;
    calibrate();
    s_win_t0 = plat_ticks();
    rd(s_prev);
    s_fr_reads = s_fr_r2 = s_fr_r3 = 0;
    PLOG_I("[GAMEPROF] on: log every %lu frames, %s [%s %s], one read %lu cyc %lu ns, one charge %ld.%03ld cyc %ld.%03ld/%ld.%03ld events, max %lu charges/frame",
           (unsigned long)s_every, s_pmu ? "ARM11 counters" : "svcGetSystemTick (no counters)", s_ev0, s_ev1,
           (unsigned long)s_read_cyc, (unsigned long)s_read_ns, (long)(s_cal[0] / 1000), (long)(s_cal[0] % 1000),
           (long)(s_cal[1] / 1000), (long)(s_cal[1] % 1000), (long)(s_cal[2] / 1000), (long)(s_cal[2] % 1000),
           (unsigned long)s_cap_total);
    port_gp_on = 1;
    return 1;
}

static const char* name_of(int id, char* buf, size_t n) {
    if (id < GT_NSLOT) {
        return port_gt_name[id];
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

static void log_window(void) {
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
    PLOG_I("[GAMEPROF] %lu frames: frame %lu us, %lu.%03lu cycles/us, %lu charges/frame (max %lu), dropped/frame cb %lu gt2 %lu depth %lu [%s %s]",
           (unsigned long)f, (unsigned long)(wall_us / f), (unsigned long)(cpus / 1000u), (unsigned long)(cpus % 1000u),
           (unsigned long)(s_reads_win / f), (unsigned long)s_reads_max, (unsigned long)(s_drop2 / f),
           (unsigned long)(s_drop3 / f), (unsigned long)(s_dropdepth / f), s_ev0, s_ev1);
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
    s_fr_reads = s_fr_r2 = s_fr_r3 = 0;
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
