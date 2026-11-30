/* Switch gxown=N (measuring, default 0): the GX attribution census, docs/PORT_3DS_NATIVE_RENDER.md step 0.
 *
 * Owner of a GX event: the dispDraw callback running (src/driver/dispdrv.c calls gx_own_enter/gx_own_leave around
 * each one; a 256-slot table keyed by the callback's address), else the GX call's return address (a 512-slot
 * table: the work outside dispDraw, camera and frame set-up, offscreen passes, fades drawn from other places).
 * Per owner and frame: setter calls (total, version steps = state that changed), texture and matrix loads, list
 * calls (geometry, state-only, gxsdl-fused), immediate primitives, vertices, pipe slots, list primitives and
 * vertices (decoded; a gxdlcache hit decodes none), copies, getters, bounding-box calls, fences, draws emitted
 * (shader path, CPU path), frame-list words; per callback slot the CPU ticks of the callback (two plat_ticks
 * around it, nothing else timed). Every N frames: [GXOWN] lines (raw sums over the N frames, no division here;
 * tools/port3ds/gxown_report.py turns them into per-frame figures and subsystems with the ELF).
 *
 * The draws, frame-list words and version steps come from monotonic counters sampled at each hook: what happened
 * since the last hook belongs to the last hook's owner (a batch flushed by a later call is counted there; the
 * owner is the same unless that call crosses a callback boundary, where enter/leave sample too).
 *
 * gxownmode=2 (verify): per window, the sampled draws of all rows against the difference of gx_draws_total() (gx_stat_draws restarts every frame) since the last window, the
 * enter/leave balance, primitives left open across a callback boundary and hooks ignored inside lists; a [GXOWN]
 * check line, "ok" or "BAD", with the count of owner lookups that found no free row (dropped_rows: they share an
 * overflow row).
 * gxownskip=S (ablation, default -1): the callback in slot S is not called (its count still is). GX ms of an
 * owner = core-0 busy of run A (no skip) minus run B (skip S) at the same vblank count; the image and anything the
 * callback does besides drawing is gone in run B, so it is a measurement run only.
 *
 * Needs gxthread=0 (layout K: gxone=1 gxchunk=1 gximmfl=1), so every GX call is handled where it is made: off
 * otherwise. Game thread only; no locks. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gx_internal.h"
#include "plat/gpu.h"
#include "plat/plat.h"
#include "port3ds/mapcost.h"

#undef gx_own_on
int gx_own_on;

enum {
    GC_CALLS,  /* callback invocations (callback rows) */
    GC_SET,    /* setter calls */
    GC_CHG,    /* version steps (state that changed) after them */
    GC_TEX,    /* GXLoadTexObj, GXLoadTlut */
    GC_MTX,    /* GXLoadPosMtxImm, GXLoadNrmMtxImm, GXLoadTexMtxImm */
    GC_LIST,   /* GXCallDisplayList */
    GC_LGEO,   /* ... holding primitives */
    GC_LSTATE, /* ... holding state calls only */
    GC_FUSED,  /* ... whose state run gxsdl took */
    GC_PRIM,   /* immediate primitives (GXBegin/GXEnd) */
    GC_VTX,    /* their vertices */
    GC_SLOT,   /* their pipe slots */
    GC_LPRIM,  /* primitives decoded inside lists */
    GC_LVTX,   /* their vertices */
    GC_COPY,   /* GXCopyTex, GXCopyDisp */
    GC_GET,    /* getters */
    GC_BBOX,   /* GXClearBoundingBox, GXReadBoundingBox */
    GC_FENCE,  /* GXSetDrawSync, GXReadDrawSync, GXDrawDone, GXPixModeSync, GXPeekARGB */
    GC_DSH,    /* draws emitted, shader path */
    GC_DCPU,   /* draws emitted, CPU path */
    GC_FLW,    /* frame-list words */
    GC_N
};
static const char* const k_names[GC_N] = {"calls", "set", "chg", "tex", "mtx", "list", "lgeo", "lstate", "fused",
                                          "prim", "vtx", "slot", "lprim", "lvtx", "copy", "get", "bbox", "fence",
                                          "dsh", "dcpu", "flw"};

#define CB_N 256u               /* callback slots: rows 1..255 (row 0: the table is full) */
#define RA_N 512u               /* return-address slots outside callbacks */
#define ROW_CBOVF 0u            /* a callback with no free slot */
#define ROW_RA0 CB_N            /* rows CB_N .. CB_N + RA_N - 1 */
#define ROW_RAOVF (CB_N + RA_N) /* a return address with no free slot */
#define ROW_GLUE (ROW_RAOVF + 1u) /* between a callback's end and the next hook (dispDraw's loop) */
#define ROWS (ROW_GLUE + 1u)

static int s_every, s_mode, s_skip = -1;
static u32 (*s_c)[GC_N]; /* ROWS rows, heap */
static u64* s_tk;        /* CB_N callback ticks, heap */
static uintptr_t* s_cbk; /* CB_N callback addresses (0: free) */
static uintptr_t* s_rak; /* RA_N return addresses (0: free) */
static u32 s_cb_row;     /* the callback running (0: none) */
static u32 s_prev = ROW_GLUE; /* the row the next sampled differences belong to */
static u32 s_nest;       /* inside gx_call_list: the list's own setters are not the game's calls */
static u32 s_depth;      /* callbacks entered and not left */
static u64 s_t_enter;    /* plat_ticks at the running callback's start (0: skipped or none) */
static u32 s_d0, s_cd0, s_f0, s_v0; /* the samples: draws, CPU draws, frame-list words, versions */
static uintptr_t s_ra_last;
static u32 s_ra_last_row = ROW_RAOVF;
static u32 s_frames, s_frame_no;
static u64 s_win_t0;
/* gxownmode=2 */
static u32 s_vd0, s_v_unbal, s_v_open, s_v_nested;
static u32 s_dropped; /* owners that found no free row (they share an overflow row), per window */

static inline u32 hmix(uintptr_t a) { return (u32)(a >> 2) * 2654435761u; }

static u32 cb_row(uintptr_t a) {
    u32 h = hmix(a) >> 24;
    for (u32 i = 0; i < CB_N; i++) {
        u32 k = (h + i) & (CB_N - 1u);
        if (k == 0) {
            continue;
        }
        if (s_cbk[k] == a) {
            return k;
        }
        if (s_cbk[k] == 0) {
            s_cbk[k] = a;
            return k;
        }
    }
    s_dropped++;
    return ROW_CBOVF;
}

static u32 ra_row(uintptr_t a) {
    if (a == s_ra_last) {
        return s_ra_last_row;
    }
    u32 h = hmix(a) >> 23; /* RA_N = 512 */
    u32 row = ROW_RAOVF;
    for (u32 i = 0; i < RA_N; i++) {
        u32 k = (h + i) & (RA_N - 1u);
        if (s_rak[k] == a || s_rak[k] == 0) {
            s_rak[k] = a;
            row = ROW_RA0 + k;
            break;
        }
    }
    if (row == ROW_RAOVF) {
        s_dropped++;
    }
    s_ra_last = a;
    s_ra_last_row = row;
    return row;
}

/* A difference of a monotonic u32 counter; a counter that went back (gx_state_init's memset, a new record's
 * frame list) gives its new value. */
static inline u32 diff(u32 now, u32 then) { return now >= then ? now - then : now; }

/* Everything since the last hook goes to s_prev's row. */
static void flush(void) {
    u32 d = gx_draws_total(), cd = gx_stat_cpu_draws, f = plat_gpu_fl_words(), v = gx.version + gx_xf_version;
    u32* r = s_c[s_prev];
    u32 dd = diff(d, s_d0), dc = diff(cd, s_cd0);
    r[GC_DCPU] += dc;
    r[GC_DSH] += dd >= dc ? dd - dc : 0;
    r[GC_FLW] += diff(f, s_f0);
    r[GC_CHG] += diff(v, s_v0);
    s_d0 = d;
    s_cd0 = cd;
    s_f0 = f;
    s_v0 = v;
}

static inline u32 row_of(const void* ra) { return s_cb_row != 0 ? s_cb_row : ra_row((uintptr_t)ra); }

/* A new event: the differences so far to the last owner; the event's row becomes the last owner. */
static u32* event(const void* ra) {
    flush();
    s_prev = row_of(ra);
    return s_c[s_prev];
}

__attribute__((noinline, cold)) void gx_own_set(unsigned id, const void* ra) {
    if (s_nest != 0) {
        s_v_nested++;
        return;
    }
    u32* r = event(ra);
    r[GC_SET]++;
    mc_pend_set++; /* mapcost: setters since its last lap (read there only inside a map callback) */
    switch (id) {
    case REC_LoadTexObj:
    case REC_LoadTlut: r[GC_TEX]++; break;
    case REC_LoadPosMtx:
    case REC_LoadNrmMtx:
    case REC_LoadTexMtx: r[GC_MTX]++; break;
    default: break;
    }
}

__attribute__((noinline, cold)) void gx_own_ev(unsigned ev, const void* ra) {
    if (s_nest != 0) {
        s_v_nested++;
        return;
    }
    u32* r = event(ra);
    switch (ev) {
    case GOE_LIST:
        r[GC_LIST]++;
        mc_pend_list++;
        s_nest++;
        break;
    case GOE_COPY: r[GC_COPY]++; break;
    case GOE_GET: r[GC_GET]++; break;
    case GOE_BBOX: r[GC_BBOX]++; break;
    default: r[GC_FENCE]++; break;
    }
}

__attribute__((noinline, cold)) void gx_own_list_end(unsigned kind, unsigned fused) {
    if (s_nest == 0) {
        return;
    }
    s_nest--;
    u32* r = s_c[s_prev];
    if (kind & 5u) {
        r[GC_LGEO]++; /* primitives (or raw primitives), with or without state */
    } else if (kind == 2u) {
        r[GC_LSTATE]++;
    }
    r[GC_FUSED] += fused != 0;
}

__attribute__((noinline, cold)) void gx_own_lprim(unsigned nverts) {
    u32* r = s_c[s_prev];
    r[GC_LPRIM]++;
    r[GC_LVTX] += nverts;
}

__attribute__((noinline, cold)) void gx_own_prim(const void* ra, unsigned nverts, unsigned slots) {
    if (s_nest != 0) {
        s_v_nested++;
        return;
    }
    u32* r = event(ra);
    r[GC_PRIM]++;
    r[GC_VTX] += nverts;
    r[GC_SLOT] += slots;
}

int gx_own_enter(const void* callback) {
    if (!gx_own_on) {
        return 1;
    }
    gx_nspr_flush(); /* switch nspr: the previous owner's pending sprites are its draws */
    if (s_mode == 2 && gx_prim_is_open()) {
        s_v_open++; /* an open primitive closes inside the callback: counted there */
    }
    flush();
    u32 row = cb_row((uintptr_t)callback);
    s_c[row][GC_CALLS]++;
    s_cb_row = row;
    s_prev = row;
    s_depth++;
    if ((int)row == s_skip) {
        s_t_enter = 0;
        return 0;
    }
    s_t_enter = plat_ticks();
    return 1;
}

void gx_own_leave(void) {
    if (!gx_own_on) {
        return;
    }
    gx_nspr_flush(); /* switch nspr: this owner's pending sprites */
    if (s_t_enter != 0) {
        s_tk[s_cb_row] += plat_ticks() - s_t_enter;
        s_t_enter = 0;
    }
    flush();
    if (s_depth != 0) {
        s_depth--;
    } else {
        s_v_unbal++;
    }
    s_cb_row = 0;
    s_prev = ROW_GLUE;
}

static void log_window(void) {
    u64 now = plat_ticks();
    PLOG_I("[GXOWN] win %lu frames %lu ticks %llu", (unsigned long)s_frame_no, (unsigned long)s_frames,
           (unsigned long long)(now - s_win_t0));
    u32 dsum = 0;
    for (u32 row = 0; row < ROWS; row++) {
        u32* r = s_c[row];
        u32 any = 0;
        for (u32 k = 0; k < GC_N; k++) {
            any |= r[k];
        }
        u64 tk = row < CB_N ? s_tk[row] : 0;
        if (any == 0 && tk == 0) {
            continue;
        }
        dsum += r[GC_DSH] + r[GC_DCPU];
        char kind = row == ROW_GLUE ? 'g' : row == ROW_RAOVF || row == ROW_CBOVF ? 'o' : row < CB_N ? 'c' : 'r';
        uintptr_t a = row == ROW_GLUE || row == ROW_RAOVF || row == ROW_CBOVF ? 0
                      : row < CB_N                                          ? s_cbk[row]
                                                                            : s_rak[row - ROW_RA0];
        char line[224];
        int n = snprintf(line, sizeof(line), "[GXOWN] row %lu %lu %c %08lx %llu", (unsigned long)s_frame_no, (unsigned long)row,
                         kind, (unsigned long)a, (unsigned long long)tk);
        for (u32 k = 0; k < GC_N && n > 0 && (u32)n < sizeof(line); k++) {
            n += snprintf(line + n, sizeof(line) - (u32)n, " %lu", (unsigned long)r[k]);
        }
        PLOG_I("%s", line);
    }
    if (s_mode == 2) {
        u32 ref = diff(gx_draws_total(), s_vd0);
        int ok = dsum == ref && s_v_unbal == 0 && s_depth == 0;
        PLOG_I("[GXOWN] check %lu draws %lu ref %lu unbalanced %lu open_at_enter %lu nested %lu depth %lu dropped_rows %lu %s",
               (unsigned long)s_frame_no, (unsigned long)dsum, (unsigned long)ref, (unsigned long)s_v_unbal,
               (unsigned long)s_v_open, (unsigned long)s_v_nested, (unsigned long)s_depth, (unsigned long)s_dropped, ok ? "ok" : "BAD");
        s_v_unbal = s_v_open = s_v_nested = 0;
    }
    s_dropped = 0;
    memset(s_c, 0, sizeof(u32) * GC_N * ROWS);
    memset(s_tk, 0, sizeof(u64) * CB_N);
    s_frames = 0;
    s_win_t0 = now;
    s_vd0 = s_d0; /* the next window's draws start where this one's samples end */
}

__attribute__((noinline, cold)) void gx_own_frame(void) {
    if (s_c == NULL) {
        return; /* off (and always in the TTYD_RETAIL build) */
    }
    flush();
    s_prev = ROW_GLUE;
    s_frame_no++;
    s_frames++;
    if (s_frames == (u32)s_every) {
        log_window();
    }
}

void gx_own_init(void) {
    if (s_c != NULL) {
        return; /* GXInit again */
    }
    int every = plat_switch_int("gxown", 0);
    if (every <= 0) {
        return;
    }
#ifdef TTYD_RETAIL
    PLOG_W("gxown: compiled out in the retail build: off");
    return;
#endif
    if (gx_rec_mode != 0) {
        PLOG_W("gxown: needs gxthread=0 (layout K: gxone=1 gxchunk=1 gximmfl=1): off");
        return;
    }
    s_c = calloc(ROWS, sizeof(*s_c));
    s_tk = calloc(CB_N, sizeof(u64));
    s_cbk = calloc(CB_N, sizeof(uintptr_t));
    s_rak = calloc(RA_N, sizeof(uintptr_t));
    if (s_c == NULL || s_tk == NULL || s_cbk == NULL || s_rak == NULL) {
        PLOG_W("gxown: no memory for the tables: off");
        return;
    }
    s_every = every;
    s_mode = plat_switch_int("gxownmode", 1) == 2 ? 2 : 1;
    s_skip = plat_switch_int("gxownskip", -1);
    s_d0 = s_vd0 = gx_draws_total();
    s_cd0 = gx_stat_cpu_draws;
    s_f0 = plat_gpu_fl_words();
    s_v0 = gx.version + gx_xf_version;
    s_win_t0 = plat_ticks();
    gx_own_on = 1;
    gx_rec_fast_update(); /* the setters' mode word takes GX_REC_FAST_OWN */
    char line[224];
    int n = snprintf(line, sizeof(line), "[GXOWN] fields frame row kind addr ticks");
    for (u32 k = 0; k < GC_N && n > 0 && (u32)n < sizeof(line); k++) {
        n += snprintf(line + n, sizeof(line) - (u32)n, " %s", k_names[k]);
    }
    PLOG_I("gxown=%d: GX attribution census every %d frames, mode %d, skip slot %d (ticks %lu/s)", every, every,
           s_mode, s_skip, (unsigned long)PLAT_TICKS_PER_SEC);
    PLOG_I("%s", line);
}
