/* Core split S4/S5/S6 (docs/PORT_3DS_CORESPLIT.md, section 4): the GX event ring.
 *
 * Switch gxsplit (TEMPORARY, docs/PORT_3DS_SWITCHES.md): 0 off (default); 1 threaded (S6): the game side (core 0)
 * writes the GX state it changed and the draws into a bounded ring, and the decode thread "gxback" (core 2, priority
 * 0x2F) runs the unchanged words side (PICA state build, uniform rows, route, conversion, frame list) from it; 2 inline:
 * the same events, decoded at once on the game thread; 3: as 2, plus a check at every draw event: gx_split_w and the
 * versions equal the game side's (`gxsplit check` counts in the stats line). Needs gxthread=0.
 *
 * Converted: immediate primitives on the gximmfl path (S4; S5: their CPU path decided and drawn on the words side, the
 * arrays they index copied), GXCopyTex, GXCopyDisp (S4); S5: cached display-list hits (the stream, or the CPU replay
 * the route picks), batch opens and closes (dlcache, nmap meshes), every gx_draw_vertices draw (list decodes, the
 * GxVertex path: the vertices copied), nanim meshes (tuples, triangle list and the arrays they index copied), nmap's
 * context, classes and after step (marks on the next entries, no event of their own).
 *
 * Threaded (S6). The words side reads only gx_split_w (gx_wp points at it for good), its own dirty word, and the
 * pipe context the events carry (caller, list identity: gx_split_w_inlist/list/nbytes). gx_split_dec is per thread
 * (1 on gxback). The game side waits for the decode thread only at:
 *   - fences (gx_split_fence): the draw sync read, GXDrawDone, bounding-box clear and read, pixel peek, GXInit, a
 *     memory release reported while events are pending, the removal of game-side structures events still refer to
 *     (dlcache batches and blobs, nmap arenas), and GXCopyDisp (the frame's end: the words side then runs the game's
 *     per-frame GX upkeep, gx_perf_frame, while the game thread waits; gx_dlcache_frame and the batch forming run on the
 *     game thread one frame end later, switch gxnofence));
 *   - sync events: the answers the game side still reads (a list hit's "shader drew it" bit for batch forming, a
 *     batch open's result, a nanim draw's GXI_*), and the oversize draws that read game memory by reference (no copy:
 *     the game thread waits while the words side reads it);
 *   - a full ring (bounded: the ring holds one frame and a margin).
 * Every wait spins a little, then sleeps on an event with a timeout; a decode thread that does not come back in 3 s is
 * fatal (no unbounded wait). Hand-off (the pattern of the deleted record path): published indices (sequentially consistent), a sleeping flag,
 * the event signalled only for a sleeping thread.
 *
 * Ring: u32 words, a power of two (256 KB inline, 512 KB threaded), monotonic indices, 8-byte aligned entries. Header
 * word: kind << 24 | flags << 16 | length in words (header included, even). EV_WRAP: the rest of the ring is skipped.
 * The flags are nmap steps that run before the entry (after step, context). Entries:
 *   EV_STATE:    wd (dirty bits for the words side), xf version, vtx version, vdesc version (2 words), state version,
 *                nmap classes to run after the state (0: none), then runs (first word << 16 | words) and the words.
 *   EV_IMM:      prim | fmt << 8 | span words << 16, vertex count, caller, slot count, the slot values (4 bytes each:
 *                the converter reads at most 4 bytes of a pipe slot; the decode rebuilds the 8-byte slots), the span
 *                records (gx_imm_spans: attribute, offset, bytes, the array bytes the indexed steps read).
 *   EV_COPYTEX:  destination, clear.
 *   EV_COPYDISP: clear, caller.
 *   EV_CALL:     fn, the pipe context (caller, in list, list, bytes), its words (a state event before it); EV_CALLNS: the
 *                same without a state event.
 *   EV_VERTS:    prim, count, the pipe context, the GxVertex array. Switch gxsplitref (threaded): prim | VREF_FLAG << 8, then in
 *                place of the array a pointer to vertices the game side keeps (a cache entry's, or the pipe's list memo,
 *                gx_pipe.c) and, with gxsplitref=2, a hash the words side checks. The kept array is not written while it
 *                lives; replacing or freeing it waits for the words side (gx_split_fence).
 * The state event's words are the 32-bit words of GxState the setters marked since the last one (no comparison).
 * Full ring: inline, drained (decoded); threaded, the game waits for room. Never dropped. An event over the size limit
 * takes the direct route (inline) or a sync event by reference (threaded). */
#include <malloc.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gx_internal.h"
#include "port3ds/gpsub.h"
#include "plat/pmu.h"
#include "gx_ret_delta.h"
#include "plat/owner.h"
#include "plat/plat.h"
#include "plat/thread.h"
#include "port3ds/gx_macro.h"
#include "port3ds/plist.h"

int gx_split_mode;
int gx_verts_stable;
int gx_split_ref;
int gx_split_thr;
__thread int gx_split_dec;
GxState gx_split_w;
GxState* gx_wp = &gx;
u32 gx_split_w_xfv;
u64 gx_split_w_vdv;
int gx_split_w_inlist;
const void* gx_split_w_list;
u32 gx_split_w_nbytes;

#define VREF_FLAG 0x100u  /* EV_VERTS word 1: the vertices are at the pointer in the event, not in it */
#define VREF_CHECK 0x200u /* ... and the event carries a hash of them (gxsplitref=2) */
enum { EV_STATE = 1, EV_IMM, EV_COPYTEX, EV_COPYDISP, EV_CALL, EV_CALLNS, EV_VERTS, EV_KINDS, EV_WRAP = 0x7F };
#define HDR(k, n) ((u32)(k) << 24 | (u32)(n))
#define RING_BYTES_INLINE (256u * 1024u)
#define RING_BYTES_THR (512u * 1024u) /* S5: one frame's events 129-318 KB (pik_00 the largest); one frame + margin */
#define EV_LEN_MAX 0xFFF0u            /* the header's length field */
#define SLOT_MAX 8192u                /* pipe slots of one immediate event; more takes the direct route */
#define STATE_MAX_W (10u + GX_NWORDS + GX_NWORDS / 2u + 2u) /* header, every word, a run word for every other word */
#define CTX_W 4u                                         /* pipe context: caller, in list, list, bytes */
#define CALL_HDR_W (2u + CTX_W)                          /* header, fn, context */
#define s_rw_copy ((u32)offsetof(GxState, copy_src) / 4u) /* the first word of the copy fields (sent with copy events) */

/* Cache-line ownership (c2lay): the ARM11 line is 32 bytes and the game threads and the decode thread (core 2) run on
 * different cores, so a line one side writes and the other reads or writes is a coherency miss (SCU transfer) on every
 * touch. These groups keep each line to one writer: R is written once at init, G only by the game side (the ring's write
 * cursor), D only by the decode thread (its read cursor, the wake-up request the game leaves for it, its answer). */
typedef struct {
    u32* ring;
    u32 cap, mask, evmax; /* words; the largest event */
} __attribute__((aligned(32))) RingRO;
typedef struct {
    u32 wr;       /* game side: the next write (monotonic) */
    u32 wr_pub;   /* published write index */
    int sleeping; /* the decode thread is about to sleep or sleeps */
    u32 rd_seen;  /* stateev: the last read index seen (the decode thread's line is not read per event) */
    int prer;     /* stateev: a state event was written without publish, its draw event reserved after it */
} __attribute__((aligned(32))) RingG;
typedef struct {
    u32 rd;       /* words side: the next read (monotonic); inline: the game thread's */
    u32 rd_pub;   /* published read index */
    int want_on;  /* the game thread waits for rd_pub to reach want_pos (the game writes these two, rarely) */
    u32 want_pos;
    u32 wdirty;   /* the words side's dirty word (GXWD) */
    u32 w_vtxv;   /* words side: the vtx version (S5's list cache reads it) */
    int k;        /* the decoded draw's answer (GXI_*), read by the game side after a sync event */
} __attribute__((aligned(32))) RingD;
static RingRO s_ro;
static RingG s_g;
static RingD s_d;
#define s_ring s_ro.ring
#define s_cap s_ro.cap
#define s_mask s_ro.mask
#define s_evmax s_ro.evmax
#define s_wr s_g.wr
#define s_wr_pub s_g.wr_pub
#define s_sleeping s_g.sleeping
#define s_rd_seen s_g.rd_seen
#define s_prer s_g.prer
static int s_stateev; /* switch stateev (TEMPORARY, Debug): 1 state event + draw event share one publish and one reserve; 2 as 1 + dec_check at every draw */
#define s_rd s_d.rd
#define s_rd_pub s_d.rd_pub
#define s_want_on s_d.want_on
#define s_want_pos s_d.want_pos
#define s_wdirty s_d.wdirty
#define s_w_vtxv s_d.w_vtxv
#define s_k s_d.k
static u32 s_pend;                 /* inline: classes a direct draw took from gx_dirty since the last state event */
static int s_abl;                  /* Debug tool gxsplitabl (with ablate=gxwords): 1 no state diff, 2 no slot copy */
static int s_full = 1;             /* the next state event sends the whole state */
static u32 s_m_xfv, s_m_vtxv, s_m_ver; /* game side: the versions the last state event carried */
static u64 s_m_vdv;
static PPCWGPipe* s_slots;    /* decode: the primitive's pipe slots, rebuilt from the event */
static struct {
    u32 ev[EV_KINDS], bytes[EV_KINDS], wraps, big, drains, takes;
    u32 chk, chk_bad;
    u32 rw, sw;   /* state words written, slot words written */
    u32 spw;      /* span words written (indexed attributes' array copies) */
    u32 direct;   /* words-side draw boundaries outside an event (the direct route) */
    u32 clslate;  /* nmap classes whose state event came after another GX state change (expected 0) */
    u32 syncs;    /* threaded: sync events (the game waited for their answer) */
    u32 fences;   /* threaded: fences that found events pending */
    u32 fullw;    /* threaded: waits for room in the ring */
    u32 mrg;      /* stateev: state events published with their draw event */
    u64 t_full;   /* threaded: ticks of those waits (spin and sleep) */
    u32 sleeps;   /* threaded: game-side waits that slept (the spin was not enough) */
    u64 t_wait;   /* threaded: ticks the game thread slept in those waits */
    u32 refs;     /* threaded: oversize draws sent by reference (sync) */
    u32 vref, vrefbad; /* threaded: vertex events by reference (gxsplitref), and verify mismatches (gxsplitref=2) */
    u64 refbytes; /* the vertex bytes those events did not copy */
    u32 foreign;  /* threaded: words-side draw boundaries on the game thread (a bug: expected 0) */
} __attribute__((aligned(32))) s_st; /* the game side writes it on every commit: its own lines */
/* words side, threaded: busy ticks (wake to sleep, spins included), sleeps; atomics (read by the game side's log) */
static u64 s_d_busy, s_d_spin; /* s_d_spin: the part of busy spent polling for the next event (not decode work) */
static u32 s_d_sleeps, s_d_events;

/* ---- Debug tool gxbprof=N (gx_internal.h): the gxback profile. All of it runs on gxback only. ---- */
int gx_bp_on;
static u32 s_bp_win;                /* N: frames per log window */
static u64 s_bp_t;                  /* the last charge's tick */
static u32 s_bp_w;                  /* the last charge's words (plat_gpu_words_now) */
static u8 s_bp_stk[16];             /* stage stack; [0] is GBP_IDLE */
static u32 s_bp_sp = 1;
static u64 s_bp_tk[GBP_N];          /* ticks charged */
static u32 s_bp_laps[GBP_N];        /* charges (for the calibration) */
static u32 s_bp_cnt[GBP_N];         /* pushes */
static u32 s_bp_wd[GBP_N];          /* words written while on top */
static u32 s_bp_frames;
static u64 s_bp_cal;                /* ticks of one charge, x 1000 */
static GxSplitFn s_bp_fn[GBP_NFN];  /* the call buckets' functions */
static u32 w_macro(const u32* a);
/* The owner table (gxbprof): the same stage ticks by the draw's owner. The state events before a draw wait in s_bp_pend
 * and go to the owner of the next draw event (a map item's own state event is its draw). */
enum { BPO_MAP, BPO_NANIM, BPO_MACRO, BPO_IMM, BPO_VERTS, BPO_CALL, BPO_COPY, BPO_DISP, BPO_N };
static const char* const s_bpo_nm[BPO_N] = {"map(pl)", "nanim", "macro", "imm", "verts", "call(other)", "copytex", "disp"};
static int s_bp_own = -1;           /* the owner of the event being decoded; -1: a state event before its draw */
static u64 s_bpo_tk[BPO_N][GBP_CAL];
static u32 s_bpo_lap[BPO_N][GBP_CAL];
static u32 s_bpo_ev[BPO_N];
static u64 s_bp_pend[GBP_CAL];
static u32 s_bp_pend_lap[GBP_CAL];
static struct {
    const void* caller;
    u64 tk;
    u32 n, nv;
} s_bp_imm[10];                     /* EV_IMM by the caller of GXBegin: ticks, events, vertices */
static void bp_owner_set(int o) {
    s_bp_own = o;
    s_bpo_ev[o]++;
    for (int b = 0; b < GBP_CAL; b++) {
        s_bpo_tk[o][b] += s_bp_pend[b];
        s_bpo_lap[o][b] += s_bp_pend_lap[b];
        s_bp_pend[b] = 0;
        s_bp_pend_lap[b] = 0;
    }
}
/* gxbprof2: the second level (sub-buckets by the stage on top), and the ARM11 counters per stage (pm_*) */
int gx_bp2_on;
static u64 s_b2_tk[GBP_N][B2_N];
static u32 s_b2_n[GBP_N][B2_N];
static u32 s_b2_cal_in;   /* ticks x 1000 of an empty begin/end pair as the pair measures it */
static u32 s_b2_cal_full; /* ticks x 1000 one pair costs the stage around it */
static const char* const s_b2_nm[B2_N] = {
#define X(id, nm) nm,
    GX_B2_LIST(X)
#undef X
};
static const char* const s_bp_nm[GBP_FN0] = {"idle", "state", "nctx", "nafter", "ncls", "imm", "verts", "copy", "disp",
                                             "ens", "vsh", "route", "rows", "emit", "chunkb", "replay", "conv", "cpu",
                                             "chunk", "bend", "ens0", "vsh0", "ibeg", "iidx", "iend", "widen"};
_Static_assert(B2_P_RECPUT - B2_P_FLUSH + 1 == PLAT_GPU_P2_N, "plat sub-timer ids");
_Static_assert(B2_P_FLUSH == B2_N - PLAT_GPU_P2_N, "plat sub-timers last");
u32 gx_bp2_begin_slow(void) { return gx_split_dec ? (u32)plat_ticks() : 0u; }
void gx_bp2_end_slow(int id, u32 t0) {
    if (!gx_split_dec) {
        return;
    }
    const u32 dt = (u32)plat_ticks() - t0;
    const u32 st = s_bp_stk[s_bp_sp - 1u];
    s_b2_tk[st][id] += dt;
    s_b2_n[st][id]++;
}
static uint32_t b2_plat_begin(void) { return gx_bp2_begin_slow(); }
static void b2_plat_end(int id, uint32_t t0) { gx_bp2_end_slow(B2_P_FLUSH + id, t0); }
/* the counters: one read per charge on gxback (core 2); the delta since the last read goes to the stage charged */
static int s_pm_ok, s_pm_tried, s_pm_genchg;
static int s_pm_ev0 = -1, s_pm_ev1 = -1; /* the events the counters were programmed with at the last read */
static PlatPmuCore s_pm_prev;
static u64 s_pm_cyc[GBP_N], s_pm_e0[GBP_N], s_pm_e1[GBP_N];
static u32 s_pm_cal[3]; /* cycles, event 0, event 1 of one charge, x 1000 */
static void pm_read_to(int b) {
    PlatPmuCore x;
    plat_pmu_core_read(&x);
    if (x.valid) {
        if ((s_pm_ev0 >= 0 && x.ev0 != s_pm_ev0) || (s_pm_ev1 >= 0 && x.ev1 != s_pm_ev1)) {
            s_pm_genchg = 1; /* the events changed inside the window (they must not: gxbprof2 fixes them) */
        }
        s_pm_ev0 = x.ev0;
        s_pm_ev1 = x.ev1;
    }
    if (x.valid && s_pm_prev.valid && x.gen != s_pm_prev.gen) {
        s_pm_genchg = 1;
    }
    if (x.valid && s_pm_prev.valid && x.gen == s_pm_prev.gen && b >= 0) {
        s_pm_cyc[b] += x.cyc - s_pm_prev.cyc;
        s_pm_e0[b] += x.e0 - s_pm_prev.e0;
        s_pm_e1[b] += x.e1 - s_pm_prev.e1;
    }
    s_pm_prev = x;
}
static __attribute__((noinline)) void bp_charge(void) {
    const u64 t = plat_ticks();
    const u32 w = plat_gpu_words_now();
    const u32 b = s_bp_stk[s_bp_sp - 1u];
    s_bp_tk[b] += t - s_bp_t;
    s_bp_laps[b]++;
    if (b != GBP_IDLE) {
        if (s_bp_own >= 0) {
            s_bpo_tk[s_bp_own][b] += t - s_bp_t;
            s_bpo_lap[s_bp_own][b]++;
        } else {
            s_bp_pend[b] += t - s_bp_t;
            s_bp_pend_lap[b]++;
        }
    }
    if (w >= s_bp_w) {
        s_bp_wd[b] += w - s_bp_w; /* (a new record starts at 0: that charge counts none) */
    }
    s_bp_t = t;
    s_bp_w = w;
    if (__builtin_expect(s_pm_ok, 0)) {
        pm_read_to((int)b);
    }
}
int gx_bp_push_slow(int st) {
    bp_charge();
    if (s_bp_sp >= sizeof(s_bp_stk)) {
        plat_fatal("gxbprof: stage stack full");
    }
    s_bp_stk[s_bp_sp++] = (u8)st;
    s_bp_cnt[st]++;
    return 1;
}
void gx_bp_pop_slow(void) {
    bp_charge();
    if (s_bp_sp > 1u) {
        s_bp_sp--;
    }
}
static int bp_fn_bucket(GxSplitFn fn) {
    for (int i = 0; i < GBP_NFN; i++) {
        if (s_bp_fn[i] == fn) {
            return GBP_FN0 + i;
        }
        if (s_bp_fn[i] == NULL) {
            s_bp_fn[i] = fn;
            return GBP_FN0 + i;
        }
    }
    return GBP_FN0 + GBP_NFN - 1;
}
static void bp_calibrate(void) {
    const int save = gx_split_dec;
    gx_split_dec = 1;
    s_bp_t = plat_ticks();
    const u64 t0 = s_bp_t;
    for (int i = 0; i < 2000; i++) {
        gx_bp_pop(gx_bp_push(GBP_CAL));
    }
    bp_charge();
    s_bp_cal = (s_bp_t - t0) * 1000u / 4001u;
    if (gx_bp2_on) {
        /* a begin/end pair: what it measures of itself, and what it costs the stage around it */
        memset(s_b2_tk, 0, sizeof(s_b2_tk));
        memset(s_b2_n, 0, sizeof(s_b2_n));
        const u64 c0 = plat_ticks();
        for (int i = 0; i < 2000; i++) {
            const u32 a = gx_bp2_begin_slow();
            gx_bp2_end_slow(B2_E_ASSIGN, a);
        }
        const u64 c1 = plat_ticks();
        s_b2_cal_full = (u32)((c1 - c0) * 1000u / 2000u);
        s_b2_cal_in = (u32)(s_b2_tk[GBP_IDLE][B2_E_ASSIGN] * 1000u / 2000u);
        memset(s_b2_tk, 0, sizeof(s_b2_tk));
        memset(s_b2_n, 0, sizeof(s_b2_n));
    }
    memset(s_bp_tk, 0, sizeof(s_bp_tk));
    memset(s_bp_laps, 0, sizeof(s_bp_laps));
    memset(s_bp_cnt, 0, sizeof(s_bp_cnt));
    memset(s_bp_wd, 0, sizeof(s_bp_wd));
    memset(s_bpo_tk, 0, sizeof(s_bpo_tk));
    memset(s_bpo_lap, 0, sizeof(s_bpo_lap));
    memset(s_bpo_ev, 0, sizeof(s_bpo_ev));
    memset(s_bp_pend, 0, sizeof(s_bp_pend));
    memset(s_bp_pend_lap, 0, sizeof(s_bp_pend_lap));
    s_bp_own = -1;
    gx_split_dec = save;
}

/* gxbprof2: per stage with sub-buckets, the sub-buckets: us per frame / calls per frame / us per call / share of the stage.
 * The stage's own time has the sub-buckets' pair cost taken off (calls x s_b2_cal_full); each sub-bucket has the part
 * its own pair measures of itself taken off (calls x s_b2_cal_in). "self" is what no sub-bucket covers. */
static void bp2_log(u32 f) {
    const u64 tps = PLAT_TICKS_PER_SEC / 1000000u;
    for (int b = 0; b < GBP_CAL; b++) {
        u64 sub_tk = 0, sub_n = 0;
        for (int i = 0; i < B2_N; i++) {
            sub_tk += s_b2_tk[b][i] > (u64)s_b2_n[b][i] * s_b2_cal_in / 1000u ? s_b2_tk[b][i] - (u64)s_b2_n[b][i] * s_b2_cal_in / 1000u : 0;
            sub_n += s_b2_n[b][i];
        }
        if (sub_n == 0) {
            continue;
        }
        const u64 cal = (u64)s_bp_laps[b] * s_bp_cal / 1000u + sub_n * s_b2_cal_full / 1000u;
        const u64 stage = s_bp_tk[b] > cal ? s_bp_tk[b] - cal : 0;
        char nmb[16];
        if (b < GBP_FN0) {
            snprintf(nmb, sizeof(nmb), "%s", s_bp_nm[b]);
        } else {
            snprintf(nmb, sizeof(nmb), "fn%d", b - GBP_FN0);
        }
        char line[400];
        u32 o = (u32)snprintf(line, sizeof(line), "gxbprof2 frame %lu stage %s %lu us/frame, %lu calls/frame; sub us/calls/us per call/share:",
                              (unsigned long)gx_perf_frame_no(), nmb, (unsigned long)(stage / tps / f),
                              (unsigned long)(s_bp_cnt[b] / f));
        PLOG_I("%s", line);
        o = 0;
        line[0] = 0;
        for (int i = 0; i < B2_N; i++) {
            const u32 n = s_b2_n[b][i];
            if (n == 0) {
                continue;
            }
            const u64 net = s_b2_tk[b][i] > (u64)n * s_b2_cal_in / 1000u ? s_b2_tk[b][i] - (u64)n * s_b2_cal_in / 1000u : 0;
            const u32 us10 = (u32)(net * 10u / tps / f);                      /* us per frame x 10 */
            const u32 pc100 = (u32)(net * 100u / tps / n);                    /* us per call x 100 */
            const u32 sh = stage != 0 ? (u32)(net * 1000u / stage) : 0;       /* share x 10 (%) */
            const int k = snprintf(line + o, sizeof(line) - o, " %s %lu.%lu/%lu.%lu/%lu.%02lu/%lu.%lu%%", s_b2_nm[i],
                                   (unsigned long)(us10 / 10u), (unsigned long)(us10 % 10u), (unsigned long)(n * 10u / f / 10u),
                                   (unsigned long)(n * 10u / f % 10u), (unsigned long)(pc100 / 100u),
                                   (unsigned long)(pc100 % 100u), (unsigned long)(sh / 10u), (unsigned long)(sh % 10u));
            if (k < 0 || o + (u32)k >= sizeof(line) - 1u) {
                break;
            }
            o += (u32)k;
            if (o > 220u) {
                PLOG_I("gxbprof2   %s", line);
                o = 0;
                line[0] = 0;
            }
        }
        if (o != 0) {
            PLOG_I("gxbprof2   %s", line);
        }
        const u32 self = (u32)(stage > sub_tk ? stage - sub_tk : 0);
        PLOG_I("gxbprof2   %s: sub-buckets cover %lu us of %lu us/frame, self %lu us", nmb, (unsigned long)(sub_tk / tps / f),
               (unsigned long)(stage / tps / f), (unsigned long)(self / tps / f));
    }
}

/* gxbprof2 with the ARM11 counters: per stage, per frame (the cost of the reads taken off): Kcycles, event 0, event 1,
 * and the events per 1000 cycles. The pair is fixed for the whole run (gxbprof2ev=a,b; labels are the events the counters
 * were programmed with at the reads, not read at log time). */
static void pm_log(u32 f) {
    const char* ev0 = plat_pmu_event_name(s_pm_ev0);
    const char* ev1 = plat_pmu_event_name(s_pm_ev1);
    PLOG_I("gxbprof2 pmu frame %lu [%s %s] per frame, core 2, reads' cost taken off (%lu.%03lu cyc/%lu.%03lu/%lu.%03lu per charge):",
           (unsigned long)gx_perf_frame_no(), ev0, ev1,
           (unsigned long)(s_pm_cal[0] / 1000u), (unsigned long)(s_pm_cal[0] % 1000u), (unsigned long)(s_pm_cal[1] / 1000u),
           (unsigned long)(s_pm_cal[1] % 1000u), (unsigned long)(s_pm_cal[2] / 1000u), (unsigned long)(s_pm_cal[2] % 1000u));
    if (s_pm_genchg) {
        PLOG_W("gxbprof2 pmu: the events changed inside this window (they must stay fixed): only the part after the change counts");
        s_pm_genchg = 0;
    }
    char line[400];
    u32 o = 0;
    line[0] = 0;
    u64 tc = 0, t0 = 0, t1 = 0;
    for (int b = 0; b < GBP_CAL; b++) {
        if (s_bp_laps[b] == 0) {
            continue;
        }
        const u64 l = s_bp_laps[b];
        const u64 cy = s_pm_cyc[b] > l * s_pm_cal[0] / 1000u ? s_pm_cyc[b] - l * s_pm_cal[0] / 1000u : 0;
        const u64 e0 = s_pm_e0[b] > l * s_pm_cal[1] / 1000u ? s_pm_e0[b] - l * s_pm_cal[1] / 1000u : 0;
        const u64 e1 = s_pm_e1[b] > l * s_pm_cal[2] / 1000u ? s_pm_e1[b] - l * s_pm_cal[2] / 1000u : 0;
        tc += cy;
        t0 += e0;
        t1 += e1;
        if (cy / f < 2000u) { /* under 2 Kcycles a frame: left out of the list, in the total */
            continue;
        }
        char nmb[16];
        if (b < GBP_FN0) {
            snprintf(nmb, sizeof(nmb), "%s", s_bp_nm[b]);
        } else {
            snprintf(nmb, sizeof(nmb), "fn%d", b - GBP_FN0);
        }
        const int k = snprintf(line + o, sizeof(line) - o, " %s %luK/%lu/%lu (%lu,%lu per Kcyc)", nmb,
                               (unsigned long)(cy / f / 1000u), (unsigned long)(e0 / f), (unsigned long)(e1 / f),
                               (unsigned long)(cy != 0 ? e0 * 1000u / cy : 0), (unsigned long)(cy != 0 ? e1 * 1000u / cy : 0));
        if (k < 0 || o + (u32)k >= sizeof(line) - 1u) {
            break;
        }
        o += (u32)k;
        if (o > 220u) {
            PLOG_I("gxbprof2 pmu%s", line);
            o = 0;
            line[0] = 0;
        }
    }
    if (o != 0) {
        PLOG_I("gxbprof2 pmu%s", line);
    }
    PLOG_I("gxbprof2 pmu total: %lu Kcyc, %lu / %lu per frame (%lu, %lu per Kcyc)", (unsigned long)(tc / f / 1000u),
           (unsigned long)(t0 / f), (unsigned long)(t1 / f), (unsigned long)(tc != 0 ? t0 * 1000u / tc : 0),
           (unsigned long)(tc != 0 ? t1 * 1000u / tc : 0));
    /* self-check: the instruction count of the whole decode thread against its cycles (an ARM11 retires 0.1 to 1.0) */
    u64 inst = 0;
    if (strcmp(ev0, "inst") == 0) {
        inst = t0;
    } else if (strcmp(ev1, "inst") == 0) {
        inst = t1;
    } else {
        return;
    }
    const u32 ipc = tc != 0 ? (u32)(inst * 1000u / tc) : 0;
    if (ipc < 100u || ipc > 1000u) {
        PLOG_W("gxbprof2 pmu: implausible (inst per cycle %lu.%03lu, must be 0.1 to 1.0): the counters or the labels are wrong",
               (unsigned long)(ipc / 1000u), (unsigned long)(ipc % 1000u));
    } else {
        PLOG_I("gxbprof2 pmu: plausible (inst per cycle %lu.%03lu)", (unsigned long)(ipc / 1000u), (unsigned long)(ipc % 1000u));
    }
}

/* the cost of one charge (on gxback: the loop pushes and pops GBP_CAL) */
static void pm_cal(void) {
    memset(s_pm_cyc, 0, sizeof(s_pm_cyc));
    memset(s_pm_e0, 0, sizeof(s_pm_e0));
    memset(s_pm_e1, 0, sizeof(s_pm_e1));
    const int save = gx_split_dec;
    gx_split_dec = 1;
    s_pm_prev.valid = 0;
    s_bp_t = plat_ticks();
    gx_bp_pop(gx_bp_push(GBP_CAL)); /* the first read after a change of events programs the core: not counted */
    memset(s_pm_cyc, 0, sizeof(s_pm_cyc));
    memset(s_pm_e0, 0, sizeof(s_pm_e0));
    memset(s_pm_e1, 0, sizeof(s_pm_e1));
    for (int i = 0; i < 500; i++) {
        gx_bp_pop(gx_bp_push(GBP_CAL));
    }
    s_pm_cal[0] = (u32)(s_pm_cyc[GBP_CAL] * 1000u / 1000u);
    s_pm_cal[1] = (u32)(s_pm_e0[GBP_CAL] * 1000u / 1000u);
    s_pm_cal[2] = (u32)(s_pm_e1[GBP_CAL] * 1000u / 1000u);
    gx_split_dec = save;
    memset(s_pm_cyc, 0, sizeof(s_pm_cyc));
    memset(s_pm_e0, 0, sizeof(s_pm_e0));
    memset(s_pm_e1, 0, sizeof(s_pm_e1));
    s_pm_prev.valid = 0;
}

/* gxback, at its start: the counters of this core (the call may fail: then the profile runs without them) */
static void pm_start(void) {
    s_pm_tried = 1;
    if (!gx_bp2_on) {
        return;
    }
    int ext = 0;
    if (!plat_pmu_core_open(&ext)) {
        PLOG_I("gxbprof2: ARM11 counters not available: no per-stage counters");
        return;
    }
    s_pm_ok = 1;
    pm_cal();
    PLOG_I("gxbprof2: ARM11 counters on via %s (%s): per-stage cycles and events", plat_pmu_core_backend(),
           ext ? "pmu switch on, events fixed by gxbprof2ev" : "events fixed by gxbprof2ev");
}

static void bp_log(void) {
    const char* const* const nm = s_bp_nm;
    const u32 f = s_bp_frames;
    u64 tot = 0;
    for (int b = 0; b < GBP_CAL; b++) {
        tot += s_bp_tk[b];
    }
    u64 net_tot = 0;
    char line[480];
    u32 o = 0;
    for (int b = 0; b < GBP_CAL; b++) {
        if (s_bp_laps[b] == 0) {
            continue;
        }
        const u64 cal = (u64)s_bp_laps[b] * s_bp_cal / 1000u;
        const u64 net = s_bp_tk[b] > cal ? s_bp_tk[b] - cal : 0;
        net_tot += net;
        char nmb[16];
        if (b < GBP_FN0) {
            snprintf(nmb, sizeof(nmb), "%s", nm[b]);
        } else {
            snprintf(nmb, sizeof(nmb), "fn%d", b - GBP_FN0);
        }
        /* name: net us, calls, words per frame */
        const int k = snprintf(line + o, sizeof(line) - o, " %s %lu/%lu/%lu", nmb,
                               (unsigned long)(net / (PLAT_TICKS_PER_SEC / 1000000u) / f), (unsigned long)(s_bp_cnt[b] / f),
                               (unsigned long)(s_bp_wd[b] / f));
        if (k < 0 || o + (u32)k >= sizeof(line) - 1u) {
            break;
        }
        o += (u32)k;
        if (o > 200u) {
            PLOG_I("gxbprof frame %lu:%s", (unsigned long)gx_perf_frame_no(), line);
            o = 0;
            line[0] = 0;
        }
    }
    if (o != 0) {
        PLOG_I("gxbprof frame %lu:%s", (unsigned long)gx_perf_frame_no(), line);
    }
    PLOG_I("gxbprof frame %lu sum: raw %lu us, net %lu us per frame (us/calls/words; charge %lu.%03lu ticks)",
           (unsigned long)gx_perf_frame_no(), (unsigned long)(tot / (PLAT_TICKS_PER_SEC / 1000000u) / f),
           (unsigned long)(net_tot / (PLAT_TICKS_PER_SEC / 1000000u) / f), (unsigned long)(s_bp_cal / 1000u),
           (unsigned long)(s_bp_cal % 1000u));
    o = 0;
    line[0] = 0;
    for (int i = 0; i < GBP_NFN && s_bp_fn[i] != NULL; i++) {
        o += (u32)snprintf(line + o, sizeof(line) - o, " fn%d=%p", i, (void*)s_bp_fn[i]);
    }
    PLOG_I("gxbprof functions:%s", line);
    if (gx_bp2_on) {
        bp2_log(f);
        if (s_pm_ok) {
            pm_log(f);
        }
    }
    /* by owner: net us per frame, events per frame, then the stages above 20 us */
    for (int ow = 0; ow < BPO_N; ow++) {
        if (s_bpo_ev[ow] == 0) {
            continue;
        }
        u64 ot = 0;
        o = 0;
        line[0] = 0;
        for (int b = 0; b < GBP_CAL; b++) {
            const u64 cal = (u64)s_bpo_lap[ow][b] * s_bp_cal / 1000u;
            const u64 net = s_bpo_tk[ow][b] > cal ? s_bpo_tk[ow][b] - cal : 0;
            ot += net;
            const u32 us = (u32)(net / (PLAT_TICKS_PER_SEC / 1000000u) / f);
            if (us < 20u || o + 40u >= sizeof(line)) {
                continue;
            }
            char nmb[16];
            if (b < GBP_FN0) {
                snprintf(nmb, sizeof(nmb), "%s", nm[b]);
            } else {
                snprintf(nmb, sizeof(nmb), "fn%d", b - GBP_FN0);
            }
            o += (u32)snprintf(line + o, sizeof(line) - o, " %s %lu", nmb, (unsigned long)us);
        }
        PLOG_I("gxbprof frame %lu owner %s: %lu us, %lu events:%s", (unsigned long)gx_perf_frame_no(), s_bpo_nm[ow],
               (unsigned long)(ot / (PLAT_TICKS_PER_SEC / 1000000u) / f), (unsigned long)(s_bpo_ev[ow] / f), line);
    }
    for (int i = 0; i < 10 && s_bp_imm[i].caller != NULL; i++) {
        PLOG_I("gxbprof imm caller %p: %lu us, %lu events, %lu vertices per frame", s_bp_imm[i].caller,
               (unsigned long)(s_bp_imm[i].tk / (PLAT_TICKS_PER_SEC / 1000000u) / f), (unsigned long)(s_bp_imm[i].n / f),
               (unsigned long)(s_bp_imm[i].nv / f));
        s_bp_imm[i].caller = NULL;
        s_bp_imm[i].tk = 0;
        s_bp_imm[i].n = s_bp_imm[i].nv = 0;
    }
    memset(s_bpo_tk, 0, sizeof(s_bpo_tk));
    memset(s_bpo_lap, 0, sizeof(s_bpo_lap));
    memset(s_bpo_ev, 0, sizeof(s_bpo_ev));
    memset(s_bp_pend, 0, sizeof(s_bp_pend));
    memset(s_bp_pend_lap, 0, sizeof(s_bp_pend_lap));
    memset(s_bp_tk, 0, sizeof(s_bp_tk));
    memset(s_bp_laps, 0, sizeof(s_bp_laps));
    memset(s_bp_cnt, 0, sizeof(s_bp_cnt));
    memset(s_bp_wd, 0, sizeof(s_bp_wd));
    memset(s_b2_tk, 0, sizeof(s_b2_tk));
    memset(s_b2_n, 0, sizeof(s_b2_n));
    if (s_pm_ok) {
        pm_cal(); /* its charges ran: cleared again here */
        memset(s_bp_tk, 0, sizeof(s_bp_tk));
        memset(s_bp_laps, 0, sizeof(s_bp_laps));
        memset(s_bp_cnt, 0, sizeof(s_bp_cnt));
        memset(s_bp_wd, 0, sizeof(s_bp_wd));
        memset(s_bpo_tk, 0, sizeof(s_bpo_tk));
        memset(s_bpo_lap, 0, sizeof(s_bpo_lap));
        memset(s_bp_pend, 0, sizeof(s_bp_pend));
        memset(s_bp_pend_lap, 0, sizeof(s_bp_pend_lap));
    }
    s_bp_frames = 0;
    if (!s_pm_tried && gx_bp2_on) {
        pm_start(); /* after the first window: plat/pmu.c starts on the game thread's first frame */
    }
}
/* Debug tool gxsplitstat=1 (Debug mode only; measurement, TEMPORARY): state words copied per region, and how many of them
 * differ from what the words side holds (gx_split_w, still the previous state when the event is built: inline decode). */
enum { SC_VDESC, SC_POS, SC_NRM, SC_TEX, SC_PTTEX, SC_XFREST, SC_TEXGEN, SC_CHAN, SC_TEV, SC_IND, SC_TEXMAP, SC_TLUT, SC_PIX, SC_COPY, SC_N };
static int s_stat;
static struct {
    u32 cw[SC_N], dw[SC_N]; /* words copied, words that differ */
    u32 ev, evsame;         /* state events, state events whose copied words all equal the words side's */
    u32 evcls[4];           /* state events by the number of regions touched: 0-1, 2, 3-4, 5+ */
} s_sc;
static u32 s_sc_diff; /* words that differ in the event being built */
static u32 s_sc_regs; /* bit set of the regions the event being built touches */
static u32 sc_class(u32 off) {
    if (off < offsetof(GxState, pos_mtx)) return SC_VDESC;
    if (off < offsetof(GxState, nrm_mtx)) return SC_POS;
    if (off < offsetof(GxState, tex_mtx)) return SC_NRM;
    if (off < offsetof(GxState, pttex_mtx)) return SC_TEX;
    if (off < offsetof(GxState, cur_pnmtx)) return SC_PTTEX;
    if (off < offsetof(GxState, num_texgens)) return SC_XFREST;
    if (off < offsetof(GxState, num_chans)) return SC_TEXGEN;
    if (off < offsetof(GxState, num_tev)) return SC_CHAN;
    if (off < offsetof(GxState, num_ind)) return SC_TEV;
    if (off < offsetof(GxState, tex_map)) return SC_IND;
    if (off < offsetof(GxState, tlut)) return SC_TEXMAP;
    if (off < offsetof(GxState, alpha_comp0)) return SC_TLUT;
    if (off < offsetof(GxState, copy_src)) return SC_PIX;
    return SC_COPY;
}
static void sc_words(u32 w0, u32 w1) {
    const u32* g = (const u32*)&gx;
    const u32* w = (const u32*)&gx_split_w;
    for (u32 i = w0; i < w1 && i < GX_NWORDS; i++) {
        const u32 cl = sc_class(i * 4u);
        s_sc.cw[cl]++;
        s_sc_regs |= 1u << cl;
        if (g[i] != w[i]) {
            s_sc.dw[cl]++;
            s_sc_diff++;
        }
    }
}
static u32* s_co;  /* the open call event */
static u32 s_cok;  /* its kind */
static u32 s_cmax; /* its room (argument words) */
static int s_csync; /* its answer is read (threaded: the game waits for it) */
/* span records in force (gx_split_span_apply): the attributes and the array bases they replaced */
static u8 s_sp_attr[GX_VA_MAX_ATTR];
static const u8* s_sp_base[GX_VA_MAX_ATTR];
static u32 s_sp_n;
/* game side: nmap steps not written yet (gx_split_nmap_*): flags for the next entry, the classes for the next state event */
enum { F_AFTER0 = 1u, F_AFTER1 = 2u, F_CTX = 4u, F_PL = 8u };
static u32 s_pflags;
static void* s_pcls;
static void flush_pending(void);
static u32 s_pcls_ver, s_pcls_xfv;
static u32 s_pl_tok, s_pl_tg; /* plmap: the batch of the item the next state event carries (F_PL) */

/* ---- Threaded hand-off ---- */

static PlatEvent* s_ev_work;    /* game -> decode thread: events published */
static PlatEvent* s_ev_done;    /* decode thread -> game: s_want_pos reached */
static u32 s_spin = 4096;       /* polls before a wait sleeps (switch gxsplitspin) */
#define s_ref_mode gx_split_ref /* switch gxsplitref (TEMPORARY): 0 off, 1 stable vertex arrays by reference, 2 as 1 + hash check */
static u32 s_pub = 1;           /* events between read-index stores (switch gxsplitpub, TEMPORARY) */

/* Live change of gxsplitpub (port3ds/game/test_live.c, game thread): the decode thread reads s_pub once per event, a plain
 * 32-bit word. Returns 0 when the decode thread is not running (gxsplit=1). */
int gx_split_live_pub(int pb) {
    if (!gx_split_thr) {
        return 0;
    }
    __atomic_store_n(&s_pub, pb <= 1 ? 1u : (u32)pb, __ATOMIC_RELAXED);
    PLOG_I("gxsplitpub=%d (live)", pb);
    return 1;
}
static inline u32 load_sc(const u32* p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
static inline void store_sc(u32* p, u32 v) { __atomic_store_n(p, v, __ATOMIC_SEQ_CST); }
static inline int load_sci(const int* p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
static inline void store_sci(int* p, int v) { __atomic_store_n(p, v, __ATOMIC_SEQ_CST); }
static inline int reached(u32 rd, u32 pos) { return (s32)(rd - pos) >= 0; }

/* ---- Words side (decode) ---- */

/* gxsplit=3: the state the words side holds equals the game side's. The copy fields are sent with the copy events
 * only (nothing else reads them), so a draw event checks the state below them and the EFB size; a copy event checks
 * the copy fields too. */
static __attribute__((noinline, cold)) void dec_check(int copy) {
    s_st.chk++;
    const u8* a = (const u8*)&gx_split_w;
    const u8* b = (const u8*)&gx;
    u32 off = 0;
    const u32 cs = offsetof(GxState, copy_src), ce = offsetof(GxState, efb_w);
    while (off < sizeof(GxState)) {
        if (off == cs && !copy) {
            off = ce;
        }
        if (off == offsetof(GxState, bbox)) { /* the bounding box stays on the game side */
            off = offsetof(GxState, version);
        }
        if (a[off] != b[off]) {
            break;
        }
        off++;
    }
    if (off >= sizeof(GxState) && gx_split_w_xfv == gx_xf_version && gx_split_w_vdv == gx_vdesc_ver &&
        s_w_vtxv == gx_vtx_version) {
        return;
    }
    if (s_st.chk_bad++ < 8) {
        PLOG_W("gxsplit check: frame %lu, state differs at byte %lu of %lu (xfv %lu/%lu vtxv %lu/%lu)",
               (unsigned long)gx_perf_frame_no(), (unsigned long)off, (unsigned long)sizeof(GxState),
               (unsigned long)gx_split_w_xfv, (unsigned long)gx_xf_version, (unsigned long)s_w_vtxv,
               (unsigned long)gx_vtx_version);
    }
}

/* A state event: the words side's dirty bits, the versions, the state version, then the runs of words. */
#define EV_STATE_HDR 8u
#define EV_PL_HDR 10u /* a state event with F_PL: the header words, then the batch token and its trust generation */
static void dec_state(const u32* e, u32 n, u32 fl) {
    s_wdirty |= e[1];
    gx_split_w_xfv = e[2];
    s_w_vtxv = e[3];
    gx_split_w_vdv = (u64)e[5] << 32 | e[4];
    gx_split_w.version = e[6];
    const u32 cls = (fl & F_PL) ? 0 : e[7]; /* with F_PL e[7] is the item (dec_pl) */
    u32* w = (u32*)&gx_split_w;
    for (u32 i = (fl & F_PL) ? EV_PL_HDR : EV_STATE_HDR; i < n;) {
        const u32 r = e[i++];
        if (r == 0) {
            break; /* the pad word */
        }
        const u32 at = r >> 16;
        u32 words = r & 0xFFFFu;
        const u32* src = e + i;
        i += words;
        for (u32 k = 0; k < words; k++) {
            w[at + k] = src[k];
        }
    }
    if (cls != 0 && __builtin_expect(port_abl_nmapw != 0, 0)) {
        gx_abl_native = 1; /* ablate=nmapw: the next batch open is this native part's */
        if ((port_abl_nmapw & 2) && gx_perf_frame_no() >= 700u) {
            return; /* nmapwc: the class mark is skipped too */
        }
    }
    if (cls != 0 && !(__builtin_expect(s_abl & 16, 0) && gx_perf_frame_no() >= 800u)) {
        const int p = gx_bp_push(GBP_NCLS);
        gx_ret_w_cls((void*)cls); /* an nmap item's classes, from the state this event completed */
        gx_bp_pop(p);
    }
}

/* the pipe context a call or vertex event carries: the caller (gx_begin_caller), the display list being run */
static inline void dec_ctx(const u32* c) {
    gx_begin_caller = (void*)c[0];
    gx_split_w_inlist = (int)c[1];
    gx_split_w_list = (const void*)c[2];
    gx_split_w_nbytes = c[3];
}

/* A cheap content hash of n vertices (Debug check of gxsplitref=2: record time against decode time). */
static u32 vert_hash(const GxVertex* v, u32 n) {
    const u32* p = (const u32*)v;
    u32 h = 2166136261u;
    for (u32 i = 0; i < n * (u32)(sizeof(GxVertex) / 4u); i++) {
        h = (h ^ p[i]) * 16777619u;
    }
    return h;
}

static void dec_one_body(const u32* e, u32 kind);

/* plmap (port3ds/plist.h): the item of a state event with F_PL, after the event's words. The item's delta goes into the
 * words side's state with the version bumps and dirty classes the game side makes for it (gx_ret_apply_q), the item's
 * classes are put in force (the context step ran before the event: F_CTX), its batch is opened and closed, then the
 * after step. The same steps, in the same order, as the events of the GX path made. */
static struct {
    u32 items, vsbad;
} s_pl_w;
static void dec_pl(const u32* e) {
    const PlItem* it = (const PlItem*)e[7];
    u32 nw, dirty, fx;
    const u32* dl = gx_ret_state_delta(it->st, &nw, &dirty, &fx);
    int p = gx_bp_push(GBP_STATE);
    int ap_;
    GX_B2(S_APPLY, ap_ = gxrd_apply((u32*)&gx_split_w, dl, nw));
    if (ap_) {
        gx_split_w.version++;
        if (fx & GX_RET_FX_XF) {
            gx_split_w_xfv++;
        }
        if (fx & GX_RET_FX_VTX) {
            s_w_vtxv++;
        }
        if (fx & GX_RET_FX_VDESC) {
            gx_split_w_vdv++;
        }
        s_wdirty |= dirty;
    }
    gx_bp_pop(p);
    p = gx_bp_push(GBP_NCLS);
    gx_ret_w_cls((void*)it->cls);
    gx_bp_pop(p);
    if (gx_split_mode == 3) {
        dec_check(0); /* inline: the words side holds what the game side holds, the item's delta applied on both */
    }
    s_pl_w.items++;
    s_pl_w.vsbad += (u32)gx_dlcache_pl_w(e[8], e[9], s_w_vtxv);
    p = gx_bp_push(GBP_NAFTER);
    gx_ret_w_after(gx_ret_state_ctx(it->st));
    gx_bp_pop(p);
}

static int s_mac_in_w; /* words side: inside a macro event: the replayed draws run without a state compare each (S11) */
/* dec_one with gxbprof on (Debug): the event's time is filed under its bucket. Out of line: the decode thread's
 * hot path keeps only the branch. */
static __attribute__((noinline, cold)) void dec_one_prof(const u32* e, u32 kind) {
        const int b = kind == EV_IMM     ? GBP_IMM
                      : kind == EV_VERTS ? GBP_VERTS
                      : kind == EV_COPYTEX ? GBP_COPY
                      : kind == EV_COPYDISP ? GBP_DISP
                                            : bp_fn_bucket((GxSplitFn)e[1]);
        if (gx_split_dec) {
            const GxSplitFn fn = (GxSplitFn)e[1];
            bp_owner_set(kind == EV_IMM      ? BPO_IMM
                         : kind == EV_VERTS  ? BPO_VERTS
                         : kind == EV_COPYTEX ? BPO_COPY
                         : kind == EV_COPYDISP ? BPO_DISP
                         : fn == gx_nobj_w_nanim_fn() ? BPO_NANIM
                         : fn == w_macro ? BPO_MACRO
                                         : BPO_CALL);
        }
        const u64 imm_t0 = plat_ticks();
        const int p = gx_bp_push(b);
        dec_one_body(e, kind);
        gx_bp_pop(p);
        if (kind == EV_IMM && gx_split_dec) {
            const void* cl = (const void*)e[3];
            int i = 0;
            while (i < 9 && s_bp_imm[i].caller != NULL && s_bp_imm[i].caller != cl) {
                i++;
            }
            s_bp_imm[i].caller = cl;
            s_bp_imm[i].tk += plat_ticks() - imm_t0;
            s_bp_imm[i].n++;
            s_bp_imm[i].nv += e[2];
        }
        s_bp_own = -1;
        if (kind == EV_COPYDISP && gx_split_dec && ++s_bp_frames >= s_bp_win) {
            bp_log();
            s_bp_t = plat_ticks(); /* the log's own time is charged to nothing */
            s_bp_w = plat_gpu_words_now();
            if (s_pm_ok) {
                pm_read_to(-1);
            }
        }
        return;
}

static __attribute__((noinline, cold)) void dec_state_prof(const u32* e, u32 n, u32 fl) {
    if (fl & F_PL) {
        bp_owner_set(BPO_MAP);
    }
    const int p = gx_bp_push(GBP_STATE);
    dec_state(e, n, fl);
    gx_bp_pop(p);
    if (fl & F_PL) {
        dec_pl(e);
        bp_charge();
        s_bp_own = -1;
    }
}

static void dec_one(const u32* e) {
    const u32 kind = e[0] >> 24, n = e[0] & 0xFFFFu, fl = e[0] >> 16 & 0xFFu;
    u32 flx = fl;
    if (flx != 0 && __builtin_expect(port_abl_nmapw & 2, 0) && gx_perf_frame_no() >= 700u) {
        flx = 0; /* nmapwc: the context and after marks are skipped */
    }
    if (fl != 0 && flx != 0 && !(__builtin_expect(s_abl & 16, 0) && gx_perf_frame_no() >= 800u)) {
        /* nmap steps that came before this entry (program order): the last item's after step, then the next item's
         * context (the state it reads is the words side's state now) */
        if (fl & (F_AFTER0 | F_AFTER1)) {
            const int p = gx_bp_push(GBP_NAFTER);
            gx_ret_w_after((fl & F_AFTER1) != 0);
            gx_bp_pop(p);
        }
        if (fl & F_CTX) {
            const int p = gx_bp_push(GBP_NCTX);
            gx_ret_w_ctx();
            gx_bp_pop(p);
        }
    }
    if (kind == EV_STATE) {
        if (__builtin_expect(s_abl & 32, 0) && gx_perf_frame_no() >= 800u) {
            return; /* gxsplitabl=32 (with 16; Debug, timing only): the state events are not decoded either */
        }
        if (__builtin_expect(gx_bp_on, 0)) {
            dec_state_prof(e, n, fl);
            return;
        }
        dec_state(e, n, fl);
        if (fl & F_PL) {
            dec_pl(e);
        }
        return;
    }
    if (__builtin_expect(gx_bp_on, 0)) {
        dec_one_prof(e, kind);
        return;
    }
    dec_one_body(e, kind);
}

static __attribute__((noinline, cold)) void dec_vref_check(const u32* e, const GxVertex* rv) {
    if (vert_hash(rv, e[2]) != e[4 + CTX_W] && s_st.vrefbad++ < 8) {
        PLOG_E("gxsplitref: vertices %p x%lu changed before the words side read them (frame %lu)", (void*)rv,
               (unsigned long)e[2], (unsigned long)gx_perf_frame_no());
    }
}

static void dec_one_body(const u32* e, u32 kind) {
    if (__builtin_expect(s_abl & 16, 0) && kind != EV_COPYTEX && kind != EV_COPYDISP && gx_perf_frame_no() >= 800u) {
        s_k = 1; /* gxsplitabl=16 (Debug, timing only): from frame 800 the draws are not decoded; every answer is "drawn" */
        return;
    }
    if ((gx_split_mode == 3 || s_stateev == 2) && kind != EV_CALLNS && !s_mac_in_w) {
        dec_check(kind == EV_COPYTEX || kind == EV_COPYDISP);
    }
    switch (kind) {
    case EV_IMM:
        gx_begin_caller = (void*)e[3];
        gx_split_w_inlist = 0; /* imm_direct runs only outside a display list */
        {
            /* the 4-byte slot values back into pipe slots (the converter reads at most 4 bytes of a slot) */
            const u32 ns = e[4], spw = e[1] >> 16;
            const u8 prim = (u8)e[1], fmt = (u8)(e[1] >> 8);
            const u32* v = e + 5;
            for (u32 i = 0; i < ns; i++) {
                s_slots[i].u32 = v[i];
            }
            if (spw != 0) {
                gx_split_span_apply(v + ns, spw); /* the indexed attributes read the copies made on the game side */
            }
            s_k = gx_draw_imm_fl(prim, fmt, s_slots, e[2]);
            if (s_k == GXI_CPU || s_k == GXI_OLD) {
                /* the CPU path: decided and drawn here, the game side only learns that it is drawn */
                const int p = gx_bp_push(GBP_CPU);
                gx_imm_cpu_w(prim, fmt, s_slots, e[2], s_k == GXI_OLD);
                gx_bp_pop(p);
                s_k = GXI_DONE;
            }
            if (spw != 0) {
                gx_split_span_restore();
            }
        }
        break;
    case EV_CALL:
    case EV_CALLNS:
        if (__builtin_expect(e[1] - 0x00100000u >= 0x07F00000u, 0)) {
            /* a call event whose function is outside the program's code: a stream fault, a log line instead of a jump */
            plat_fatal("gxsplit: call event fn %08lx at ring %lu (frame %lu)", (unsigned long)e[1],
                       (unsigned long)(e - s_ring), (unsigned long)gx_perf_frame_no());
        }
        dec_ctx(e + 2);
        s_k = (int)((GxSplitFn)e[1])(e + CALL_HDR_W);
        break;
    case EV_VERTS:
        dec_ctx(e + 3);
        if (e[1] & VREF_FLAG) {
            /* by reference: the entry's own vertices (stable until its free, which waits for this event) */
            const GxVertex* rv = (const GxVertex*)e[3 + CTX_W];
            if (__builtin_expect(e[1] & VREF_CHECK, 0)) {
                dec_vref_check(e, rv);
            }
            gx_draw_vertices((u8)e[1], rv, e[2]);
        } else {
            gx_draw_vertices((u8)e[1], (const GxVertex*)(e + 3 + CTX_W), e[2]);
        }
        break;
    case EV_COPYTEX: gx_copy_tex_w((void*)e[1], (GXBool)e[2]); break;
    case EV_COPYDISP: gx_copy_disp_w((GXBool)e[1], (const void*)e[2]); break;
    default: plat_fatal("gxsplit: event kind %lu at %lu", (unsigned long)kind, (unsigned long)(e - s_ring));
    }
}

/* The entry at s_rd: decoded, s_rd past it. Returns 0 for a wrap marker (s_rd moved to the ring's start). */
static inline void dec_next(void) {
    const u32* e = s_ring + (s_rd & s_mask);
    if (__builtin_expect(e[0] >> 24 == EV_WRAP, 0)) {
        s_rd += s_cap - (s_rd & s_mask);
        return;
    }
    const u32 n = e[0] & 0xFFFFu;
    /* PLD (ARM11: no stream prefetcher): the lines the game cores wrote, which sit in their L1 or the L2, are requested
     * before the decode needs them: the rest of this entry (it is read from word 2 on) and the head of the next */
    __builtin_prefetch(e + 8);
    __builtin_prefetch(e + 16);
    __builtin_prefetch(s_ring + ((s_rd + n) & s_mask));
    dec_one(e);
    s_rd += n;
}

/* Inline: every event written so far is decoded (on this thread, now). */
static void ring_drain(void) {
    if (s_rd == s_wr) {
        return;
    }
    gx_split_dec = 1;
    gx_wp = &gx_split_w;
    while (s_rd != s_wr) {
        dec_next();
    }
    gx_wp = &gx;
    gx_split_dec = 0;
}

/* ---- The decode thread (gxsplit=1) ---- */

#define DEC_STACK (128u * 1024u)

static PlatThread* s_dec_thread;
static volatile int s_dec_quit; /* gx_split_stop: 1 = the decode thread returns once the ring is empty; 2 = at the next event (the GPU is closed: the rest is dropped) */

static __attribute__((noinline, cold)) void dec_bp_begin(u64 t0) {
    s_bp_t = t0; /* the sleep is charged to nothing */
    s_bp_w = plat_gpu_words_now();
    if (s_pm_ok) {
        pm_read_to(-1);
    }
}
static __attribute__((noinline, cold)) void dec_bp_end(void) {
    bp_charge(); /* the loop and its spins: GBP_IDLE */
}

static void dec_main(void* arg) {
    (void)arg;
    gx_split_dec = 1;
    for (;;) {
        u32 w = load_sc(&s_wr_pub);
        if (w == s_rd && s_dec_quit) {
            return;
        }
        if (w != s_rd) {
            u64 t0 = plat_ticks();
            u32 nev = 0;
            plat_pmu_begin(PLAT_PMU_DECODE); /* pmu=N: this thread's counters over the wake (core 2) */
            if (__builtin_expect(gx_bp_on, 0)) {
                dec_bp_begin(t0);
            }
            for (;;) {
                u32 pk = 0;
                while (s_rd != w) {
                    if (__builtin_expect(__atomic_load_n(&s_dec_quit, __ATOMIC_RELAXED) == 2, 0)) {
                        return; /* exit with the GPU closed: no more work, nothing waits for the GPU any more */
                    }
                    dec_next();
                    nev++;
                    /* per event: a relaxed read of the request (no barrier; ARMv6 turns a SEQ_CST load into a barrier before
                     * and after it) and a release store of the read index (one barrier: the reads of the entry are done
                     * before the game may write over it). A request seen late is seen at the next event or at the end of
                     * the run, where the SEQ_CST pair below catches it. */
                    if (__atomic_load_n(&s_want_on, __ATOMIC_RELAXED)) {
                        __atomic_store_n(&s_rd_pub, s_rd, __ATOMIC_RELEASE); /* after the decode: the game may write over the entry now */
                        if (reached(s_rd, load_sc(&s_want_pos)) && __atomic_exchange_n(&s_want_on, 0, __ATOMIC_SEQ_CST)) {
                            plat_event_signal(s_ev_done);
                        }
                    } else if (++pk >= s_pub) {
                        /* switch gxsplitpub (S8): the read index every N events (and below at the end of a run, and
                         * at once while the game waits); 0/1: after every event */
                        pk = 0;
                        __atomic_store_n(&s_rd_pub, s_rd, __ATOMIC_RELEASE);
                    }
                }
                store_sc(&s_rd_pub, s_rd);
                /* a short spin before the sleep: the game thread writes the next events soon */
                /* relaxed polls (a plain load each, no barrier); one acquire fence once a change shows, so the entry reads
                 * below see the game's writes */
                const u64 ts0 = plat_ticks();
                u32 k = 0;
                while ((w = __atomic_load_n(&s_wr_pub, __ATOMIC_RELAXED)) == s_rd && ++k < s_spin) {
                }
                __atomic_thread_fence(__ATOMIC_ACQUIRE);
                __atomic_fetch_add(&s_d_spin, plat_ticks() - ts0, __ATOMIC_RELAXED);
                if (w == s_rd) {
                    w = load_sc(&s_wr_pub); /* the last look before the sleep: sequentially consistent */
                    if (w == s_rd) {
                        break;
                    }
                }
            }
            if (__builtin_expect(gx_bp_on, 0)) {
                dec_bp_end();
            }
            plat_pmu_end(PLAT_PMU_DECODE);
            __atomic_fetch_add(&s_d_busy, plat_ticks() - t0, __ATOMIC_RELAXED);
            __atomic_fetch_add(&s_d_events, nev, __ATOMIC_RELAXED);
            continue;
        }
        if (load_sci(&s_want_on) && __atomic_exchange_n(&s_want_on, 0, __ATOMIC_SEQ_CST)) {
            plat_event_signal(s_ev_done); /* (a wait for a position already reached) */
        }
        store_sci(&s_sleeping, 1);
        if (load_sc(&s_wr_pub) != s_rd) {
            store_sci(&s_sleeping, 0);
            continue;
        }
        __atomic_fetch_add(&s_d_sleeps, 1u, __ATOMIC_RELAXED);
        while (!plat_event_wait_timeout(s_ev_work, 200000000LL) && load_sc(&s_wr_pub) == s_rd && !s_dec_quit) {
        }
        store_sci(&s_sleeping, 0);
    }
}

/* Exit path (plat_quit): ends the decode thread and joins it (bounded). A no-op when it never ran. */
void gx_split_stop(void) {
    if (s_dec_thread == NULL) {
        return;
    }
    /* The GPU is closed (a hung or suspended exit opened the fences first): drop the rest of the ring so the thread ends
     * within one event; else it drains the ring (the game thread parked, the ring is short). */
    __atomic_store_n(&s_dec_quit, plat_gpu_is_closed() ? 2 : 1, __ATOMIC_RELEASE);
    plat_event_signal(s_ev_work);
    plat_thread_join(s_dec_thread);
    s_dec_thread = NULL;
}

/* Game side: the events written so far are visible to the decode thread (woken only if it sleeps). */
static inline void publish(void) {
    store_sc(&s_wr_pub, s_wr);
    if (load_sci(&s_sleeping) && __atomic_exchange_n(&s_sleeping, 0, __ATOMIC_SEQ_CST)) {
        plat_event_signal(s_ev_work);
    }
}

/* Game side: waits until the decode thread has decoded everything before ring position pos. Bounded: a spin, then
 * sleeps of 50 ms with a timeout; 3 s without progress is fatal. */
static void wait_pos(u32 pos) {
    if (reached(load_sc(&s_rd_pub), pos)) {
        return;
    }
    for (u32 k = 0; k < s_spin; k++) {
        if (reached(load_sc(&s_rd_pub), pos)) {
            return;
        }
    }
    s_st.sleeps++;
    const u64 t0 = plat_ticks();
    store_sc(&s_want_pos, pos);
    store_sci(&s_want_on, 1);
    u32 last = load_sc(&s_rd_pub), stuck = 0;
    u32 own0 = plat_owned_ms();
    u32 gpu_ms = 0; /* ms the decode thread spent in a GPU fence wait (that wait has its own recovery bounds) */
    while (!reached(load_sc(&s_rd_pub), pos)) {
        if (plat_exit_active()) {
            store_sci(&s_want_on, 0);
            return; /* the exit controller runs: no fatal inside an exit (the decode thread is stopped by it) */
        }
        if (!plat_event_wait_timeout(s_ev_done, 50000000LL)) {
            const u32 now = load_sc(&s_rd_pub);
            /* A decode thread inside the GPU fence wait (the frame end waits for a hung GPU: 2 s timeout, hang dump, up to
             * 3 resets, then the watchdog) is not lost. Its time does not count here; 30 s of it is the hard cap. */
            const int in_gpu = plat_gpu_fence_waiting();
            gpu_ms += in_gpu ? 50u : 0u;
            stuck = now == last ? (in_gpu ? stuck : stuck + 1) : 0;
            last = now;
            /* 3 s of OWNED time without progress outside GPU fence waits (HOME and sleep do not count) */
            if ((stuck >= 60 && plat_owned_ms() - own0 >= 3000u + gpu_ms) || gpu_ms >= 30000u) {
                plat_fatal("gxsplit: the decode thread is stuck at %lu (waiting for %lu, written %lu, %lu ms in a gpu fence wait)",
                           (unsigned long)now, (unsigned long)pos, (unsigned long)s_wr, (unsigned long)gpu_ms);
            }
            store_sci(&s_want_on, 1); /* (the decode thread may have taken it for an earlier position) */
        }
    }
    store_sci(&s_want_on, 0);
    s_st.t_wait += plat_ticks() - t0;
}

/* ---- Game side (write) ---- */

/* Room for nw words at the write index. Inline: the ring is drained (decoded) when it has none. Threaded: the game
 * waits for the decode thread (bounded). An entry never crosses the ring's end: the rest is skipped (EV_WRAP). */
static u32* ring_reserve(u32 nw) {
    if (s_prer) {
        s_prer = 0; /* stateev: the state event before this draw reserved the room for both */
        return s_ring + (s_wr & s_mask);
    }
    const u32 off = s_wr & s_mask;
    const u32 pad = off + nw > s_cap ? s_cap - off : 0;
    if (!gx_split_thr) {
        if (pad != 0 || s_wr + nw - s_rd > s_cap) {
            ring_drain();
            s_st.wraps += pad != 0;
        }
    } else if (s_stateev ? !reached(s_rd_seen + s_cap, s_wr + pad + nw) && !reached((s_rd_seen = __atomic_load_n(&s_rd_pub, __ATOMIC_RELAXED)) + s_cap, s_wr + pad + nw)
                         : !reached(s_rd_pub + s_cap, s_wr + pad + nw)) {
        s_st.fullw++;
        publish();
        const u64 tf = plat_ticks();
        wait_pos(s_wr + pad + nw - s_cap);
        s_st.t_full += plat_ticks() - tf;
    }
    if (pad != 0) {
        s_ring[off] = HDR(EV_WRAP, 0);
        s_wr += pad;
        if (!gx_split_thr) {
            s_rd = s_wr; /* drained above */
        } else {
            s_st.wraps++;
        }
    }
    u32* const p = s_ring + (s_wr & s_mask);
    return p;
}

static inline __attribute__((always_inline)) void ring_commit_x(u32* e, u32 kind, u32 nw, int pub) {
    if (nw & 1u) {
        e[nw++] = 0; /* events stay 8-byte aligned; a state event's pad word is an empty run */
    }
    e[0] = HDR(kind, nw) | s_pflags << 16; /* pending nmap steps run first */
    s_pflags = 0;
    s_wr += nw;
    s_st.ev[kind]++;
    s_st.bytes[kind] += nw * 4u;
    if (gx_split_thr && pub) {
        publish();
        if (__builtin_expect(s_stateev == 2, 0) && kind != EV_STATE) {
            wait_pos(s_wr); /* verify: the game thread stands still while the decode thread checks this draw's state */
        }
    }
}

static void ring_commit(u32* e, u32 kind, u32 nw) { ring_commit_x(e, kind, nw, 1); }

/* stateev: the state event written before a draw is not published alone (its draw event's commit publishes both). A
 * draw that does not follow (abort, fallback) publishes what is written. */
static inline void st_unpend(void) {
    if (s_stateev && gx_split_thr) {
        s_prer = 0;
        publish();
    }
}

/* After a commit: inline, decoded now; threaded, `sync`: the game waits for the decode (its answer, or its reads of
 * game memory by reference). */
static inline void ring_done(int sync) {
    if (!gx_split_thr) {
        ring_drain();
    } else if (sync) {
        s_st.syncs++;
        wait_pos(s_wr);
    }
}

u32* gx_split_wd_slow(void) {
    if (!gx_split_dec) {
        if (gx_split_thr) {
            return &gx_dirty; /* threaded, game thread: carried to the words side by the next state event */
        }
        /* inline: a direct (not converted) draw reads the words side's dirty word: it takes the game side's bits, and
         * the next state event carries those classes to gx_split_w */
        const u32 d = gx_dirty;
        if (d != 0) {
            s_wdirty |= d;
            s_pend |= d;
            gx_dirty = 0;
            s_st.takes++;
        }
    }
    return &s_wdirty;
}

/* The state event being built: the ring position, the open run, the end (exclusive) of the last run, the words written. */
typedef struct {
    u32* e;
    u32 n, run, end, words;
} SE;

/* Words [w0, w1) of GxState copied into the event as one run (a run that starts where the last one ended extends it;
 * words an earlier range wrote are skipped). */
static inline void words_put(SE* s, u32 w0, u32 w1) {
    if (w0 < s->end) {
        w0 = s->end;
    }
    if (w0 >= w1) {
        return;
    }
    if (w0 != s->end || s->run == 0) {
        s->run = s->n++;
        s->e[s->run] = w0 << 16;
    }
    const u32 k = w1 - w0;
    if (__builtin_expect(s_stat, 0)) {
        sc_words(w0, w1);
    }
    s->e[s->run] += k;
    u32* d = s->e + s->n;
    const u32* g = (const u32*)&gx + w0;
    u32 w = k;
    if (__builtin_expect(s_abl & 4, 0) && gx_perf_frame_no() >= 800u) {
        w = 0; /* gxsplitabl=4 (Debug, timing only, with 16): from frame 800 the runs are written, the state words are not copied */
    }
    u32 i = 0;
    for (; i + 4u <= w; i += 4u) { /* four words per pass: one ldm/stm-sized step */
        const u32 a0 = g[i], a1 = g[i + 1u], a2 = g[i + 2u], a3 = g[i + 3u];
        d[i] = a0;
        d[i + 1u] = a1;
        d[i + 2u] = a2;
        d[i + 3u] = a3;
    }
    for (; i < w; i++) {
        d[i] = g[i];
    }
    s->n += k;
    s->end = w1;
    s->words += k;
}

/* Cold arms of state_event_i, outlined (docs/PORT_3DS_ICACHE_CORE0.md, option A): the first event and the events after a
 * reset send every word; the copy fields join the marked words; the gxsplitstat counters. Same code as before, in their own
 * functions so the hot path keeps its bytes in the I-cache. */
static __attribute__((noinline, cold)) void se_full_words(u32* sm, u32* cm) {
    sm[0] = ~0u;
    sm[1] = ~0u >> (64u - GX_WM_WORDS);
    for (u32 i = 0; i < GX_WM_WORDS; i++) {
        cm[i] = ~0u;
    }
    cm[GX_WM_WORDS - 1u] = GX_NWORDS % 32u == 0 ? ~0u : (1u << (GX_NWORDS % 32u)) - 1u;
}

static __attribute__((noinline, cold)) void se_copy_words(u32* sm, u32* cm) {
    /* The copy fields join the marked words. A run of their own after the marked ones would be cut by words_put,
     * which skips what lies below the end of the last run: the setters' marks above the copy fields (the widened
     * proj_g, vp_g, wide) made it drop them (gxsplit=3 mismatch at frame 1, state byte 4958). */
    for (u32 w = s_rw_copy; w < GX_NWORDS; w++) {
        const u32 g = w >> 5;
        if ((sm[g >> 5] & 1u << (g & 31u)) == 0) {
            sm[g >> 5] |= 1u << (g & 31u);
            cm[g] = 0;
        }
        cm[g] |= 1u << (w & 31u);
    }
}

static __attribute__((noinline, cold)) void se_stat_event(void) {
    s_sc.ev++;
    s_sc.evsame += s_sc_diff == 0;
    const u32 nr = (u32)__builtin_popcount(s_sc_regs);
    s_sc.evcls[nr <= 1 ? 0 : nr == 2 ? 1 : nr <= 4 ? 2 : 3]++;
    s_sc_diff = 0;
    s_sc_regs = 0;
}

/* The state event for what changed since the last one (none when nothing did). `copy`: a copy event follows, which
 * reads the copy fields (they are sent with it and with the first event only). Only the words the setters marked
 * (gx_wm) are copied, as runs; a single unmarked word between two marked ones is copied too (one run word less). No
 * comparison against the words side: a marked word that came back to its old value is sent again (rare). */
static void state_event_i(int copy, u32 dnw) {
    const u32 d = gx_dirty, cls = d | s_pend;
    const u32 xfv = gx_xf_version, vtxv = gx_vtx_version, ver = gx.version;
    const u64 vdv = gx_vdesc_ver;
    const int full = s_full;
    s_full = 0;
    u32 sm[2] = {gx_wsum[0], gx_wsum[1]};
    gx_wsum[0] = gx_wsum[1] = 0;
    u32 cm[GX_WM_WORDS];
    for (u32 h = 0; h < 2u; h++) {
        for (u32 t = sm[h]; t != 0; t &= t - 1) {
            const u32 i = h * 32u + (u32)__builtin_ctz(t);
            cm[i] = gx_wm[i];
            gx_wm[i] = 0;
        }
    }
    if (__builtin_expect(s_abl & 1, 0) && !full && gx_perf_frame_no() >= 800u) {
        return; /* timing only: the words side keeps the state it has */
    }
    if ((sm[0] | sm[1]) == 0 && !full && !copy && d == 0 && cls == 0 && ver == s_m_ver && xfv == s_m_xfv && vtxv == s_m_vtxv &&
        vdv == s_m_vdv && s_pcls == NULL) {
        return; /* nothing for the words side */
    }
    if (__builtin_expect(full, 0)) {
        se_full_words(sm, cm);
    }
    if (copy && !full) {
        se_copy_words(sm, cm);
    }
    const u32 comb = s_stateev && dnw != 0 && STATE_MAX_W + dnw <= s_evmax ? dnw : 0;
    u32* e = ring_reserve(STATE_MAX_W + comb);
    const u32 hdr = (s_pflags & F_PL) ? EV_PL_HDR : EV_STATE_HDR;
    SE se = {e, hdr, 0, 0, 0};
    for (u32 h = 0; h < 2u; h++) {
        for (u32 t = sm[h]; t != 0; t &= t - 1) {
            const u32 i = h * 32u + (u32)__builtin_ctz(t);
            u32 b = cm[i];
            b |= (b << 1) & (b >> 1); /* a single hole between two marked words */
            while (b != 0) {
                const u32 s0 = (u32)__builtin_ctz(b);
                const u32 r = ~(b >> s0);
                const u32 len = r == 0 ? 32u - s0 : (u32)__builtin_ctz(r);
                b = len + s0 >= 32u ? 0 : b & (~0u << (s0 + len));
                words_put(&se, i * 32u + s0, i * 32u + s0 + len);
            }
        }
    }
    s_st.rw += se.words;
    if (__builtin_expect(s_stat, 0)) {
        se_stat_event();
    }
    e[1] = d;
    e[2] = xfv;
    e[3] = vtxv;
    e[4] = (u32)vdv;
    e[5] = (u32)(vdv >> 32);
    e[6] = ver;
    e[7] = (u32)s_pcls;
    if (hdr == EV_PL_HDR) {
        e[8] = s_pl_tok;
        e[9] = s_pl_tg;
    }
    if (s_pcls != NULL) {
        if (s_pcls_ver != ver || s_pcls_xfv != xfv) {
            s_st.clslate++; /* GX state changed between gx_ret_classes and this event: the classes see it */
        }
        s_pcls = NULL;
    }
    gx_dirty = 0;
    s_pend = 0;
    s_m_xfv = xfv;
    s_m_vtxv = vtxv;
    s_m_vdv = vdv;
    s_m_ver = ver;
    if (comb != 0) {
        ring_commit_x(e, EV_STATE, se.n, 0);
        s_prer = 1;
        s_st.mrg++;
        return;
    }
    ring_commit(e, EV_STATE, se.n);
}

/* Debug gxsplitstat=1: the game thread's ticks in state events and in immediate events (S12 measurement) */
static u64 s_tm_state, s_tm_imm;
static u32 s_tn_state, s_tn_imm;
static void state_event_n(int copy, u32 dnw) {
    if (__builtin_expect(port_gp_sub, 0)) { /* gameprof sub-scope x.stateev (inside a sampled anim node or map object only) */
        const int gp = port_gp_sub_open(GPS_X_STATEEV);
        state_event_i(copy, dnw);
        if (gp) {
            port_gp_end();
        }
        return;
    }
    if (__builtin_expect(s_stat, 0)) {
        const u64 t0 = plat_ticks();
        state_event_i(copy, dnw);
        s_tm_state += plat_ticks() - t0;
        s_tn_state++;
        return;
    }
    state_event_i(copy, dnw);
}
static inline void state_event(int copy) { state_event_n(copy, 0); }

/* The pipe context of the game side now: gx_begin_caller, the display list being run. */
static inline void put_ctx(u32* c) {
    c[0] = (u32)gx_begin_caller;
    gx_pipe_ctx_g(c + 1);
}

/* ---- Sync calls by reference (threaded: the oversize draws; the game thread waits, so the words side may read the
 * game's memory in place) ---- */

static u32 w_imm_ref(const u32* a) {
    const PPCWGPipe* sl = (const PPCWGPipe*)a[2];
    const u8 prim = (u8)a[0], fmt = (u8)a[1];
    int k = gx_draw_imm_fl(prim, fmt, sl, a[3]);
    if (k == GXI_CPU || k == GXI_OLD) {
        gx_imm_cpu_w(prim, fmt, sl, a[3], k == GXI_OLD);
        k = GXI_DONE;
    }
    return (u32)k;
}

static u32 w_verts_ref(const u32* a) {
    gx_draw_vertices((u8)a[0], (const GxVertex*)a[1], a[2]);
    return 0;
}

u32 gx_split_sync(GxSplitFn fn, const u32* a, u32 n, int nostate) {
    u32* d = gx_split_call_open(fn, n, nostate | GXS_SYNC);
    if (d == NULL) {
        plat_fatal("gxsplit: a sync call of %lu words does not fit", (unsigned long)n);
    }
    for (u32 i = 0; i < n; i++) {
        d[i] = a[i];
    }
    return gx_split_call_close(n);
}

/* nslots: the pipe slots the game wrote for the primitive (0: not known, the plan says). */
static int gx_split_imm_i(u8 prim, u8 fmt, const PPCWGPipe* sl, u32 n, u32 nslots) {
    if (n == 0) {
        return GXI_NONE;
    }
    if (__builtin_expect(s_abl & 128, 0) && gx_perf_frame_no() >= 800u) {
        return GXI_DONE; /* gxsplitabl=128 (Debug, timing only, with 48): no immediate event at all */
    }
    if (gx_draw_imm_old_g()) {
        return GXI_OLD; /* the game side's flags: the GxVertex path (direct) */
    }
    gx_batch_flush(); /* an open batch (direct route) draws before this one */
    u32 ns = nslots;
    if (ns == 0) {
        ns = n * gx_imm_plan_slots_g(fmt);
    }
    const u32 nw = 5u + ns;
    const u32 spmax = gx_imm_spans_any() ? GX_SPLIT_SPAN_MAX_W : 0u;
    /* colour 1 from an array: the CPU path reads it, the span copy does not hold it (by reference, threaded) */
    const int clr1 = gx.vtx_desc[GX_VA_CLR1] >= GX_INDEX8;
    if (ns > SLOT_MAX || nw + spmax + 1u > s_evmax || (gx_split_thr && clr1)) {
        s_st.big++;
        if (gx_split_thr) {
            const u32 a[4] = {prim, fmt, (u32)sl, n};
            s_st.refs++;
            gx_split_sync(w_imm_ref, a, 4, 0);
            return GXI_DONE;
        }
        flush_pending();
        return gx_draw_imm_fl(prim, fmt, sl, n); /* too large for the ring: direct (the ring is empty) */
    }
    state_event_n(0, nw + spmax + 1u);
    u32* e = ring_reserve(nw + spmax + 1u);
    e[2] = n;
    e[3] = (u32)gx_begin_caller;
    e[4] = ns;
    u32* d = e + 5;
    if (__builtin_expect(s_abl & 2, 0)) {
        ns = 0;
    }
    for (u32 i = 0; i < ns; i++) {
        d[i] = sl[i].u32; /* one 32-bit value per slot (a u8 or u16 write is in the low bytes) */
    }
    s_st.sw += ns;
    u32 spw = 0;
    if (spmax != 0) {
        /* the game may change the arrays before the words side reads them: the spans the draw indexes go along */
        spw = gx_imm_spans(fmt, sl, sizeof(PPCWGPipe), n, d + e[4], spmax);
        if (spw == ~0u) {
            st_unpend();
            s_st.big++;
            if (gx_split_thr) {
                const u32 a[4] = {prim, fmt, (u32)sl, n};
                s_st.refs++;
                gx_split_sync(w_imm_ref, a, 4, 1); /* (the state event is written already) */
                return GXI_DONE;
            }
            flush_pending(); /* the state event; the draw then goes direct with the ring empty */
            return gx_draw_imm_fl(prim, fmt, sl, n);
        }
        s_st.spw += spw;
    }
    e[1] = (u32)prim | (u32)fmt << 8 | spw << 16;
    ring_commit(e, EV_IMM, nw + spw);
    if (gx_split_thr) {
        return GXI_DONE; /* every answer of the words side is "drawn" (its CPU path included) */
    }
    ring_drain();
    return s_k;
}

int gx_split_imm(u8 prim, u8 fmt, const PPCWGPipe* sl, u32 n, u32 nslots) {
    if (__builtin_expect(s_stat, 0)) {
        const u64 t0 = plat_ticks();
        const u64 ts0 = s_tm_state;
        const int r = gx_split_imm_i(prim, fmt, sl, n, nslots);
        s_tm_imm += plat_ticks() - t0 - (s_tm_state - ts0); /* the state event inside is counted on its own */
        s_tn_imm++;
        return r;
    }
    return gx_split_imm_i(prim, fmt, sl, n, nslots);
}

/* ---- S5: call events, vertex events, spans, the direct-route count ---- */

u32* gx_split_call_open(GxSplitFn fn, u32 nw, int flags) {
    const int nostate = flags & GXS_NOSTATE;
    if (__builtin_expect(gx_split_dec, 0)) {
        plat_fatal("gxsplit: an event written while one decodes (%p)", (void*)fn);
    }
    if (nw + CALL_HDR_W + 1u > s_evmax) {
        s_st.big++;
        flush_pending();
        return NULL;
    }
    if (__builtin_expect(s_abl & 256, 0) && gx_perf_frame_no() >= 800u) {
        /* gxsplitabl=256 (Debug, timing only, with 48): the call's words are written, no state event, no entry */
        u32* e = ring_reserve(nw + CALL_HDR_W + 1u);
        s_co = e;
        s_cok = 0;
        s_cmax = nw;
        return e + CALL_HDR_W;
    }
    if (!nostate || s_pcls != NULL) {
        state_event_n(0, nw + CALL_HDR_W + 1u); /* (a no-state call still lets pending nmap classes run first) */
    }
    u32* e = ring_reserve(nw + CALL_HDR_W + 1u);
    e[1] = (u32)fn;
    put_ctx(e + 2);
    s_co = e;
    s_cok = nostate ? EV_CALLNS : EV_CALL;
    s_cmax = nw;
    s_csync = (flags & GXS_SYNC) != 0;
    return e + CALL_HDR_W;
}

u32 gx_split_call_close(u32 nw) {
    if (nw > s_cmax) {
        plat_fatal("gxsplit: call event of %lu words in %lu", (unsigned long)nw, (unsigned long)s_cmax);
    }
    if (__builtin_expect(s_cok == 0, 0)) {
        return 1; /* gxsplitabl=256 */
    }
    ring_commit(s_co, s_cok, nw + CALL_HDR_W);
    ring_done(s_csync);
    return (u32)s_k; /* threaded and not sync: not an answer (the caller ignores it) */
}

/* nmap (gx_ret.c) steps as marks, not events: the item's context runs on the words side before the next entry, with
 * the state written now; its classes run at the end of the next state event (forced if nothing changed); its after
 * step (touched: a delta wrote a context word) runs before the next entry. */
void gx_split_nmap_ctx(void) {
    state_event(0);
    s_pflags |= F_CTX;
}

void gx_split_nmap_cls(void* cls) {
    if (s_pcls != NULL) {
        state_event(0); /* the earlier item's classes first */
    }
    s_pcls = cls;
    s_pcls_ver = gx.version;
    s_pcls_xfv = gx_xf_version;
}

void gx_split_nmap_after(int touched) { s_pflags |= touched ? F_AFTER1 : F_AFTER0; }

/* plmap: the item as one state event (the words the game's setters marked, the item, its batch) and the item's delta
 * applied to `gx` here without marks: the words side applies the same delta from the event, so after it both sides
 * hold the same words and the versions the event's successors carry equal the ones this side counts. */
void gx_split_pl(const void* it, const GxRetState* st, u32 tok, u32 tg) {
    s_pl_tok = tok;
    s_pl_tg = tg;
    s_pcls = (void*)it;
    s_pcls_ver = gx.version;
    s_pcls_xfv = gx_xf_version;
    s_pflags |= F_PL;
    state_event(0);
    gx_ret_apply_q(st);
    s_m_ver = gx.version;
    s_m_xfv = gx_xf_version;
    s_m_vtxv = gx_vtx_version;
    s_m_vdv = gx_vdesc_ver;
    ring_done(0); /* inline: decoded now, while `gx` holds what the words side will */
}

void gx_split_pl_stats(u32* items, u32* vsbad) {
    *items = s_pl_w.items;
    *vsbad = s_pl_w.vsbad;
    s_pl_w.items = s_pl_w.vsbad = 0;
}

static u32 w_nop(const u32* a) {
    (void)a;
    return 0;
}

/* Before a direct route (inline): the pending nmap steps into the ring (and decoded), so they keep their place.
 * Threaded: written (the sync event that follows waits for them). */
static void flush_pending(void) {
    if (s_pcls != NULL) {
        state_event(0);
    }
    if (s_pflags != 0) {
        u32* e = ring_reserve(CALL_HDR_W);
        e[1] = (u32)w_nop;
        put_ctx(e + 2);
        ring_commit(e, EV_CALLNS, CALL_HDR_W);
    }
    if (!gx_split_thr) {
        ring_drain();
    }
}

void gx_split_call_abort(void) {
    st_unpend();
    s_st.big++;
    flush_pending();
    if (!gx_split_thr) {
        ring_drain(); /* the state event written before it; the direct route then finds the ring empty */
    }
}

int gx_split_ref_check(void) { return gx_split_ref == 2; }
void gx_split_ref_bad(void) {
    if (s_st.vrefbad++ < 8) {
        PLOG_E("gxsplitref: a kept vertex array differs from a fresh decode (frame %lu)", (unsigned long)gx_perf_frame_no());
    }
}

/* Debug gxsplitstat=1: the vertex events by game caller and display list (where the ring bytes come from) */
static struct {
    const void* caller;
    const void* list;
    u32 ev, bytes;
} s_vc[12];
static void verts_census(u32 bytes) {
    const void* c = gx_begin_caller;
    const void* l = NULL;
    u32 nb;
    if (gx_pipe_in_list()) {
        gx_pipe_cur_list(&l, &nb);
    }
    for (u32 i = 0; i < 12u; i++) {
        if (s_vc[i].caller == NULL || (s_vc[i].caller == c && s_vc[i].list == l)) {
            s_vc[i].caller = c;
            s_vc[i].list = l;
            s_vc[i].ev++;
            s_vc[i].bytes += bytes;
            return;
        }
    }
}

static GxMacro* s_rec; /* (the macro being recorded: see the S11 section) */
int gx_split_verts(u8 prim, const GxVertex* v, u32 n) {
    const u32 vw = (u32)(sizeof(GxVertex) / 4u) * n;
    _Static_assert(sizeof(GxVertex) % 4u == 0, "GxVertex in words");
    gx_batch_flush(); /* gx_draw_vertices' own first step: an open batch draws before this */
    if (__builtin_expect(s_stat, 0)) {
        verts_census(vw * 4u);
    }
    if (gx_verts_stable && s_ref_mode != 0 && s_rec == NULL) { /* (a macro template holds copies, not pointers) */
        /* stable vertices (kept by the game side: a cache entry's, or the pipe's list memo): the pointer goes, not the vertices. The entry is not
         * written while it lives, and freeing it waits for the words side (gx_split_fence in free_blob). */
        state_event_n(0, 5u + CTX_W + 1u);
        u32* r = ring_reserve(5u + CTX_W + 1u);
        r[1] = prim | VREF_FLAG | (s_ref_mode == 2 ? VREF_CHECK : 0u);
        r[2] = n;
        put_ctx(r + 3);
        r[3 + CTX_W] = (u32)v;
        r[4 + CTX_W] = s_ref_mode == 2 ? vert_hash(v, n) : 0u;
        s_st.vref++;
        s_st.refbytes += vw * 4u;
        ring_commit(r, EV_VERTS, 5u + CTX_W);
        return 1;
    }
    if (vw + 4u + CTX_W + 1u > s_evmax) {
        s_st.big++;
        if (gx_split_thr) {
            const u32 a[3] = {prim, (u32)v, n};
            s_st.refs++;
            gx_split_sync(w_verts_ref, a, 3, 0);
            return 1;
        }
        flush_pending();
        return 0;
    }
    state_event_n(0, vw + 4u + CTX_W);
    u32* e = ring_reserve(vw + 4u + CTX_W);
    e[1] = prim;
    e[2] = n;
    put_ctx(e + 3);
    memcpy(e + 3 + CTX_W, v, vw * 4u);
    ring_commit(e, EV_VERTS, vw + 3u + CTX_W);
    ring_done(0);
    return 1;
}

void gx_split_span_apply(const u32* sp, u32 nw) {
    u32 k = 0;
    for (u32 i = 0; i < nw && k < GX_VA_MAX_ATTR;) {
        const u32 a = sp[i], off = sp[i + 1], bytes = sp[i + 2];
        s_sp_attr[k] = (u8)a;
        s_sp_base[k] = gx_split_w.array_base[a];
        gx_split_w.array_base[a] = (const u8*)(sp + i + 3) - off; /* element `lo` is the copy's first */
        k++;
        i += 3u + (bytes + 3u) / 4u;
    }
    s_sp_n = k;
}

void gx_split_span_restore(void) {
    for (u32 k = s_sp_n; k-- > 0;) {
        gx_split_w.array_base[s_sp_attr[k]] = s_sp_base[k];
    }
    s_sp_n = 0;
}

void gx_split_direct_slow(const void* site) {
    static const void* s_sites[8];
    s_st.direct++;
    if (gx_split_thr) {
        s_st.foreign++; /* threaded: words-side code on the game thread (every draw must be an event) */
    }
    for (u32 i = 0; i < 8u; i++) {
        if (s_sites[i] == site) {
            return;
        }
        if (s_sites[i] == NULL) {
            s_sites[i] = site;
            if (gx_split_thr) {
                PLOG_E("gxsplit: words-side draw on the game thread from %p (frame %lu)", site,
                       (unsigned long)gx_perf_frame_no());
            } else {
                PLOG_I("gxsplit: direct-route draw from %p (frame %lu)", site, (unsigned long)gx_perf_frame_no());
            }
            return;
        }
    }
}

/* ---- S11: GX macro (port3ds/gx_macro.h; switch gxmacro, TEMPORARY) ----
 * The game side writes one call event per use of a macro (three passes of GX state and draws): the inputs (matrix, two
 * colours), the macro and its template. The template is the draw events the game side wrote the first use in a loop (the
 * old way, recorded as written: calls and vertex events; the state events left out), cut into the passes, with a
 * state marker (MAC_ST + pass) at the place each pass's state event stood. The words side (w_macro) applies each pass's
 * state to gx_split_w (the baked delta of the pass's constant calls, the pass's inputs: the same compare-and-store and
 * the same dirty classes and version bumps nmap's gx_ret_apply makes, once per pass that changed a word) and runs the
 * recorded events through dec_one_body. The game side applies the same three states to `gx` with no marks and no dirty
 * bits (the words side has them) and sets the versions of the last state event to its own: the next state event finds
 * nothing to send. A use is drawn this way only after a use of the same macro in the same loop was recorded (gx_macro_loop
 * starts a loop), so the cache entries and batches the template names are the ones the words side holds. */
#define MAC_ST 0x40u        /* template record kind: the state of pass (kind - MAC_ST) */
#define MAC_ARGS 16u        /* the event's words: macro, template, 12 matrix words, 2 colours */
#define MAC_POOL_W (64u * 1024u)
#define MAC_REG_MAX 16u
static int s_mac_on = -1;
static u32 s_mac_loop = 1;
static u32* s_tp;           /* the template pool (words); records are even, 8-byte aligned */
static u32 s_tp_used;
static GxMacro* s_mac_reg[MAC_REG_MAX];
static u32 s_mac_nreg;
static GxMacro* s_rec;      /* the macro being recorded */
static u32 s_rec_start, s_rec_mark[GXM_PASSES];
static u32 s_rec_cnt[5];    /* the counters that tell a recording used a route a replay cannot */
static GxRetArena* s_mac_arena;
static struct {
    u32 plays, recs, same, newt, rej, reset, nobake;
} s_mac_st;

int gx_macro_enabled(void) {
    if (s_mac_on < 0) {
        s_mac_on = 0;
        if (gx_split_mode != 0) {
            if (gx_ret_on() > 0) {
                s_mac_on = 1;
                PLOG_I("gxmacro=1: GX macros (shadow volumes) as one event each");
            } else {
                PLOG_W("gxmacro=1 needs nmap=1 (the bake): off");
            }
        }
    }
    return s_mac_on > 0;
}

void gx_macro_loop(void) {
    if (++s_mac_loop == 0) {
        s_mac_loop = 1;
    }
}

static inline u32 mac_pack(const u8* c) { return (u32)c[0] | (u32)c[1] << 8 | (u32)c[2] << 16 | (u32)c[3] << 24; }

/* Pass p's state into the state words st (gx or gx_split_w): the baked delta, then the pass's inputs (iw: 12 matrix words,
 * tev colour, material colour). 1 when a word changed (then *dirty and *fx hold what to mark and bump). */
static inline int memdiff(const void* a, const void* b, u32 n) { return !gx_mem_equal(a, b, n); } /* memcmp's 0/non-0 by word loads */

static u32 mac_apply(u8* st, const GxMacro* m, u32 p, const u32* iw, u32* dirty, u32* fx) {
    u32 ch = 0;
    if (m->bk[p] != NULL) {
        u32 nw, d, f;
        const u32* dl = gx_ret_state_delta(m->bk[p], &nw, &d, &f);
        if (gxrd_apply((u32*)(void*)st, dl, nw)) {
            ch = 1;
            *dirty |= d;
            *fx |= f;
        }
    }
    const u32 v = m->pass[p].vars;
    if (v & GXM_POSMTX0) {
        u8* d = st + offsetof(GxState, pos_mtx[0]);
        if (memdiff(d, iw, 48) != 0) {
            memcpy(d, iw, 48);
            ch = 1;
            *dirty |= GXD_CLIP;
            *fx |= GX_RET_FX_XF;
        }
    }
    if (v & GXM_TEVREG0) {
        const u32 c = iw[12];
        const GXColorS10 t = {(s16)(c & 0xFFu), (s16)(c >> 8 & 0xFFu), (s16)(c >> 16 & 0xFFu), (s16)(c >> 24)};
        u8* d = st + offsetof(GxState, tev_reg[GX_TEVREG0]);
        if (memdiff(d, &t, sizeof(t)) != 0) {
            memcpy(d, &t, sizeof(t));
            ch = 1;
            *dirty |= GXD_TEV;
        }
    }
    if (v & GXM_MATCOL0) {
        const u32 c = iw[13];
        const GXColor t = {(u8)c, (u8)(c >> 8), (u8)(c >> 16), (u8)(c >> 24)};
        u8* d = st + offsetof(GxState, mat[0]);
        if (memdiff(d, &t, sizeof(t)) != 0) {
            memcpy(d, &t, sizeof(t));
            ch = 1;
            *dirty |= GXD_CHAN;
        }
    }
    return ch;
}

/* Words side: the pass's state and what a changed state makes (the version counters are the event's copies). */
static void mac_state_w(const GxMacro* m, u32 p, const u32* iw) {
    u32 dirty = 0, fx = 0;
    if (mac_apply((u8*)&gx_split_w, m, p, iw, &dirty, &fx)) {
        gx_split_w.version++;
        if (fx & GX_RET_FX_XF) {
            gx_split_w_xfv++;
        }
        if (fx & GX_RET_FX_VTX) {
            s_w_vtxv++;
        }
        if (fx & GX_RET_FX_VDESC) {
            gx_split_w_vdv++;
        }
        s_wdirty |= dirty;
    }
}

static u32 w_macro(const u32* a) {
    const GxMacro* m = (const GxMacro*)a[0];
    const u32* t = (const u32*)a[1];
    const u32* iw = a + 2;
    const u32 total = t[0];
    s_mac_in_w = 1;
    for (u32 i = 1; i < total;) {
        const u32 kind = t[i] >> 24, len = t[i] & 0xFFFFu;
        if (kind >= MAC_ST && kind < MAC_ST + GXM_PASSES) {
            mac_state_w(m, kind - MAC_ST, iw);
        } else {
            dec_one_body(t + i, kind);
        }
        i += len;
    }
    s_mac_in_w = 0;
    return 0;
}

/* Game side: the same three states into `gx`, without marks or dirty bits; the versions of the last state event follow. */
static void mac_state_g(const GxMacro* m, const u32* iw) {
    for (u32 p = 0; p < GXM_PASSES; p++) {
        u32 dirty = 0, fx = 0;
        if (mac_apply((u8*)&gx, m, p, iw, &dirty, &fx)) {
            gx.version++;
            if (fx & GX_RET_FX_XF) {
                gx_xf_version++;
            }
            if (fx & GX_RET_FX_VTX) {
                gx_vtx_version++;
            }
            if (fx & GX_RET_FX_VDESC) {
                gx_vdesc_ver++;
            }
        }
    }
    s_m_ver = gx.version;
    s_m_xfv = gx_xf_version;
    s_m_vtxv = gx_vtx_version;
    s_m_vdv = gx_vdesc_ver;
}

static int mac_ok_now(void) {
    return gx_macro_enabled() && gx_split_game() && gx_set_mode.w == 0 && !gx_dl_recording() && !gx_bbox_active;
}

static void mac_pool_reset(void) {
    if (gx_split_thr) {
        publish();
        wait_pos(s_wr); /* every event that names a template is decoded */
    }
    for (u32 i = 0; i < s_mac_nreg; i++) {
        s_mac_reg[i]->tmpl = NULL;
        s_mac_reg[i]->loop = 0;
    }
    s_tp_used = 0;
    s_mac_st.reset++;
}

static void mac_counters(u32* c) {
    c[0] = s_st.syncs;
    c[1] = s_st.refs;
    c[2] = s_st.big;
    c[3] = s_st.direct;
    c[4] = s_st.fences;
}

int gx_macro_play(GxMacro* m, const GxMacroIn* in) {
    if (m->loop != s_mac_loop || m->tmpl == NULL || !mac_ok_now()) {
        return 0;
    }
    u32 iw[14];
    memcpy(iw, in->mtx, 48);
    iw[12] = mac_pack(in->tev);
    iw[13] = mac_pack(in->mat);
    gx_batch_flush(); /* the open batch ends here, as the first list call of the old way would end it */
    u32* a = gx_split_call_open(w_macro, MAC_ARGS, 0);
    if (a == NULL) {
        return 0;
    }
    a[0] = (u32)m;
    a[1] = (u32)m->tmpl;
    memcpy(a + 2, iw, sizeof(iw));
    gx_split_call_close(MAC_ARGS);
    mac_state_g(m, iw);
    if (gx_split_mode == 3) {
        dec_check(0); /* inline: the words side holds what the game side holds */
    }
    s_mac_st.plays++;
    return 1;
}

int gx_macro_rec_begin(GxMacro* m) {
    if (m->rej == s_mac_loop || m->baked == 2 || !mac_ok_now()) {
        return 0;
    }
    gx_pipe_reset();
    if (gx_prim_is_open()) {
        gx_end_open_primitive(__builtin_return_address(0));
    }
    gx_batch_flush();
    if (m->baked == 0) {
        if (!m->registered) {
            if (s_mac_nreg == MAC_REG_MAX) {
                m->baked = 2;
                return 0;
            }
            s_mac_reg[s_mac_nreg++] = m;
            m->registered = 1;
        }
        if (s_mac_arena == NULL) {
            s_mac_arena = gx_ret_arena_new();
        }
        m->baked = 1;
        for (u32 p = 0; p < GXM_PASSES; p++) {
            if (m->pass[p].state != NULL) {
                m->bk[p] = gx_ret_bake_state(s_mac_arena, m->pass[p].state, m->arg, 0);
                if (m->bk[p] == NULL) {
                    m->baked = 2; /* refused (state the calls read but do not write), or no room */
                    s_mac_st.nobake++;
                    PLOG_W("gxmacro: the bake of pass %lu was refused: this macro draws the old way", (unsigned long)p);
                    break;
                }
            }
        }
    }
    if (m->baked != 1) {
        return 0;
    }
    gx_batch_flush(); /* (a bake flushes too) */
    if (s_pcls != NULL) {
        state_event(0); /* the earlier item's classes, before the recording starts */
    }
    s_rec = m;
    s_rec_start = s_wr;
    for (u32 p = 0; p < GXM_PASSES; p++) {
        s_rec_mark[p] = s_wr;
    }
    mac_counters(s_rec_cnt);
    return 1;
}

void gx_macro_pass(GxMacro* m, int p) {
    if (s_rec == m && (u32)p < GXM_PASSES) {
        s_rec_mark[p] = s_wr;
    }
}

/* The template of the entries [start, end): the state events become pass markers, the draw events are copied (flags
 * cleared); out == NULL counts only. Returns the words (0: not a template: an event kind or a state event a replay
 * cannot take). */
static u32 mac_build(u32* out, u32 start, u32 end, const u32* marks) {
    int has_st[GXM_PASSES] = {0}, done[GXM_PASSES] = {0};
    for (u32 pos = start; pos != end;) {
        const u32* e = s_ring + (pos & s_mask);
        const u32 kind = e[0] >> 24, len = e[0] & 0xFFFFu;
        if (kind == EV_WRAP) {
            pos += s_cap - (pos & s_mask);
            continue;
        }
        if (kind == EV_STATE) {
            u32 q = 0;
            while (q + 1 < GXM_PASSES && (s32)(pos - marks[q + 1]) >= 0) {
                q++;
            }
            has_st[q] = 1;
        }
        pos += len;
    }
    u32 n = 1;
    u32 nextp = 0;
#define MAC_EMIT_ST(p)                     \
    do {                                   \
        if (out != NULL) {                 \
            out[n] = HDR(MAC_ST + (p), 2); \
            out[n + 1] = 0;                \
        }                                  \
        n += 2;                            \
        done[p] = 1;                       \
    } while (0)
    for (u32 pos = start; pos != end;) {
        const u32* e = s_ring + (pos & s_mask);
        const u32 kind = e[0] >> 24, len = e[0] & 0xFFFFu;
        if (kind == EV_WRAP) {
            pos += s_cap - (pos & s_mask);
            continue;
        }
        u32 q = 0;
        while (q + 1 < GXM_PASSES && (s32)(pos - marks[q + 1]) >= 0) {
            q++;
        }
        for (; nextp < q; nextp++) { /* the passes before this one: their markers stand before its entries */
            if (!done[nextp]) {
                MAC_EMIT_ST(nextp);
            }
        }
        if (kind == EV_STATE) {
            if (e[7] != 0) {
                return 0; /* nmap classes ride on it */
            }
            if (!done[q]) {
                MAC_EMIT_ST(q);
            }
        } else if (kind == EV_CALL || kind == EV_CALLNS || kind == EV_VERTS) {
            if (!has_st[q] && !done[q]) {
                MAC_EMIT_ST(q);
            }
            if (out != NULL) {
                memcpy(out + n, e, len * 4u);
                out[n] &= ~(0xFFu << 16);
            }
            n += len;
        } else {
            return 0;
        }
        pos += len;
    }
    for (u32 p = 0; p < GXM_PASSES; p++) {
        if (!done[p]) {
            MAC_EMIT_ST(p);
        }
    }
#undef MAC_EMIT_ST
    if (out != NULL) {
        out[0] = n;
    }
    return n;
}

void gx_macro_rec_end(GxMacro* m) {
    if (s_rec != m) {
        return;
    }
    s_rec = NULL;
    m->loop = 0;
    s_mac_st.recs++;
    u32 c[5];
    mac_counters(c);
    if (memcmp(c, s_rec_cnt, sizeof(c)) != 0 || s_wr - s_rec_start > s_cap / 2u) {
        s_mac_st.rej++;
        m->rej = s_mac_loop; /* a sync, by-reference or direct-route event is in it */
        return;
    }
    const u32 words = mac_build(NULL, s_rec_start, s_wr, s_rec_mark);
    if (words == 0 || words > MAC_POOL_W / 2u) {
        s_mac_st.rej++;
        m->rej = s_mac_loop;
        return;
    }
    if (s_tp == NULL) {
        s_tp = (u32*)memalign(8, MAC_POOL_W * 4u);
        if (s_tp == NULL) {
            s_mac_on = 0;
            return;
        }
    }
    if (s_tp_used + words > MAC_POOL_W) {
        mac_pool_reset();
    }
    u32* t = s_tp + s_tp_used;
    mac_build(t, s_rec_start, s_wr, s_rec_mark);
    if (m->tmpl != NULL && m->tmpl[0] == words && memcmp(m->tmpl, t, words * 4u) == 0) {
        s_mac_st.same++; /* the template in force is this one: no new pool words */
    } else {
        m->tmpl = t;
        s_tp_used += (words + 1u) & ~1u;
        s_mac_st.newt++;
    }
    m->loop = s_mac_loop;
}

void gx_split_copy_tex(void* dest, GXBool clear) {
    state_event(1);
    u32* e = ring_reserve(4);
    e[1] = (u32)dest;
    e[2] = clear;
    ring_commit(e, EV_COPYTEX, 3);
    ring_done(0);
}

u32 gx_split_gframe;     /* gxsplit=1: the frames the game thread ended (gx_perf_frame_no there) */
static int s_nofence = 0; /* gxnofence: the frame end does not wait for its own events (see gx_split_copy_disp) */
static int s_upk_due;     /* gxnofence: the previous frame's upkeep is due (its COPYDISP event is at s_pend_pos) */
static u32 s_pend_pos;
static u32 s_cd_wr;       /* the write index just after the last COPYDISP event (gxnofence) */

void gx_split_copy_disp(GXBool clear, const void* caller) {
    state_event(1);
    if (gx_split_thr && s_nofence && s_upk_due) {
        s_upk_due = 0;
        const u64 t0 = plat_ticks();
        wait_pos(s_pend_pos); /* the previous frame's end: done on the words side long ago */
        const u64 dt = plat_ticks() - t0;
        if (dt > PLAT_TICKS_PER_SEC / 100000u) { /* over 10 us: a real wait, counted */
            s_st.syncs++;
            gx_frame_fence_add(GXF_DRAWDONE, dt);
        }
        gx_dlcache_frame();
        gx_dlcache_form_finalize_prev();
    }
    u32* e = ring_reserve(4);
    e[1] = clear;
    e[2] = (u32)caller;
    ring_commit(e, EV_COPYDISP, 3);
    if (!gx_split_thr) {
        ring_drain();
        gx_dlcache_form_finalize(); /* the frame's batch runs (the words side's results are all in) */
        return;
    }
    /* threaded: the display-list cache's per-frame upkeep (gx_dlcache_frame, the batch forming) belongs to the game
     * thread (its tables are the game side's; inline and without gxsplit gx_perf_frame runs it) and reads results the
     * words side wrote while it decoded the frame (the form log).
     * gxnofence=0: the frame's end waits for the words side, then runs the upkeep for this frame.
     * gxnofence=1: the frame's end does not wait. The upkeep for the frame before runs here (it waited for that
     * frame's COPYDISP event, which the words side had a whole frame to reach: no wait in practice), before this
     * frame's event is written; this frame's form log is left to the words side and finalized one frame end later
     * (the game thread logs into the other of two sets). The frame counter the game thread reads is its own. */
    if (!s_nofence) {
        gx_split_gframe++;
        s_st.syncs++;
        const u64 t0 = plat_ticks();
        wait_pos(s_wr);
        gx_frame_fence_add(GXF_DRAWDONE, plat_ticks() - t0);
        gx_dlcache_frame();
        gx_dlcache_form_finalize();
        return;
    }
    gx_split_gframe++;
    s_cd_wr = s_wr;
    gx_dlcache_form_rotate(); /* (the previous frame's upkeep ran before this event was written) */
    s_upk_due = 1;
    s_pend_pos = s_wr;
}

/* ---- Fences ---- */

static int s_fwhy_n[GXF_COUNT];

void gx_split_fence(int why) {
    /* inline: every event is decoded already (the pending nmap marks go with the next entry, in their place) */
    if (!gx_split_thr || gx_split_dec) {
        return;
    }
    if (load_sc(&s_rd_pub) == s_wr) {
        return;
    }
    if (why == GXF_SYNC && s_nofence && s_cd_wr == s_wr) {
        /* the frame's own draw sync read (GXCopyDisp, GXSetDrawSync, GXReadDrawSync: nothing written since the frame's
         * end): the frame end waited for the frame before, which is the slack gxnofence gives. A read of any other
         * token, or later, waits as before. */
        return;
    }
    s_st.fences++;
    if ((unsigned)why < GXF_COUNT) {
        s_fwhy_n[why]++;
    }
    const u64 t0 = plat_ticks();
    publish();
    wait_pos(s_wr);
    gx_frame_fence_add(why, plat_ticks() - t0);
}

int gx_split_idle(void) { return !gx_split_thr || load_sc(&s_rd_pub) == s_wr; }

/* gx_opts_init (every gx_state_init): the switch once, and the next state event carries the whole state. */
void gx_split_ring_init(void) {
    static int s_done;
    s_full = 1;
    if (s_done) {
        return;
    }
    s_done = 1;
    int m = plat_switch_int("gxsplit", plat_path_sp());
    if (m != 1 && m != 2 && m != 3) {
        return;
    }
    int thr = m == 1;
    if (thr && !plat_is_new3ds()) {
        PLOG_W("gxsplit=1: no core 2 (not a New 3DS): inline (2)");
        thr = 0;
        m = 2;
    }
    const u32 bytes = thr ? RING_BYTES_THR : RING_BYTES_INLINE;
    if (thr) {
        /* a placement (heap by default): the game thread writes it on core 0, gxback reads it on core 2 */
        const int h = plat_place_register("gx split ring", bytes, 64, PLAT_PREFS(PLAT_TIER_HEAP), PLAT_PF_CPU_SHARED);
        s_ring = h >= 0 ? (u32*)plat_place_alloc(h, bytes, 64) : NULL;
    } else {
        s_ring = (u32*)memalign(8, bytes);
    }
    if (s_ring == NULL) {
        PLOG_W("gxsplit=%d ignored: no memory for the %lu KB ring", m, (unsigned long)(bytes / 1024u));
        return;
    }
    s_slots = (PPCWGPipe*)memalign(8, SLOT_MAX * sizeof(PPCWGPipe));
    if (s_slots == NULL) {
        PLOG_W("gxsplit=%d ignored: no memory for the slot buffer", m);
        return;
    }
    s_cap = bytes / 4u;
    s_mask = s_cap - 1u;
    s_evmax = s_cap / 2u < EV_LEN_MAX ? s_cap / 2u : EV_LEN_MAX;
    s_wr = s_rd = s_wr_pub = s_rd_pub = 0;
    s_abl = plat_debug() ? plat_switch_int("gxsplitabl", 0) : 0;
    s_stateev = thr && plat_debug() ? plat_switch_int("stateev", 0) : 0;
    s_rd_seen = 0;
    s_prer = 0;
    s_stat = plat_debug() ? plat_switch_int("gxsplitstat", 0) : 0;
    gx_imm_layout_init(); /* the shared conversion layout, before two threads read it */
    if (thr) {
        if (s_abl != 0) {
            PLOG_W("gxsplitabl=%d ignored with gxsplit=1 (inline timing tool)", s_abl);
            s_abl = 0;
        }
        const int sp = plat_switch_int("gxsplitspin", 4096);
        s_spin = sp < 0 ? 0 : (u32)sp;
        /* by reference is the plain path; gxsplitref=2 (Debug) adds the hash check */
        s_ref_mode = plat_debug() && plat_switch_int("gxsplitref", 1) == 2 ? 2 : 1;
        if (s_ref_mode != 0) {
            PLOG_I("gxsplitref=%d: stable vertex arrays go by reference%s", s_ref_mode, s_ref_mode == 2 ? " (hash checked)" : "");
        }
        s_nofence = plat_switch_int("gxnofence", 0) != 0; /* TEMPORARY (docs/PORT_3DS_SWITCHES.md) */
        const int pb = plat_switch_int("gxsplitpub", 0);
        s_pub = pb <= 1 ? 1u : (u32)pb;
        int bp = plat_debug() ? plat_switch_int("gxbprof", 0) : 0;
        const int bp2 = plat_debug() ? plat_switch_int("gxbprof2", 0) : 0;
        if (bp2 > 0) {
            if (bp <= 0) {
                bp = bp2; /* the second level needs the first */
            }
            gx_bp2_on = 1;
            plat_gpu_p2_begin_fn = b2_plat_begin;
            plat_gpu_p2_end_fn = b2_plat_end;
            plat_gpu_p2_on = 1;
        }
        if (bp > 0) {
            s_bp_win = (u32)bp;
            gx_bp_on = 1;
            bp_calibrate();
            PLOG_I("gxbprof=%d: gxback stage profile, one charge %lu.%03lu ticks", bp, (unsigned long)(s_bp_cal / 1000u),
                   (unsigned long)(s_bp_cal % 1000u));
            if (gx_bp2_on) {
                PLOG_I("gxbprof2=%d: sub-buckets; one begin/end pair costs %lu.%03lu ticks (measures %lu.%03lu of itself)", bp2,
                       (unsigned long)(s_b2_cal_full / 1000u), (unsigned long)(s_b2_cal_full % 1000u),
                       (unsigned long)(s_b2_cal_in / 1000u), (unsigned long)(s_b2_cal_in % 1000u));
            }
        }
        s_ev_work = plat_event_create();
        s_ev_done = plat_event_create();
        /* every words-side read goes to the decode thread's copy from here on */
        gx_wp = &gx_split_w;
        gx_split_thr = 1;
        PlatThread* t = s_ev_work != NULL && s_ev_done != NULL
                            ? plat_thread_create(dec_main, NULL, DEC_STACK, 0x2F, 2, "gxback")
                            : NULL;
        s_dec_thread = t;
        if (t != NULL) {
            plat_quit_hook_add(gx_split_stop);
        }
        if (t == NULL) {
            gx_split_thr = 0;
            gx_wp = &gx;
            thr = 0;
            m = 2;
            PLOG_W("gxsplit=1: no gxback thread on core 2: inline (2)");
        }
    }
    s_wdirty = gx_dirty;
    gx_dirty = thr ? GXD_ALL : 0; /* threaded: the first state event carries every class to the words side */
    gx_split_mode = m;
    if (s_stat) {
        PLOG_I("gxsplitstat GxState %lu bytes: pos %lu nrm %lu tex %lu pttex %lu xf %lu texgen %lu chan %lu tev %lu ind %lu texmap %lu "
               "tlut %lu pix %lu copy %lu",
               (unsigned long)sizeof(GxState), (unsigned long)offsetof(GxState, pos_mtx), (unsigned long)offsetof(GxState, nrm_mtx),
               (unsigned long)offsetof(GxState, tex_mtx), (unsigned long)offsetof(GxState, pttex_mtx),
               (unsigned long)offsetof(GxState, cur_pnmtx), (unsigned long)offsetof(GxState, num_texgens),
               (unsigned long)offsetof(GxState, num_chans), (unsigned long)offsetof(GxState, num_tev),
               (unsigned long)offsetof(GxState, num_ind), (unsigned long)offsetof(GxState, tex_map),
               (unsigned long)offsetof(GxState, tlut), (unsigned long)offsetof(GxState, alpha_comp0),
               (unsigned long)offsetof(GxState, copy_src));
    }
    PLOG_I("gxsplit=%d: GX events through a %lu KB ring, %s%s", m, (unsigned long)(bytes / 1024u),
           thr ? "decoded by gxback on core 2 (0x2F)" : "decoded inline", m == 3 ? ", state checked at every draw event" : "");
}

static u32 us_of(u64 ticks, u32 frames) { return (u32)(ticks / (PLAT_TICKS_PER_SEC / 1000000u) / (frames ? frames : 1)); }

/* The `gxthread   split frame N:` line just after the gxthread frame line (gx_frame_copydisp): ` busy <us> spin <us> wait <us> syncs
 * <n> fences <n> full <n> sleeps <n> events <n> kb <n>` per frame; busy is the decode thread's decode work on core 2 (wake to
 * sleep minus the spin), spin its polling for the next event, wait the game thread's sleeps in its waits (spins not timed). Empty when gxsplit is
 * off. */
void gx_split_frame_stats(u32 frames, char* out, u32 cap) {
    out[0] = 0;
    if (gx_split_mode == 0 || frames == 0) {
        return;
    }
    const u32 f = frames;
    u32 ev = 0, by = 0;
    for (int k = 1; k < EV_KINDS; k++) {
        ev += s_st.ev[k];
        by += s_st.bytes[k];
    }
    const u64 busy_all = __atomic_exchange_n(&s_d_busy, 0, __ATOMIC_RELAXED);
    const u64 spin = __atomic_exchange_n(&s_d_spin, 0, __ATOMIC_RELAXED);
    const u64 busy = busy_all > spin ? busy_all - spin : 0; /* decode work only */
    snprintf(out, cap, " busy %lu spin %lu wait %lu syncs %lu fences %lu full %lu sleeps %lu events %lu kb %lu fullus %lu refkb %lu",
             (unsigned long)us_of(busy, f), (unsigned long)us_of(spin, f), (unsigned long)us_of(s_st.t_wait, f), (unsigned long)(s_st.syncs / f),
             (unsigned long)(s_st.fences / f), (unsigned long)(s_st.fullw / f), (unsigned long)(s_st.sleeps / f),
             (unsigned long)(ev / f), (unsigned long)(by / f / 1024u), (unsigned long)us_of(s_st.t_full, f),
             (unsigned long)(s_st.refbytes / f / 1024u));
}

void gx_split_log(u32 frames) {
    if (gx_split_mode == 0 || frames == 0) {
        return;
    }
    const u32 f = frames;
    u32 ev = 0, by = 0;
    for (int k = 1; k < EV_KINDS; k++) {
        ev += s_st.ev[k];
        by += s_st.bytes[k];
    }
    PLOG_I("gxsplit frame %lu per frame: events %lu (state %lu, imm %lu, copydisp %lu; copytex %lu in the window), ring bytes %lu "
           "(state %lu, imm %lu) | direct takes %lu, oversize %lu, wraps %lu | check %lu, mismatches %lu (total) | merged state %lu",
           (unsigned long)gx_perf_frame_no(), (unsigned long)(ev / f), (unsigned long)(s_st.ev[EV_STATE] / f),
           (unsigned long)(s_st.ev[EV_IMM] / f), (unsigned long)(s_st.ev[EV_COPYDISP] / f),
           (unsigned long)s_st.ev[EV_COPYTEX], (unsigned long)(by / f),
           (unsigned long)(s_st.bytes[EV_STATE] / f), (unsigned long)(s_st.bytes[EV_IMM] / f),
           (unsigned long)(s_st.takes / f), (unsigned long)s_st.big, (unsigned long)s_st.wraps,
           (unsigned long)s_st.chk, (unsigned long)s_st.chk_bad, (unsigned long)(s_st.mrg / f));
    PLOG_I("gxsplit   per frame: state words written %lu, slot words written %lu; per event (%lu): state %lu, slots %lu",
           (unsigned long)(s_st.rw / f), (unsigned long)(s_st.sw / f), (unsigned long)(ev / f),
           (unsigned long)(ev != 0 ? s_st.rw / ev : 0), (unsigned long)(ev != 0 ? s_st.sw / ev : 0));
    PLOG_I("gxsplit S5 per frame: call events %lu (%lu KB), no-state calls %lu, vertex events %lu (%lu KB), span KB %lu | "
           "direct-route draws %lu, nmap classes late %lu (total)",
           (unsigned long)(s_st.ev[EV_CALL] / f), (unsigned long)(s_st.bytes[EV_CALL] / f / 1024u),
           (unsigned long)(s_st.ev[EV_CALLNS] / f), (unsigned long)(s_st.ev[EV_VERTS] / f),
           (unsigned long)(s_st.bytes[EV_VERTS] / f / 1024u), (unsigned long)(s_st.spw * 4u / f / 1024u),
           (unsigned long)(s_st.direct / f), (unsigned long)s_st.clslate);
    if (s_mac_on > 0) {
        PLOG_I("gxmacro per frame: plays %lu, recordings %lu (same template %lu, new %lu, refused %lu), pool resets %lu, bakes "
               "refused %lu (totals: plays %lu)",
               (unsigned long)(s_mac_st.plays / f), (unsigned long)(s_mac_st.recs / f), (unsigned long)(s_mac_st.same / f),
               (unsigned long)(s_mac_st.newt / f), (unsigned long)(s_mac_st.rej / f), (unsigned long)s_mac_st.reset,
               (unsigned long)s_mac_st.nobake, (unsigned long)s_mac_st.plays);
        s_mac_st.plays = s_mac_st.recs = s_mac_st.same = s_mac_st.newt = s_mac_st.rej = 0;
    }
    if (gx_split_thr) {
        PLOG_I("gxsplit S6 per frame: sync events %lu, fences %lu (sync %lu drawdone %lu readback %lu release %lu full %lu "
               "verify %lu in the window), ring-full waits %lu, sleeps %lu (%lu us), by reference %lu | gxback: %lu events, "
               "%lu sleeps | words side on the game thread %lu (total, expected 0)",
               (unsigned long)(s_st.syncs / f), (unsigned long)(s_st.fences / f), (unsigned long)s_fwhy_n[0],
               (unsigned long)s_fwhy_n[1], (unsigned long)s_fwhy_n[2], (unsigned long)s_fwhy_n[3], (unsigned long)s_fwhy_n[4],
               (unsigned long)s_fwhy_n[5], (unsigned long)(s_st.fullw / f), (unsigned long)(s_st.sleeps / f),
               (unsigned long)us_of(s_st.t_wait, f), (unsigned long)(s_st.refs / f),
               (unsigned long)(__atomic_exchange_n(&s_d_events, 0, __ATOMIC_RELAXED) / f),
               (unsigned long)(__atomic_exchange_n(&s_d_sleeps, 0, __ATOMIC_RELAXED) / f), (unsigned long)s_st.foreign);
        memset(s_fwhy_n, 0, sizeof(s_fwhy_n));
        PLOG_I("gxsplit ref per frame: ring-full waits %lu (%lu us), vertex events by reference %lu (%lu KB not copied, mode %d), "
               "check mismatches %lu (total)",
               (unsigned long)(s_st.fullw / f), (unsigned long)us_of(s_st.t_full, f), (unsigned long)(s_st.vref / f),
               (unsigned long)(s_st.refbytes / f / 1024u), s_ref_mode, (unsigned long)s_st.vrefbad);
    }
    if (s_stat) {
        static const char* const nm[SC_N] = {"vdesc", "pos", "nrm", "tex", "pttex", "xfrest", "texgen", "chan", "tev", "ind",
                                              "texmap", "tlut", "pix", "copy"};
        char b[400];
        u32 o = 0, tc = 0, td = 0;
        for (int c = 0; c < SC_N; c++) {
            tc += s_sc.cw[c];
            td += s_sc.dw[c];
            o += (u32)snprintf(b + o, sizeof(b) - o, " %s %lu/%lu", nm[c], (unsigned long)(s_sc.cw[c] / f),
                               (unsigned long)(s_sc.dw[c] / f));
        }
        PLOG_I("gxsplitstat per frame (copied/differing words):%s", b);
        PLOG_I("gxsplitstat total %lu/%lu, state events %lu, all-equal %lu, regions 0-1 %lu 2 %lu 3-4 %lu 5+ %lu",
               (unsigned long)(tc / f), (unsigned long)(td / f), (unsigned long)(s_sc.ev / f), (unsigned long)(s_sc.evsame / f),
               (unsigned long)(s_sc.evcls[0] / f), (unsigned long)(s_sc.evcls[1] / f), (unsigned long)(s_sc.evcls[2] / f),
               (unsigned long)(s_sc.evcls[3] / f));
        memset(&s_sc, 0, sizeof(s_sc));
        for (u32 i = 0; i < 12u && s_vc[i].caller != NULL; i++) {
            PLOG_I("gxsplitstat verts caller %p list %p: %lu events, %lu KB per frame", s_vc[i].caller, s_vc[i].list,
                   (unsigned long)(s_vc[i].ev / f), (unsigned long)(s_vc[i].bytes / f / 1024u));
        }
        memset(s_vc, 0, sizeof(s_vc));
        PLOG_I("gxsplitstat game-thread time per frame: state events %lu us / %lu, immediate events %lu us / %lu (state events inside not counted)",
               (unsigned long)us_of(s_tm_state, f), (unsigned long)(s_tn_state / f), (unsigned long)us_of(s_tm_imm, f),
               (unsigned long)(s_tn_imm / f));
        s_tm_state = s_tm_imm = 0;
        s_tn_state = s_tn_imm = 0;
    }
    const u32 vbad = s_st.vrefbad;
    const u32 chk = s_st.chk, bad = s_st.chk_bad, big = s_st.big, wr = s_st.wraps, cl = s_st.clslate, fo = s_st.foreign;
    memset(&s_st, 0, sizeof(s_st));
    s_st.chk = chk;
    s_st.chk_bad = bad;
    s_st.big = big;
    s_st.wraps = wr;
    s_st.clslate = cl;
    s_st.foreign = fo;
    s_st.vrefbad = vbad;
}
