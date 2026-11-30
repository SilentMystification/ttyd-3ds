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
 * Setter detail (NPC setter census, docs/PORT_3DS_60FPS_PATH.md): for the first DET_N owners with setter events, per GX
 * function: calls, calls that set what the dedup table (gx_dd_probe: the words last applied for that piece of state)
 * already held ("redundant"), calls it has no slot for, and gap ticks (plat_ticks from the call's hook to the next
 * hook: the call's body and the game code until the next GX call, the hook's own work not included); per call site
 * (return address) the same; per draw: setters since the last draw, and the hashes of that setter sequence (A without
 * matrix words, C also without colours and array bases: the material alone, B all words): distinct per frame, distinct per window, seen in the previous
 * frame. Lines: [GXOWN] det / fn / site / sig. Counters run only with gxown on (Debug mode).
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

/* ---- setter detail ---- */
enum { K_LIST = REC_COUNT, K_PRIM, K_COPY, K_GET, K_BBOX, K_FENCE, K_CBSTART, K_N };
#define DET_N 32u
#define DET_RA 8u /* of them for owners outside the callbacks */
#define SIG_N 4096u
#define SITE_N 4096u
#define SITE_TOP 64u
typedef struct {
    u32 h, cnt, last, nset;
} SigEnt;
typedef struct {
    SigEnt e[SIG_N];
    u32 used, over, frame_distinct, sum_distinct, prev_seen, draws;
} SigTab;
typedef struct {
    u32 row;
    u32 calls[K_N], red[K_N], unc[K_N];
    u64 gap[K_N];
    u32 draws, zero, sets, dsets, nonred, orphan, hist[6];
    SigTab sig[3]; /* A, C, B */
} Det;
typedef struct {
    u32 ra, det, id, calls, red;
    u64 gap;
} Site;
static Det* s_det;
static u32 s_det_n, s_det_ra;
static u8* s_det_of_row; /* ROWS entries; 0xFF: none yet */
static Site* s_site;
static u32 s_acc_n, s_acc_nr, s_acc_h[3], s_acc_det;
static u64 s_tl;
static int s_last_det = -1;
static u32 s_last_k;
static Site* s_last_site;
static u32 s_ticks_cost;
static const char* const k_idnames[REC_COUNT] = {
    [REC_SetVtxDesc] = "SetVtxDesc", [REC_ClearVtxDesc] = "ClearVtxDesc", [REC_SetVtxAttrFmt] = "SetVtxAttrFmt",
    [REC_SetArray] = "SetArray", [REC_LoadPosMtx] = "LoadPosMtx", [REC_LoadNrmMtx] = "LoadNrmMtx",
    [REC_LoadTexMtx] = "LoadTexMtx", [REC_SetCurrentMtx] = "SetCurrentMtx", [REC_SetTexCoordGen2] = "SetTexCoordGen2",
    [REC_SetNumTexGens] = "SetNumTexGens", [REC_SetNumChans] = "SetNumChans", [REC_SetChanCtrl] = "SetChanCtrl",
    [REC_SetChanAmbColor] = "SetChanAmbColor", [REC_SetChanMatColor] = "SetChanMatColor",
    [REC_LoadLightObj] = "LoadLightObj", [REC_SetNumTevStages] = "SetNumTevStages", [REC_SetTevOrder] = "SetTevOrder",
    [REC_SetTevColorIn] = "SetTevColorIn", [REC_SetTevAlphaIn] = "SetTevAlphaIn", [REC_SetTevColorOp] = "SetTevColorOp",
    [REC_SetTevAlphaOp] = "SetTevAlphaOp", [REC_SetTevColor] = "SetTevColor", [REC_SetTevColorS10] = "SetTevColorS10",
    [REC_SetTevKColor] = "SetTevKColor", [REC_SetTevKColorSel] = "SetTevKColorSel",
    [REC_SetTevKAlphaSel] = "SetTevKAlphaSel", [REC_SetTevSwapMode] = "SetTevSwapMode",
    [REC_SetTevSwapModeTable] = "SetTevSwapModeTable", [REC_SetTevDirect] = "SetTevDirect",
    [REC_LoadTexObj] = "LoadTexObj", [REC_LoadTlut] = "LoadTlut", [REC_SetAlphaCompare] = "SetAlphaCompare",
    [REC_SetBlendMode] = "SetBlendMode", [REC_SetZMode] = "SetZMode", [REC_SetZCompLoc] = "SetZCompLoc",
    [REC_SetColorUpdate] = "SetColorUpdate", [REC_SetAlphaUpdate] = "SetAlphaUpdate", [REC_SetCullMode] = "SetCullMode",
    [REC_SetFog] = "SetFog", [REC_SetScissor] = "SetScissor", [REC_SetViewport] = "SetViewport",
    [REC_SetProjection] = "SetProjection", [REC_SetLineWidth] = "SetLineWidth", [REC_SetNumIndStages] = "SetNumIndStages",
    [REC_SetTevIndirect] = "SetTevIndirect", [REC_SetZScaleOffset] = "SetZScaleOffset",
    [REC_SetScissorBoxOffset] = "SetScissorBoxOffset", [REC_SetIndTexOrder] = "SetIndTexOrder",
    [REC_SetIndTexCoordScale] = "SetIndTexCoordScale", [REC_SetIndTexMtx] = "SetIndTexMtx",
    [REC_SetDstAlpha] = "SetDstAlpha", [REC_SetPixelFmt] = "SetPixelFmt", [REC_SetZTexture] = "SetZTexture",
    [REC_SetCopyClear] = "SetCopyClear", [REC_SetDispCopySrc] = "SetDispCopySrc", [REC_SetDispCopyDst] = "SetDispCopyDst",
    [REC_SetDispCopyYScale] = "SetDispCopyYScale", [REC_SetTexCopySrc] = "SetTexCopySrc",
    [REC_SetTexCopyDst] = "SetTexCopyDst", [REC_CopyTex] = "CopyTex", [REC_CopyDisp] = "CopyDisp",
    [REC_DrawDone] = "DrawDone", [REC_SetDrawSync] = "SetDrawSync", [REC_ClearBoundingBox] = "ClearBoundingBox",
};
static const char* const k_evnames[K_N - REC_COUNT] = {"CallDisplayList", "Prim", "Copy", "Get", "BBox", "Fence",
                                                       "CallbackStart"};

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

/* ---- setter detail ---- */
static inline u32 hm(u32 h, u32 x) { return (h ^ x) * 16777619u; }

static Det* det_of(u32 row) {
    u32 k = s_det_of_row[row];
    if (k != 0xFFu) {
        return &s_det[k];
    }
    if (s_det_n >= DET_N || (row >= CB_N && s_det_ra >= DET_RA)) {
        return NULL; /* the callbacks come first in a frame's cost, the outside-callback owners get a few slots */
    }
    s_det_ra += row >= CB_N;
    k = s_det_n++;
    s_det_of_row[row] = (u8)k;
    s_det[k].row = row;
    return &s_det[k];
}

/* the ticks since the last hook's end belong to that hook's call */
static inline void gap_close(void) {
    if (s_last_det >= 0) {
        u64 g = plat_ticks() - s_tl;
        s_det[s_last_det].gap[s_last_k] += g;
        if (s_last_site != NULL) {
            s_last_site->gap += g;
        }
    }
}

static inline void gap_open(Det* d, u32 k, Site* site) {
    s_last_det = d != NULL ? (int)(d - s_det) : -1;
    s_last_k = k;
    s_last_site = site;
    s_tl = plat_ticks();
}

static Site* site_of(uintptr_t ra, u32 det, u32 id) {
    u32 h = hmix(ra ^ det * 0x9E3779B1u) >> 20; /* SITE_N = 4096 */
    for (u32 i = 0; i < SITE_N; i++) {
        Site* s = &s_site[(h + i) & (SITE_N - 1u)];
        if (s->ra == 0) {
            s->ra = (u32)ra;
            s->det = det;
            s->id = id;
            return s;
        }
        if (s->ra == (u32)ra && s->det == det && s->id == id) {
            return s;
        }
    }
    return NULL;
}

static void sig_add(SigTab* t, u32 h, u32 nset, u32 frame) {
    t->draws++;
    u32 k = h & (SIG_N - 1u);
    for (u32 i = 0; i < SIG_N; i++) {
        SigEnt* e = &t->e[(k + i) & (SIG_N - 1u)];
        if (e->cnt == 0) {
            e->h = h;
            e->cnt = 1;
            e->last = frame;
            e->nset = nset;
            t->used++;
            t->frame_distinct++;
            return;
        }
        if (e->h == h) {
            if (e->last != frame) {
                if (e->last + 1 == frame) {
                    t->prev_seen++;
                }
                e->last = frame;
                t->frame_distinct++;
            } else if (e->last == frame) {
                /* seen earlier this frame */
            }
            e->cnt++;
            return;
        }
    }
    t->over++;
}

/* `dd` draws were emitted since the last hook: the setters collected since the draw before them were their state */
static void close_draws(u32 dd) {
    Det* d = s_acc_n != 0 ? &s_det[s_acc_det] : det_of(s_prev < ROWS ? s_prev : ROW_GLUE);
    if (d == NULL) {
        s_acc_n = s_acc_nr = 0;
        s_acc_h[0] = s_acc_h[1] = s_acc_h[2] = 0;
        return;
    }
    d->draws += dd;
    d->dsets += s_acc_n;
    d->nonred += s_acc_nr;
    d->zero += s_acc_n == 0 ? dd : dd - 1;
    u32 n = s_acc_n;
    d->hist[n == 0 ? 0 : n < 5 ? 1 : n < 10 ? 2 : n < 20 ? 3 : n < 40 ? 4 : 5] += 1;
    d->hist[0] += dd - 1; /* the first draw took the setters, the others none */
    if (s_acc_n != 0) {
        for (u32 t = 0; t < 3; t++) {
            sig_add(&d->sig[t], s_acc_h[t] | 1u, n, s_frame_no);
        }
    }
    s_acc_n = s_acc_nr = 0;
    s_acc_h[0] = s_acc_h[1] = s_acc_h[2] = 0;
}

static void acc_drop(void) {
    if (s_acc_n != 0) {
        s_det[s_acc_det].orphan += s_acc_n;
    }
    s_acc_n = s_acc_nr = 0;
    s_acc_h[0] = s_acc_h[1] = s_acc_h[2] = 0;
}

/* Everything since the last hook goes to s_prev's row. */
static void flush(void) {
    u32 d = gx_draws_total(), cd = gx_stat_cpu_draws, f = plat_gpu_fl_words(), v = gx.version + gx_xf_version;
    u32* r = s_c[s_prev];
    u32 dd = diff(d, s_d0), dc = diff(cd, s_cd0);
    if (dd != 0 && s_det != NULL) {
        close_draws(dd);
    }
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

static void det_note(Det* d, u32 id, int red, uintptr_t ra, u32 n, const u32* w) {
    d->calls[id]++;
    if (red > 0) {
        d->red[id]++;
    } else if (red < 0) {
        d->unc[id]++;
    }
    Site* st = site_of(ra, (u32)(d - s_det), id);
    if (st != NULL) {
        st->calls++;
        st->red += red > 0;
    }
    const int mtx = id == REC_LoadPosMtx || id == REC_LoadNrmMtx || id == REC_LoadTexMtx || id == REC_SetProjection;
    const int col = id == REC_SetChanAmbColor || id == REC_SetChanMatColor || id == REC_SetTevColor ||
                    id == REC_SetTevColorS10 || id == REC_SetTevKColor || id == REC_LoadLightObj;
    u32 hA = hm(s_acc_h[0], id), hC = hm(s_acc_h[1], id), hB = hm(s_acc_h[2], id);
    for (u32 i = 0; i < n; i++) {
        hB = hm(hB, w[i]);
        if (!mtx) {
            hA = hm(hA, w[i]);
            if (!col && id != REC_SetArray) {
                hC = hm(hC, w[i]);
            }
        }
    }
    s_acc_h[0] = hA;
    s_acc_h[1] = hC;
    s_acc_h[2] = hB;
    s_acc_n++;
    s_acc_nr += red <= 0;
    s_acc_det = (u32)(d - s_det);
    d->sets++;
    gap_open(d, id, st);
}

__attribute__((noinline, cold)) void gx_own_set(unsigned id, const void* ra, const u32* w, unsigned n) {
    if (s_nest != 0) {
        s_v_nested++;
        if (s_det != NULL) {
            gx_dd_probe(id, w, n); /* a state call inside a list: the table follows the state */
        }
        return;
    }
    if (s_det != NULL) {
        gap_close();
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
    if (s_det != NULL) {
        const int red = id < REC_COUNT ? gx_dd_probe(id, w, n) : -1;
        Det* d = det_of(s_prev);
        if (d != NULL) {
            det_note(d, id, red, (uintptr_t)ra, n, w);
        } else {
            s_last_det = -1;
        }
    }
}

static void det_event(u32 k) {
    Det* d = det_of(s_prev);
    if (d != NULL) {
        d->calls[k]++;
    }
    gap_open(d, k, NULL);
}

__attribute__((noinline, cold)) void gx_own_ev(unsigned ev, const void* ra) {
    if (s_nest != 0) {
        s_v_nested++;
        return;
    }
    if (s_det != NULL) {
        gap_close();
    }
    u32* r = event(ra);
    u32 k = K_FENCE;
    switch (ev) {
    case GOE_LIST:
        r[GC_LIST]++;
        mc_pend_list++;
        s_nest++;
        k = K_LIST;
        break;
    case GOE_COPY: r[GC_COPY]++; k = K_COPY; break;
    case GOE_GET: r[GC_GET]++; k = K_GET; break;
    case GOE_BBOX: r[GC_BBOX]++; k = K_BBOX; break;
    default: r[GC_FENCE]++; break;
    }
    if (s_det != NULL) {
        det_event(k);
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
    if (s_det != NULL) {
        gap_close();
    }
    u32* r = event(ra);
    r[GC_PRIM]++;
    r[GC_VTX] += nverts;
    r[GC_SLOT] += slots;
    if (s_det != NULL) {
        det_event(K_PRIM);
    }
}

int gx_own_enter(const void* callback) {
    if (!gx_own_on) {
        return 1;
    }
    gx_nspr_flush(); /* switch nspr: the previous owner's pending sprites are its draws */
    if (s_mode == 2 && gx_prim_is_open()) {
        s_v_open++; /* an open primitive closes inside the callback: counted there */
    }
    if (s_det != NULL) {
        gap_close();
        s_last_det = -1;
    }
    flush();
    if (s_det != NULL) {
        acc_drop();
    }
    u32 row = cb_row((uintptr_t)callback);
    s_c[row][GC_CALLS]++;
    s_cb_row = row;
    s_prev = row;
    s_depth++;
    if ((int)row == s_skip) {
        s_t_enter = 0;
        return 0;
    }
    if (s_det != NULL && s_det_of_row[row] != 0xFFu) {
        gap_open(&s_det[s_det_of_row[row]], K_CBSTART, NULL); /* the game code before the first GX call */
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
    if (s_det != NULL) {
        gap_close();
        s_last_det = -1;
    }
    flush();
    if (s_det != NULL) {
        acc_drop();
    }
    if (s_depth != 0) {
        s_depth--;
    } else {
        s_v_unbal++;
    }
    s_cb_row = 0;
    s_prev = ROW_GLUE;
}

static void log_det(void) {
    const char tn[3] = {'A', 'C', 'B'};
    for (u32 i = 0; i < s_det_n; i++) {
        Det* d = &s_det[i];
        u32 row = d->row;
        char kind = row == ROW_GLUE ? 'g' : row == ROW_RAOVF || row == ROW_CBOVF ? 'o' : row < CB_N ? 'c' : 'r';
        uintptr_t a = row == ROW_GLUE || row == ROW_RAOVF || row == ROW_CBOVF ? 0
                      : row < CB_N                                          ? s_cbk[row]
                                                                            : s_rak[row - ROW_RA0];
        PLOG_I("[GXOWN] det %lu %lu %c %08lx draws %lu sets %lu nonred %lu orphan %lu hist %lu %lu %lu %lu %lu %lu dsets %lu",
               (unsigned long)s_frame_no, (unsigned long)i, kind, (unsigned long)a, (unsigned long)d->draws,
               (unsigned long)d->sets, (unsigned long)d->nonred, (unsigned long)d->orphan, (unsigned long)d->hist[0],
               (unsigned long)d->hist[1], (unsigned long)d->hist[2], (unsigned long)d->hist[3],
               (unsigned long)d->hist[4], (unsigned long)d->hist[5], (unsigned long)d->dsets);
        for (u32 k = 0; k < K_N; k++) {
            if (d->calls[k] == 0) {
                continue;
            }
            PLOG_I("[GXOWN] fn %lu %lu %lu %lu %lu %lu %llu", (unsigned long)s_frame_no, (unsigned long)i,
                   (unsigned long)k, (unsigned long)d->calls[k], (unsigned long)d->red[k], (unsigned long)d->unc[k],
                   (unsigned long long)d->gap[k]);
        }
        for (u32 t = 0; t < 3; t++) {
            SigTab* g = &d->sig[t];
            if (g->draws == 0) {
                continue;
            }
            PLOG_I("[GXOWN] sig %lu %lu %c draws %lu window_distinct %lu frame_distinct_sum %lu seen_prev %lu overflow %lu",
                   (unsigned long)s_frame_no, (unsigned long)i, tn[t], (unsigned long)g->draws, (unsigned long)g->used,
                   (unsigned long)g->frame_distinct, (unsigned long)g->prev_seen, (unsigned long)g->over);
            u32 last_cnt = ~0u;
            u32 last_h = ~0u;
            for (u32 rank = 0; rank < 4 && t != 2; rank++) {
                SigEnt* best = NULL;
                for (u32 j = 0; j < SIG_N; j++) {
                    SigEnt* e = &g->e[j];
                    if (e->cnt != 0 && (e->cnt < last_cnt || (e->cnt == last_cnt && e->h < last_h)) &&
                        (best == NULL || e->cnt > best->cnt || (e->cnt == best->cnt && e->h > best->h))) {
                        best = e;
                    }
                }
                if (best == NULL) {
                    break;
                }
                PLOG_I("[GXOWN] sigtop %lu %lu %c %lu %08lx %lu %lu", (unsigned long)s_frame_no, (unsigned long)i, tn[t],
                       (unsigned long)rank, (unsigned long)best->h, (unsigned long)best->cnt, (unsigned long)best->nset);
                last_cnt = best->cnt;
                last_h = best->h;
            }
        }
        /* the SITE_TOP call sites with most calls */
        u32 last_cnt = ~0u;
        u32 last_idx = SITE_N;
        for (u32 rank = 0; rank < SITE_TOP; rank++) {
            Site* best = NULL;
            u32 best_idx = 0;
            for (u32 j = 0; j < SITE_N; j++) {
                Site* st = &s_site[j];
                if (st->ra == 0 || st->det != i || st->calls == 0) {
                    continue;
                }
                if (st->calls > last_cnt || (st->calls == last_cnt && j <= last_idx)) {
                    continue;
                }
                if (best == NULL || st->calls > best->calls) {
                    best = st;
                    best_idx = j;
                }
            }
            if (best == NULL) {
                break;
            }
            PLOG_I("[GXOWN] site %lu %lu %08lx %lu %lu %lu %llu", (unsigned long)s_frame_no, (unsigned long)i,
                   (unsigned long)best->ra, (unsigned long)best->id, (unsigned long)best->calls,
                   (unsigned long)best->red, (unsigned long long)best->gap);
            last_cnt = best->calls;
            last_idx = best_idx;
        }
    }
    /* the next window assigns its own slots (the start-up owners must not keep them) */
    memset(s_det, 0, s_det_n * sizeof(Det));
    s_det_n = 0;
    s_det_ra = 0;
    memset(s_det_of_row, 0xFF, ROWS);
    memset(s_site, 0, SITE_N * sizeof(Site));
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
    if (s_det != NULL) {
        log_det();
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
    if (s_det != NULL) {
        gap_close();
        s_last_det = -1;
    }
    flush();
    if (s_det != NULL) {
        acc_drop();
    }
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
    s_det = calloc(DET_N, sizeof(Det));
    s_det_of_row = malloc(ROWS);
    s_site = calloc(SITE_N, sizeof(Site));
    if (s_det == NULL || s_det_of_row == NULL || s_site == NULL) {
        PLOG_W("gxown: no memory for the setter detail: off");
        free(s_det);
        free(s_det_of_row);
        free(s_site);
        s_det = NULL;
        s_det_of_row = NULL;
        s_site = NULL;
    } else {
        memset(s_det_of_row, 0xFF, ROWS);
        u64 t0 = plat_ticks();
        for (u32 i = 0; i < 256; i++) {
            (void)plat_ticks();
        }
        s_ticks_cost = (u32)((plat_ticks() - t0) / 256);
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
    if (s_det != NULL) {
        n = snprintf(line, sizeof(line), "[GXOWN] ids");
        for (u32 k = 0; k < K_N && n > 0 && (u32)n < sizeof(line) - 24; k++) {
            const char* nm = k < REC_COUNT ? k_idnames[k] : k_evnames[k - REC_COUNT];
            if (nm != NULL) {
                n += snprintf(line + n, sizeof(line) - (u32)n, " %lu=%s", (unsigned long)k, nm);
                if (n > 170) {
                    PLOG_I("%s", line);
                    n = snprintf(line, sizeof(line), "[GXOWN] ids");
                }
            }
        }
        PLOG_I("%s", line);
        PLOG_I("[GXOWN] cal ticks_per_plat_ticks_call %lu", (unsigned long)s_ticks_cost);
    }
}
