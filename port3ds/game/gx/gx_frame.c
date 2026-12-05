/* GX frame bookkeeping: the setters' mode word, the dedup table of applied state calls, the memory hooks of the
 * copy registry, the fence counters and the per-frame stats lines.
 *
 * The record/translate path (gxthread, R2: the game thread recorded GX calls into a ring and a translator replayed
 * them) was deleted (docs/PORT_3DS_SWITCHES.md, "R2 removal record"). Every GX call is applied where it is made
 * (the game thread) or, with gxsplit, decoded from the event ring (gx_split.c). The fence points stay: a fence
 * is gx_split_fence(why) (gx_split.c), which waits only with gxsplit=1.
 *
 * Game-agnostic: no TTYD knowledge. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "port3ds/gamepar.h"
#include "port3ds/gx_ret.h"
#include "port3ds/mapcost.h"
#include "gx_internal.h"
#include "plat/memstable.h"
#include "plat/plat.h"
#include "plat/pmu.h"

struct GxSetMode gx_set_mode;

/* game thread (the only one that changes what it reads) */
void gx_set_mode_update(void) {
    int quiet = !gx_dl_recording() && !gx_prim_is_open();
    gx_set_mode.w = quiet ? 0 : 2;
    if (gx_own_on) {
        gx_set_mode.w |= GX_SET_MODE_OWN; /* switch gxown: the setters take the full test, which calls gx_own_set */
    }
    /* after gxown's bit: gxown on makes `w` > 0, so the hot setters take their full-test body (gx_own_set) */
    const int fifo_ok = gx_set_mode.w == 0 && !gx_opt_statededup;
    /* `w` when not 0; -1 gxfifo=1's fast body, 3 gxfifo=2's check, 0 */
    gx_set_mode.fifo = gx_set_mode.w != 0 ? gx_set_mode.w
                       : fifo_ok && gx_opt_fifo == 1 ? (uintptr_t)-1
                       : fifo_ok && gx_opt_fifo == 2 ? 3
                                                     : 0;
}

static __thread int t_game; /* the thread that called GXInit */

/* counters of the game thread */
static struct {
    u32 frames;
    u32 fences[GXF_COUNT];
    u64 t_fence[GXF_COUNT];
    u64 t_frame, t_idle;
} s_gs;
static u64 s_last_frame_tick, s_idle_from;
static u32 s_frame_no; /* game frames (GXCopyDisp calls) */
static int s_after_copydisp;
static u32 s_stats_every;

/* ---- Only state that changed (switch gxstatededup) ----
 * `gx` holds what the setters last wrote, so a setter called again with the words in force has nothing to do: it
 * returns before the state version changes, and the next draw does not rebuild the PICA state for it. A call whose
 * words equal the last ones applied for the same piece of state (its slot) is skipped. Slots are chosen so that no
 * two slots' calls write the same field (calls that can overlap share a slot and the stored words include the call
 * id; the colour-channel calls, whose channel selectors overlap, keep only the last one valid). The table is kept by
 * the setters themselves (gx_state.c's REC macros ask before they write). */
#define DD_WORDS 14
#define DD_SLOTS 768
typedef struct {
    u32 gen;
    u8 id, n;
    u32 w[DD_WORDS];
} DdSlot;

static inline u32 nbt_nrm(u32 a) { return a == GX_VA_NBT ? GX_VA_NRM : a; }

/* The slot of call `id`, or -1 (always recorded): a rule per call id, read from a table (one indexed load and
 * a short switch on the rule's kind instead of a jump over every call id). */
enum { B_VTX = 0, B_VAT = 32, B_ARR = 32 + 8 * 32, B_POSMTX = B_ARR + 32, B_NRMMTX = B_POSMTX + 10,
       B_TEXMTX = B_NRMMTX + 10, B_TG = B_TEXMTX + 64, B_CHAN = B_TG + 8, B_LIGHT = B_CHAN + 18,
       B_TEV = B_LIGHT + 8, B_KCOLOR = B_TEV + 16 * 9, B_SWAPT = B_KCOLOR + 4, B_TEVREG = B_SWAPT + 4,
       B_TEXOBJ = B_TEVREG + 4, B_TLUT = B_TEXOBJ + 8, B_IND = B_TLUT + 20, B_GLOBAL = B_IND + 12 };
_Static_assert(B_GLOBAL + 40 <= DD_SLOTS, "dedup slots");
/* DK_IDX: base + w[0] * mul when w[0] < limit; DK_NBT: an attribute (NBT shares NRM's slot); DK_VAT: format and
 * attribute; DK_DIV3: a matrix id (base + w[0] / 3); DK_LIGHT: one light bit; DK_ITM: an indirect matrix id;
 * DK_FIXED: one slot. DK_NONE (0, every id not listed): ClearVtxDesc (see dd_same), copies, syncs, the bounding box. */
enum { DK_NONE, DK_IDX, DK_NBT, DK_VAT, DK_DIV3, DK_LIGHT, DK_ITM, DK_FIXED };
typedef struct {
    u16 base;
    u8 kind, limit, mul;
} DdRule;
static const DdRule k_dd_rule[REC_COUNT] = {
    [REC_SetVtxDesc] = {B_VTX, DK_NBT, 32, 1},
    [REC_SetVtxAttrFmt] = {B_VAT, DK_VAT, 8, 32},
    [REC_SetArray] = {B_ARR, DK_NBT, 32, 1},
    [REC_LoadPosMtx] = {B_POSMTX, DK_DIV3, 10, 1},
    [REC_LoadNrmMtx] = {B_NRMMTX, DK_DIV3, 10, 1},
    [REC_LoadTexMtx] = {B_TEXMTX, DK_DIV3, 64, 1},
    [REC_SetTexCoordGen2] = {B_TG, DK_IDX, 8, 1},
    [REC_SetChanCtrl] = {B_CHAN, DK_IDX, 6, 1},
    [REC_SetChanAmbColor] = {B_CHAN + 6, DK_IDX, 6, 1},
    [REC_SetChanMatColor] = {B_CHAN + 12, DK_IDX, 6, 1},
    [REC_LoadLightObj] = {B_LIGHT, DK_LIGHT, 0, 1},
    [REC_SetTevOrder] = {B_TEV + 0, DK_IDX, 16, 9},
    [REC_SetTevColorIn] = {B_TEV + 1, DK_IDX, 16, 9},
    [REC_SetTevAlphaIn] = {B_TEV + 2, DK_IDX, 16, 9},
    [REC_SetTevColorOp] = {B_TEV + 3, DK_IDX, 16, 9},
    [REC_SetTevAlphaOp] = {B_TEV + 4, DK_IDX, 16, 9},
    [REC_SetTevKColorSel] = {B_TEV + 5, DK_IDX, 16, 9},
    [REC_SetTevKAlphaSel] = {B_TEV + 6, DK_IDX, 16, 9},
    [REC_SetTevSwapMode] = {B_TEV + 7, DK_IDX, 16, 9},
    [REC_SetTevDirect] = {B_TEV + 8, DK_IDX, 16, 9}, /* both write ind_enabled */
    [REC_SetTevIndirect] = {B_TEV + 8, DK_IDX, 16, 9},
    [REC_SetTevKColor] = {B_KCOLOR, DK_IDX, 4, 1},
    [REC_SetTevSwapModeTable] = {B_SWAPT, DK_IDX, 4, 1},
    [REC_SetTevColor] = {B_TEVREG, DK_IDX, 4, 1}, /* one register */
    [REC_SetTevColorS10] = {B_TEVREG, DK_IDX, 4, 1},
    [REC_LoadTexObj] = {B_TEXOBJ, DK_IDX, 8, 1},
    [REC_LoadTlut] = {B_TLUT, DK_IDX, 20, 1},
    [REC_SetIndTexOrder] = {B_IND, DK_IDX, 4, 1},
    [REC_SetIndTexCoordScale] = {B_IND + 4, DK_IDX, 4, 1},
    [REC_SetIndTexMtx] = {B_IND + 8, DK_ITM, 3, 1},
    [REC_SetDispCopySrc] = {B_GLOBAL + 0, DK_FIXED, 0, 0}, /* one copy source */
    [REC_SetTexCopySrc] = {B_GLOBAL + 0, DK_FIXED, 0, 0},
    [REC_SetCurrentMtx] = {B_GLOBAL + 1, DK_FIXED, 0, 0},
    [REC_SetNumTexGens] = {B_GLOBAL + 2, DK_FIXED, 0, 0},
    [REC_SetNumChans] = {B_GLOBAL + 3, DK_FIXED, 0, 0},
    [REC_SetNumTevStages] = {B_GLOBAL + 4, DK_FIXED, 0, 0},
    [REC_SetAlphaCompare] = {B_GLOBAL + 5, DK_FIXED, 0, 0},
    [REC_SetBlendMode] = {B_GLOBAL + 6, DK_FIXED, 0, 0},
    [REC_SetZMode] = {B_GLOBAL + 7, DK_FIXED, 0, 0},
    [REC_SetZCompLoc] = {B_GLOBAL + 8, DK_FIXED, 0, 0},
    [REC_SetColorUpdate] = {B_GLOBAL + 9, DK_FIXED, 0, 0},
    [REC_SetAlphaUpdate] = {B_GLOBAL + 10, DK_FIXED, 0, 0},
    [REC_SetCullMode] = {B_GLOBAL + 11, DK_FIXED, 0, 0},
    [REC_SetFog] = {B_GLOBAL + 12, DK_FIXED, 0, 0},
    [REC_SetScissor] = {B_GLOBAL + 13, DK_FIXED, 0, 0},
    [REC_SetViewport] = {B_GLOBAL + 14, DK_FIXED, 0, 0},
    [REC_SetProjection] = {B_GLOBAL + 15, DK_FIXED, 0, 0},
    [REC_SetLineWidth] = {B_GLOBAL + 16, DK_FIXED, 0, 0},
    [REC_SetNumIndStages] = {B_GLOBAL + 17, DK_FIXED, 0, 0},
    [REC_SetZScaleOffset] = {B_GLOBAL + 18, DK_FIXED, 0, 0},
    [REC_SetScissorBoxOffset] = {B_GLOBAL + 19, DK_FIXED, 0, 0},
    [REC_SetDstAlpha] = {B_GLOBAL + 20, DK_FIXED, 0, 0},
    [REC_SetPixelFmt] = {B_GLOBAL + 21, DK_FIXED, 0, 0},
    [REC_SetZTexture] = {B_GLOBAL + 22, DK_FIXED, 0, 0},
    [REC_SetCopyClear] = {B_GLOBAL + 23, DK_FIXED, 0, 0},
    [REC_SetDispCopyDst] = {B_GLOBAL + 24, DK_FIXED, 0, 0},
    [REC_SetDispCopyYScale] = {B_GLOBAL + 25, DK_FIXED, 0, 0},
    [REC_SetTexCopyDst] = {B_GLOBAL + 26, DK_FIXED, 0, 0},
};

static inline int dd_slot(u32 id, const u32* w) {
    if (id >= REC_COUNT) {
        return -1;
    }
    const DdRule* r = &k_dd_rule[id];
    switch (r->kind) {
    case DK_FIXED: return r->base;
    case DK_IDX: return w[0] < r->limit ? r->base + (int)(w[0] * r->mul) : -1;
    case DK_NBT: return w[0] < 32 ? r->base + (int)nbt_nrm(w[0]) : -1;
    case DK_VAT: return w[0] < 8 && w[1] < 32 ? r->base + (int)(w[0] * 32 + nbt_nrm(w[1])) : -1;
    case DK_DIV3: return w[0] / 3 < r->limit ? r->base + (int)(w[0] / 3) : -1;
    case DK_LIGHT: {
        u32 l = w[0] & 0xFF;
        return l != 0 && (l & (l - 1)) == 0 ? r->base + (31 - __builtin_clz(l)) : -1;
    }
    case DK_ITM: return w[0] >= GX_ITM_0 && w[0] < GX_ITM_0 + 3 ? r->base + (int)(w[0] - GX_ITM_0) : -1;
    default: return -1;
    }
}


/* 1: table `tbl` (at generation `gen`) holds call `id` with these words; else it notes them. */
static int dd_same(DdSlot* tbl, u32 gen, u32 id, const u32* w, u32 n) {
    int sl = n != 0 && n <= DD_WORDS ? dd_slot(id, w) : -1;
    if (sl >= 0) {
        DdSlot* d = &tbl[sl];
        /* one pass: the words are noted while they are compared (a store of an equal word changes nothing), with
         * no libc call; two words a turn so the compiler keeps the loop */
        u32 diff = (d->gen ^ gen) | ((u32)d->id ^ id) | ((u32)d->n ^ n);
        u32 i = 0;
        for (; i + 2 <= n; i += 2) {
            u32 a0 = w[i], a1 = w[i + 1];
            diff |= (d->w[i] ^ a0) | (d->w[i + 1] ^ a1);
            d->w[i] = a0;
            d->w[i + 1] = a1;
        }
        if (i < n) {
            diff |= d->w[i] ^ w[i];
            d->w[i] = w[i];
        }
        if (diff == 0) {
            return 1;
        }
        d->gen = gen;
        d->id = (u8)id;
        d->n = (u8)n;
        if (id == REC_SetChanCtrl || id == REC_SetChanAmbColor || id == REC_SetChanMatColor) {
            /* channel selectors overlap (COLOR0A0 covers COLOR0 and ALPHA0): only this one stays valid */
            int base = sl - (int)w[0];
            for (int c = 0; c < 6; c++) {
                if (c != (int)w[0]) {
                    tbl[base + c].gen = 0;
                }
            }
        }
    } else if (id == REC_ClearVtxDesc) {
        for (int a = 0; a < 32; a++) {
            tbl[a].gen = 0; /* the vertex description slots */
        }
    }
    return 0;
}

/* ---- The table where calls are applied (switch gxstatededup) ---- */
int gx_opt_statecache = 1; /* 1, or 2: gxstatecache=2, the TEV memo's verify (Debug mode) */
int gx_opt_statededup;
static DdSlot* s_dda;
static u32 s_dda_gen = 1;
static u32 s_dda_skipped, s_dda_calls;

int gx_dd_apply_same(u32 id, const u32* w, u32 n) {
    s_dda_calls++;
    if (dd_same(s_dda, s_dda_gen, id, w, n)) {
        s_dda_skipped++;
        return 1;
    }
    return 0;
}

/* gxown census (Debug only): 1 the dedup table already holds call `id` with these words, 0 it did not (they are
 * noted now), -1 the table has no slot for the call. The same table the setters use with gxstatededup: with the
 * switch off, only the census feeds it. */
int gx_dd_probe(u32 id, const u32* w, u32 n) {
    if (s_dda == NULL) {
        return -1;
    }
    int sl = n != 0 && n <= DD_WORDS ? dd_slot(id, w) : -1;
    int same = dd_same(s_dda, s_dda_gen, id, w, n);
    return sl < 0 ? -1 : same;
}

void gx_dd_apply_forget(void) {
    if (s_dda != NULL && ++s_dda_gen == 0) {
        memset(s_dda, 0, DD_SLOTS * sizeof(DdSlot));
        s_dda_gen = 1;
    }
}

/* ---- Memory reports ---- */

/* Memory reports (include/plat/memstable.h), on the reporting thread before they apply. */
static void mem_hook(int kind, const void* p, uint32_t n) {
    if (kind == PLAT_MEMSTABLE_RELEASE && gx_split_thr_game()) {
        gx_split_fence(GXF_RELEASE); /* gxsplit=1: released memory pending events may still read */
    }
    gx_tex_mem_event(kind, p, n, NULL); /* after the release fence: the copies recorded before it are registered */
}

/* plat_gpu_sync on the game thread (devupdate's pause at the frame hooks, the pause screen, a texture purge): the decode
 * thread may still end the frame (gxnofence) and records and submits on the same record; let it finish first. */
static void gpu_sync_pre(void) {
    if (t_game && gx_split_thr_game()) {
        gx_split_fence(GXF_DRAWDONE);
    }
}

static void move_hook(void* dst, const void* src, uint32_t n) { gx_tex_mem_event(GX_MEM_MOVE, dst, n, src); }

/* gx_tex.c's copy registry belongs to the thread that decodes. 1: the caller may change it now (it is the decode
 * thread, or the game thread with no decode thread: the registry is the game thread's); 0: another thread (queue the
 * change). */
int gx_quiesce(void) {
    if (gx_split_thr) {
        /* gxsplit=1: the registry is the decode thread's (it applies); the game thread waits for every event written
         * before the report, then queues it (the decode thread drains the queue before the next lookups) */
        if (gx_split_dec) {
            return 1;
        }
        if (t_game) {
            gx_split_fence(GXF_RELEASE);
        }
        return 0;
    }
    return t_game;
}

/* ---- Frames and counters ---- */

/* gxsplit=1 (gx_split.c): a fence's wait, counted in the line's fences (busy = frame - idle - fences) */
void gx_frame_fence_add(int why, u64 ticks) {
    if (port_gp_on > 0) {
        port_gp_wait(why, ticks); /* switch gameprof: the wait leaves the scope it ran in */
    }
    if ((unsigned)why < GXF_COUNT) {
        s_gs.fences[why]++;
        s_gs.t_fence[why] += ticks;
    }
}

/* The frame's draw sync (GXReadDrawSync after GXCopyDisp): from here to the next frame's start is the retrace wait. */
void gx_frame_sync_mark(void) {
    if (!s_after_copydisp) {
        return;
    }
    s_after_copydisp = 0;
    if (s_stats_every != 0) {
        s_idle_from = plat_ticks();
    }
}

void gx_frame_start(void) {
    if (s_idle_from != 0) {
        s_gs.t_idle += plat_ticks() - s_idle_from;
        s_idle_from = 0;
    }
}

static u32 us_of(u64 ticks, u32 frames) {
    return (u32)(ticks / (PLAT_TICKS_PER_SEC / 1000000u) / (frames ? frames : 1));
}

static u32 s_prev_idle, s_prev_fence, s_prev_gpu; /* PlatGpuStats cumulative counters at the last stats line */
static u32 s_prev_gidle, s_prev_glate, s_prev_gflush, s_prev_gents, s_prev_gruns;
static u32 s_prev_lovl, s_prev_ln; /* gxlatefence */
static u32 s_prev_kpieces, s_prev_kstarts, s_prev_kdecl, s_prev_kcuts, s_prev_krest, s_prev_kgap, s_prev_kflush; /* gpukick */

void gx_frame_copydisp(void) {
    plat_pmu_frame(); /* switch pmu=N: ARM11 counters per frame, next to these */
    s_after_copydisp = 1;
    if (s_stats_every == 0) {
        return;
    }
    u64 now = plat_ticks();
    s_frame_no++;
    if (s_last_frame_tick != 0) {
        s_gs.t_frame += now - s_last_frame_tick;
        s_gs.frames++;
    }
    s_last_frame_tick = now;
    if (s_gs.frames < s_stats_every) {
        return;
    }
    u32 f = s_gs.frames;
    u64 fence_all = 0;
    for (int i = 0; i < GXF_COUNT; i++) {
        fence_all += s_gs.t_fence[i];
    }
    u32 frame = us_of(s_gs.t_frame, f), idle = us_of(s_gs.t_idle, f), fence = us_of(fence_all, f);
    u32 busy = frame > idle + fence ? frame - idle - fence : 0;
    PlatGpuStats gs;
    plat_gpu_stats(&gs);
    u32 w_idle = (gs.submit_idle_us - s_prev_idle) / f, w_fence = (gs.submit_fence_us - s_prev_fence) / f;
    u32 g_sum = (gs.gpu_sum_us - s_prev_gpu) / f;
    s_prev_idle = gs.submit_idle_us;
    s_prev_fence = gs.submit_fence_us;
    s_prev_gpu = gs.gpu_sum_us;
    u32 work = busy > w_idle + w_fence ? busy - w_idle - w_fence : 0;
    /* gxsplit: its counters go on a line of their own just after this one (this line is at the log's 256-byte limit) */
    char split[160];
    gx_split_frame_stats(f, split, sizeof(split));
    PLOG_I("gxthread 0 frame %lu: game us: frame %lu busy %lu fences %lu idle %lu | render %lu (core 2 %lu%%) | "
           "work %lu wait render %lu wait gpu %lu gpu %lu",
           (unsigned long)s_frame_no, (unsigned long)frame, (unsigned long)busy, (unsigned long)fence,
           (unsigned long)idle, (unsigned long)gs.render_us,
           (unsigned long)(frame ? (u64)gs.render_us * 100u / frame : 0),
           (unsigned long)work, (unsigned long)w_idle, (unsigned long)w_fence, (unsigned long)g_sum);
    if (split[0] != 0) {
        PLOG_I("gxthread   split frame %lu:%s", (unsigned long)s_frame_no, split);
    }
    PLOG_I("gxthread   render (last frame): %lu us, %lu of them in C3D_FrameBegin's vblank wait; %lu records "
           "(segments %lu); syncs since boot %lu",
           (unsigned long)gs.render_us, (unsigned long)gs.begin_wait_us, (unsigned long)gs.records,
           (unsigned long)gs.segments, (unsigned long)gs.syncs);
    PLOG_I("gxthread   fences per frame (count, us): sync %lu.%02lu %lu, drawdone %lu.%02lu %lu, readback %lu.%02lu %lu, "
           "release %lu.%02lu %lu, full %lu.%02lu %lu, verify %lu.%02lu %lu",
           (unsigned long)(s_gs.fences[0] / f), (unsigned long)(s_gs.fences[0] * 100 / f % 100),
           (unsigned long)us_of(s_gs.t_fence[0], f), (unsigned long)(s_gs.fences[1] / f),
           (unsigned long)(s_gs.fences[1] * 100 / f % 100), (unsigned long)us_of(s_gs.t_fence[1], f),
           (unsigned long)(s_gs.fences[2] / f), (unsigned long)(s_gs.fences[2] * 100 / f % 100),
           (unsigned long)us_of(s_gs.t_fence[2], f), (unsigned long)(s_gs.fences[3] / f),
           (unsigned long)(s_gs.fences[3] * 100 / f % 100), (unsigned long)us_of(s_gs.t_fence[3], f),
           (unsigned long)(s_gs.fences[4] / f), (unsigned long)(s_gs.fences[4] * 100 / f % 100),
           (unsigned long)us_of(s_gs.t_fence[4], f), (unsigned long)(s_gs.fences[5] / f),
           (unsigned long)(s_gs.fences[5] * 100 / f % 100), (unsigned long)us_of(s_gs.t_fence[5], f));
    {
        /* native submit: the GPU's idle time between the end of one queue and the start of the next, per game frame; late:
         * the part before the record reached the render thread (the recording side was not done: starvation) */
        u32 di = (gs.gpu_idle_us - s_prev_gidle) / f, dl = (gs.gpu_late_us - s_prev_glate) / f;
        u32 df = (gs.gpu_flush_us - s_prev_gflush) / f, de = gs.gpu_ents - s_prev_gents, dr = gs.gpu_runs - s_prev_gruns;
        s_prev_gidle = gs.gpu_idle_us;
        s_prev_glate = gs.gpu_late_us;
        s_prev_gflush = gs.gpu_flush_us;
        s_prev_gents = gs.gpu_ents;
        s_prev_gruns = gs.gpu_runs;
        PLOG_I("gxthread   gpu idle per frame (native submit): before the run %lu us, of it record late %lu (starved), render "
               "thread %lu (heap flush %lu) | busy (gpu) %lu us | GX entries %lu.%02lu, queue runs %lu.%02lu",
               (unsigned long)di, (unsigned long)dl, (unsigned long)(di > dl ? di - dl : 0), (unsigned long)df,
               (unsigned long)g_sum, (unsigned long)(de / f), (unsigned long)(de * 100 / f % 100), (unsigned long)(dr / f),
               (unsigned long)(dr * 100 / f % 100));        if (gs.gpu_kstarts != s_prev_kstarts || gs.gpu_kdecl != s_prev_kdecl || gs.gpu_kcuts != s_prev_kcuts) {
            /* gpukick: per game frame; the idle above includes the mid-frame gaps (gap us) */
            PLOG_I("gxthread   gpukick per frame: pieces %lu.%02lu, streamed records %lu.%02lu, declined %lu.%02lu, drawn again whole "
                   "%lu.%02lu | GPU waited for a later piece %lu.%02lu times (%lu us) | later pieces' heap flush %lu us",
                   (unsigned long)((gs.gpu_kpieces - s_prev_kpieces) / f), (unsigned long)((gs.gpu_kpieces - s_prev_kpieces) * 100 / f % 100),
                   (unsigned long)((gs.gpu_kstarts - s_prev_kstarts) / f), (unsigned long)((gs.gpu_kstarts - s_prev_kstarts) * 100 / f % 100),
                   (unsigned long)((gs.gpu_kdecl - s_prev_kdecl) / f), (unsigned long)((gs.gpu_kdecl - s_prev_kdecl) * 100 / f % 100),
                   (unsigned long)((gs.gpu_kcuts - s_prev_kcuts) / f), (unsigned long)((gs.gpu_kcuts - s_prev_kcuts) * 100 / f % 100),
                   (unsigned long)((gs.gpu_krestarts - s_prev_krest) / f), (unsigned long)((gs.gpu_krestarts - s_prev_krest) * 100 / f % 100),
                   (unsigned long)((gs.gpu_kgap_us - s_prev_kgap) / f), (unsigned long)((gs.gpu_kflush_us - s_prev_kflush) / f));
            s_prev_kpieces = gs.gpu_kpieces;
            s_prev_kstarts = gs.gpu_kstarts;
            s_prev_kdecl = gs.gpu_kdecl;
            s_prev_kcuts = gs.gpu_kcuts;
            s_prev_krest = gs.gpu_krestarts;
            s_prev_kgap = gs.gpu_kgap_us;
            s_prev_kflush = gs.gpu_kflush_us;
        }
    }
    if (gs.late_n != s_prev_ln) {
        /* gxlatefence: the decode thread's work between the record's hand-over and the GPU wait (texture and shader-group
         * upkeep): it ran beside the GPU's last frame, so this much of the wait that follows is hidden */
        PLOG_I("gxthread   gxlatefence per frame: %lu deferred, overlapped work %lu us (fence wait after it: see fences/wait gpu)",
               (unsigned long)((gs.late_n - s_prev_ln) / f), (unsigned long)((gs.late_ovl_us - s_prev_lovl) / f));
        s_prev_ln = gs.late_n;
        s_prev_lovl = gs.late_ovl_us;
    }
    gx_tev_memo_log(f, (u32)(s_dda_skipped), (u32)(s_dda_calls));
    s_dda_skipped = s_dda_calls = 0;
    gx_bbox_stats_log(f);
    gx_fog_stats_log(f);
    gx_dirty_log(f);
    gx_memo_log(f); /* npcmemo */
    gx_ret_log(f); /* nmap */
    mc_log(f);     /* map draw cost timers (Debug mode) */
    gx_fifo_log(f);
    gx_immdirect_log(f);
    gx_nobj_log(f);
    gx_nspr_log(f);
    gx_splitcnt_log(f);
    gx_split_log(f);
    memset(&s_gs, 0, sizeof(s_gs));
}

/* ---- Set-up (GXInit, game thread) ---- */

void gx_frame_init(void) {
    t_game = 1;
    if (s_dda == NULL) {
        s_dda = calloc(DD_SLOTS, sizeof(DdSlot));
        /* gxstatecache=2: the TEV memo's verify, a gate of gxlobj and nmap (docs/PORT_3DS_SWITCHES.md); Debug mode only,
         * as every switch */
        gx_opt_statecache = plat_switch_int("gxstatecache", 1) == 2 ? 2 : 1;
        gx_opt_statededup = s_dda != NULL && plat_switch_int("gxstatededup", 0) != 0;
        if (gx_opt_statecache == 2) {
            PLOG_I("gxstatecache=2: every reused TEV setup is compiled again and compared (verify)");
        }
    }
    /* gxthreadstats=N: only these counters (a tick read per fence and frame), without gxstats' per-call timers */
    s_stats_every = (u32)plat_switch_int("gxthreadstats", plat_switch_int("gxstats", 0));
    mc_init(); /* map draw cost timers: Debug mode and gxthreadstats */
    gx_split_init();
    /* the copy registry (gx_tex.c) follows the memory reports */
    plat_memstable_set_hook(mem_hook);
    plat_memstable_set_move_hook(move_hook);
    plat_gpu_sync_pre_hook = gpu_sync_pre;
}
