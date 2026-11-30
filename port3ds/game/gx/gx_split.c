/* Core split S4/S5 (docs/PORT_3DS_CORESPLIT.md, section 4): the GX event ring, inline.
 *
 * Switch gxsplit (TEMPORARY, docs/PORT_3DS_SWITCHES.md): 0 off (default); 2 inline: at every draw boundary the game
 * side (core 0) writes the GX state it changed and the draw into a bounded ring, and the same thread decodes the ring
 * at once through the unchanged words side (PICA state build, uniform rows, route, conversion, frame list), which then
 * reads only gx_split_w (the state the events carried) and its own dirty word; 3: as 2, plus a check at every draw
 * event: gx_split_w and the versions equal the game side's (`gxsplit check` counts in the stats line). Needs
 * gxthread=0. S6 moves the decode to its own thread; nothing here waits.
 *
 * Converted: immediate primitives on the gximmfl path (S4; S5: their CPU path decided and drawn on the words side, the
 * arrays they index copied), GXCopyTex, GXCopyDisp (S4); S5: cached display-list hits (the stream, or the CPU replay
 * the route picks), batch opens and closes (dlcache, nmap meshes), every gx_draw_vertices draw (list decodes, the
 * GxVertex path: the vertices copied), nanim meshes (tuples, triangle list and the arrays they index copied), nmap's
 * context, classes and after step (marks on the next entries, no event of their own). The `gxsplit S5` line counts
 * the draw boundaries that still ran outside an event ("direct-route draws"; 0 in the steady frames measured).
 * Answers the game side still reads at once (inline only; S6 must make them data-only or move the decision): a list
 * hit's "drawn by the shader" bit (batch forming), a batch open's result, a nanim draw's GXI_* (its GX-path fallback).
 *
 * Ring: RING_BYTES, heap, u32 words, 8-byte aligned entries. Header word: kind << 24 | flags << 16 | length in words
 * (header included, even). The flags are nmap steps that run before the entry (after step, context). Entries:
 *   EV_STATE:    wd (dirty bits for the words side), xf version, vtx version, vdesc version (2 words), state version,
 *                nmap classes to run after the state (0: none), then runs (first 16-byte chunk << 16 | chunks), the
 *                chunks' bytes (of GxState).
 *   EV_IMM:      prim | fmt << 8 | span words << 16, vertex count, caller, slot count, the slot values (4 bytes each:
 *                the converter reads at most 4 bytes of a pipe slot; the decode rebuilds the 8-byte slots), the span
 *                records (gx_imm_spans: attribute, offset, bytes, the array bytes the indexed steps read).
 *   EV_COPYTEX:  destination, clear.
 *   EV_COPYDISP: clear, caller.
 *   EV_CALL:     fn, its words (a state event before it); EV_CALLNS: the same without a state event (a batch's close).
 *   EV_VERTS:    prim, count, caller, the GxVertex array.
 * The state event's chunks are the 16-byte blocks of GxState the setters marked since the last one (no comparison).
 * Full ring: drained (decoded) first, never dropped; an event larger than half the ring takes the direct route. */
#include <malloc.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "gx_internal.h"
#include "plat/plat.h"

int gx_split_mode;
int gx_split_dec;
GxState gx_split_w;
GxState* gx_wp = &gx;
u32 gx_split_w_xfv;
u64 gx_split_w_vdv;

enum { EV_STATE = 1, EV_IMM, EV_COPYTEX, EV_COPYDISP, EV_CALL, EV_CALLNS, EV_VERTS, EV_KINDS };
#define HDR(k, n) ((u32)(k) << 24 | (u32)(n))
#define RING_BYTES (256u * 1024u) /* S1: one frame's events est. 85-224 KB with the whole frame converted */
#define SLOT_MAX 8192u /* pipe slots of one immediate event; more takes the direct route */
#define CHUNK 16u
#define NCHUNK ((sizeof(GxState) + CHUNK - 1) / CHUNK)
#define STATE_MAX_W (8u + NCHUNK * 5u + 1u)
#define s_rlo_mtx offsetof(GxState, pos_mtx)
#define s_rlo_xft offsetof(GxState, cur_pnmtx)
#define s_rlo_tex offsetof(GxState, tex_map)
#define s_rlo_pix offsetof(GxState, alpha_comp0)
#define s_rlo_copy offsetof(GxState, copy_src)

static u32* s_ring;
static u32 s_cap, s_wr, s_rd; /* words; s_rd == s_wr: empty */
static u32 s_wdirty;          /* the words side's dirty word (GXWD) */
static u32 s_pend;            /* classes a direct draw took from gx_dirty since the last state event */
static int s_abl;             /* Debug tool gxsplitabl (with ablate=gxwords): 1 no state diff, 2 no slot copy */
static int s_full = 1;        /* the next state event compares the whole state */
static u32 s_m_xfv, s_m_vtxv, s_m_ver; /* game side: the versions the last state event carried */
static u64 s_m_vdv;
static u32 s_w_vtxv;          /* words side: the vtx version (S5's list cache reads it) */
static PPCWGPipe* s_slots;    /* decode: the primitive's pipe slots, rebuilt from the event */
static int s_k;               /* the decoded draw's answer (GXI_*), inline only */
static struct {
    u32 ev[EV_KINDS], bytes[EV_KINDS], wraps, big, drains, takes;
    u32 chk, chk_bad;
    u32 rw, sw;   /* state words written, slot words written */
    u32 spw;      /* span words written (indexed attributes' array copies) */
    u32 direct;   /* words-side draw boundaries outside an event (the direct route) */
    u32 clslate;  /* nmap classes whose state event came after another GX state change (expected 0) */
} s_st;
static u32* s_co;  /* the open call event */
static u32 s_cok;  /* its kind */
static u32 s_cmax; /* its room (words after the header) */
/* span records in force (gx_split_span_apply): the attributes and the array bases they replaced */
static u8 s_sp_attr[GX_VA_MAX_ATTR];
static const u8* s_sp_base[GX_VA_MAX_ATTR];
static u32 s_sp_n;
/* game side: nmap steps not written yet (gx_split_nmap_*): flags for the next entry, the classes for the next state event */
enum { F_AFTER0 = 1u, F_AFTER1 = 2u, F_CTX = 4u };
static u32 s_pflags;
static void* s_pcls;
static void flush_pending(void);
static u32 s_pcls_ver, s_pcls_xfv;

/* ---- Words side (decode) ---- */

/* gxsplit=3: the state the words side holds equals the game side's. The copy fields are sent with the copy events
 * only (nothing else reads them), so a draw event checks the state below them and the EFB size; a copy event checks
 * the copy fields too. */
static void dec_check(int copy) {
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
    if (off >= sizeof(GxState) && gx_split_w_xfv == gx_xf_version && gx_split_w_vdv == gx_vdesc_ver[0] &&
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

/* A state event: the words side's dirty bits, the versions, the state version, then the runs of chunks. */
#define EV_STATE_HDR 8u
static void dec_state(const u32* e, u32 n) {
    s_wdirty |= e[1];
    gx_split_w_xfv = e[2];
    s_w_vtxv = e[3];
    gx_split_w_vdv = (u64)e[5] << 32 | e[4];
    gx_split_w.version = e[6];
    const u32 cls = e[7];
    u32* w = (u32*)&gx_split_w;
    for (u32 i = EV_STATE_HDR; i < n;) {
        const u32 r = e[i++];
        if (r == 0) {
            break; /* the pad word */
        }
        u32 at = (r >> 16) * (CHUNK / 4u);
        u32 words = (r & 0xFFFFu) * (CHUNK / 4u);
        const u32* src = e + i;
        i += words;
        if (at + words > (u32)(sizeof(GxState) / 4u)) {
            words = (u32)(sizeof(GxState) / 4u) - at; /* the last chunk: GxState's own words only */
        }
        for (u32 k = 0; k < words; k++) {
            w[at + k] = src[k];
        }
    }
    if (cls != 0 && !(__builtin_expect(s_abl & 16, 0) && gx_perf_frame_no() >= 800u)) {
        gx_ret_w_cls((void*)cls); /* an nmap item's classes, from the state this event completed */
    }
}

static void dec_one(const u32* e) {
    const u32 kind = e[0] >> 24, n = e[0] & 0xFFFFu, fl = e[0] >> 16 & 0xFFu;
    if (fl != 0 && !(__builtin_expect(s_abl & 16, 0) && gx_perf_frame_no() >= 800u)) {
        /* nmap steps that came before this entry (program order): the last item's after step, then the next item's
         * context (the state it reads is the words side's state now) */
        if (fl & (F_AFTER0 | F_AFTER1)) {
            gx_ret_w_after((fl & F_AFTER1) != 0);
        }
        if (fl & F_CTX) {
            gx_ret_w_ctx();
        }
    }
    if (kind == EV_STATE) {
        if (__builtin_expect(s_abl & 32, 0) && gx_perf_frame_no() >= 800u) {
            return; /* gxsplitabl=32 (with 16; Debug, timing only): the state events are not decoded either */
        }
        dec_state(e, n);
        return;
    }
    if (__builtin_expect(s_abl & 16, 0) && kind != EV_COPYTEX && kind != EV_COPYDISP && gx_perf_frame_no() >= 800u) {
        s_k = 1; /* gxsplitabl=16 (Debug, timing only): from frame 800 the draws are not decoded; every answer is "drawn" */
        return;
    }
    if (gx_split_mode == 3 && kind != EV_CALLNS) {
        dec_check(kind == EV_COPYTEX || kind == EV_COPYDISP);
    }
    switch (kind) {
    case EV_IMM:
        gx_begin_caller = (void*)e[3];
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
                gx_imm_cpu_w(prim, fmt, s_slots, e[2], s_k == GXI_OLD);
                s_k = GXI_DONE;
            }
            if (spw != 0) {
                gx_split_span_restore();
            }
        }
        break;
    case EV_CALL:
    case EV_CALLNS: s_k = (int)((GxSplitFn)e[1])(e + 2); break;
    case EV_VERTS:
        gx_begin_caller = (void*)e[3];
        gx_draw_vertices((u8)e[1], (const GxVertex*)(e + 4), e[2]);
        break;
    case EV_COPYTEX: gx_copy_tex_w((void*)e[1], (GXBool)e[2]); break;
    case EV_COPYDISP: gx_copy_disp_w((GXBool)e[1], (const void*)e[2]); break;
    default: plat_fatal("gxsplit: event kind %lu", (unsigned long)kind);
    }
}

/* Every event written so far is decoded (inline: on this thread, now). */
static void ring_drain(void) {
    if (s_rd == s_wr) {
        return;
    }
    gx_split_dec = 1;
    gx_wp = &gx_split_w;
    while (s_rd != s_wr) {
        const u32* e = s_ring + s_rd;
        s_rd += e[0] & 0xFFFFu;
        dec_one(e);
    }
    gx_wp = &gx;
    gx_split_dec = 0;
}

/* ---- Game side (write) ---- */

/* Room for nw words at the write index (the ring drained first when it has none; a wrap drains and starts at 0). */
static u32* ring_reserve(u32 nw) {
    if (s_wr + nw > s_cap) {
        ring_drain();
        s_wr = s_rd = 0;
        s_st.wraps++;
    }
    return s_ring + s_wr;
}

static void ring_commit(u32* e, u32 kind, u32 nw) {
    if (nw & 1u) {
        e[nw++] = 0; /* events stay 8-byte aligned; a state event's pad word is an empty run */
    }
    e[0] = HDR(kind, nw) | s_pflags << 16; /* pending nmap steps run first */
    s_pflags = 0;
    s_wr += nw;
    s_st.ev[kind]++;
    s_st.bytes[kind] += nw * 4u;
}

u32* gx_split_wd_slow(void) {
    if (!gx_split_dec) {
        /* a direct (not converted) draw reads the words side's dirty word: it takes the game side's bits, and the
         * next state event carries those classes to gx_split_w */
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

/* The state event being built: the ring position, the open run, the last chunk written, the chunks written. */
typedef struct {
    u32* e;
    u32 n, run, last, chunks;
} SE;

/* Chunks [c0, c1) of GxState copied into the event as one run (a run next to the last one extends it; a first chunk
 * the last range wrote already is skipped). */
static inline void chunks_put(SE* s, u32 c0, u32 c1) {
    if (s->chunks != 0 && c0 == s->last) {
        c0++; /* a chunk two ranges share */
    }
    if (c0 >= c1) {
        return;
    }
    if (c0 != s->last + 1u || s->run == 0) {
        s->run = s->n++;
        s->e[s->run] = c0 << 16;
    }
    const u32 k = c1 - c0;
    s->e[s->run] += k;
    u32* d = s->e + s->n;
    const u32* g = (const u32*)&gx + c0 * 4u;
    u32 w = k * 4u;
    if (__builtin_expect(c1 * 16u > (u32)sizeof(GxState), 0)) {
        const u32 have = (u32)(sizeof(GxState) / 4u) - c0 * 4u; /* the last chunk: GxState's own words, then 0 */
        for (u32 i = have; i < w; i++) {
            d[i] = 0;
        }
        w = have;
    }
    for (u32 i = 0; i < w; i++) {
        d[i] = g[i];
    }
    s->n += k * 4u;
    s->last = c1 - 1u;
    s->chunks += k;
}

static inline void range_put(SE* s, u32 lo, u32 hi) { chunks_put(s, lo / CHUNK, (hi + CHUNK - 1u) / CHUNK); }

/* The state event for what changed since the last one (none when nothing did). `copy`: a copy event follows, which
 * reads the copy fields (they are sent with it and with the first event only). Only what the setters marked is
 * copied: the chunks below the texture block (gx_cmarks), the 48-byte matrix slots (gx_xf_rows), the texture
 * chunks (gx_tex_marks); the pixel-engine block when its class is dirty. No comparison: a marked chunk that came
 * back to its old value is sent again (rare). */
static void state_event(int copy) {
    const u32 d = gx_dirty, cls = d | s_pend;
    const u32 xfv = gx_xf_version, vtxv = gx_vtx_version, ver = gx.version;
    const u64 vdv = gx_vdesc_ver[0];
    const int full = s_full;
    s_full = 0;
    u32 tm = gx_tex_marks;
    gx_tex_marks = 0;
    u64 rows = gx_xf_rows;
    gx_xf_rows = 0;
    u32 cm[GX_CM_WORDS], any = tm | (u32)rows | (u32)(rows >> 32);
    for (u32 i = 0; i < GX_CM_WORDS; i = i + 1u == GX_CM_LO_W ? GX_CM_HI_W0 : i + 1u) {
        cm[i] = gx_cmarks[i];
        any |= cm[i];
        gx_cmarks[i] = 0;
    }
    if (__builtin_expect(s_abl & 1, 0) && !full) {
        return; /* timing only: the words side keeps the state it has */
    }
    if (any == 0 && !full && !copy && d == 0 && cls == 0 && ver == s_m_ver && xfv == s_m_xfv && vtxv == s_m_vtxv &&
        vdv == s_m_vdv && s_pcls == NULL) {
        return; /* nothing for the words side */
    }
    if (full) {
        tm = ~0u;
        rows = ~0ull;
        for (u32 i = 0; i < GX_CM_WORDS; i = i + 1u == GX_CM_LO_W ? GX_CM_HI_W0 : i + 1u) {
            cm[i] = ~0u;
        }
    }
    u32* e = ring_reserve(STATE_MAX_W);
    SE se = {e, EV_STATE_HDR, 0, 0xFFFFFFFFu, 0};
    while (rows != 0) { /* the runs of marked 48-byte slots */
        const u32 sl = (u32)__builtin_ctzll(rows);
        u32 sx = sl;
        while (sx < 64u && (rows >> sx & 1)) {
            sx++;
        }
        rows = sx < 64u ? rows & (~0ull << sx) : 0;
        u32 hi = s_rlo_mtx + sx * 48u;
        hi = hi < s_rlo_xft ? hi : s_rlo_xft;
        range_put(&se, s_rlo_mtx + sl * 48u, hi);
    }
    for (u32 i = 0; i < GX_CM_WORDS; i = i + 1u == GX_CM_LO_W ? GX_CM_HI_W0 : i + 1u) {
        u32 b = cm[i];
        while (b != 0) { /* runs of marked chunks */
            const u32 s0 = (u32)__builtin_ctz(b);
            const u32 r = ~(b >> s0);
            const u32 len = r == 0 ? 32u - s0 : (u32)__builtin_ctz(r);
            b = len + s0 >= 32u ? 0 : b & (~0u << (s0 + len));
            const u32 c0 = i * 32u + s0;
            u32 c1 = c0 + len;
            c1 = c1 < (u32)GX_CM_END ? c1 : (u32)GX_CM_END;
            if (c0 < c1) {
                chunks_put(&se, c0, c1);
            }
        }
    }
    while (tm != 0) { /* the runs of marked 16-byte chunks of the texture block */
        const u32 c0 = (u32)__builtin_ctz(tm);
        u32 ce = c0;
        while (ce < 32u && (tm >> ce & 1)) {
            ce++;
        }
        tm = ce < 32u ? tm & (~0u << ce) : 0;
        u32 hi = s_rlo_tex + ce * 16u;
        hi = hi < s_rlo_pix ? hi : s_rlo_pix;
        if (s_rlo_tex + c0 * 16u < hi) {
            range_put(&se, s_rlo_tex + c0 * 16u, hi);
        }
    }
    if (full || (cls & (GXD_PIX | GXD_SCI))) {
        range_put(&se, s_rlo_pix, s_rlo_copy);
    }
    if (full || copy) {
        range_put(&se, s_rlo_copy, (u32)sizeof(GxState));
    }
    s_st.rw += se.chunks * 4u;
    e[1] = d;
    e[2] = xfv;
    e[3] = vtxv;
    e[4] = (u32)vdv;
    e[5] = (u32)(vdv >> 32);
    e[6] = ver;
    e[7] = (u32)s_pcls;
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
    ring_commit(e, EV_STATE, se.n);
}

/* nslots: the pipe slots the game wrote for the primitive (0: not known, the plan says). */
int gx_split_imm(u8 prim, u8 fmt, const PPCWGPipe* sl, u32 n, u32 nslots) {
    if (n == 0) {
        return GXI_NONE;
    }
    if (gx_draw_imm_old()) {
        return GXI_OLD; /* the game side's flags: the GxVertex path (direct) */
    }
    gx_batch_flush(); /* an open batch (direct route) draws before this one */
    u32 ns = nslots;
    if (ns == 0) {
        u32 vw;
        ns = n * gx_imm_plan_slots(gx_imm_plan(fmt, &vw));
    }
    const u32 nw = 5u + ns;
    const u32 spmax = gx_imm_spans_any() ? GX_SPLIT_SPAN_MAX_W : 0u;
    if (ns > SLOT_MAX || nw + spmax + STATE_MAX_W > s_cap / 2u) {
        s_st.big++;
        flush_pending();
        return gx_draw_imm_fl(prim, fmt, sl, n); /* too large for the ring: direct (the ring is empty) */
    }
    state_event(0);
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
        /* S6: the game may change the arrays before the words side reads them: the spans the draw indexes go along */
        spw = gx_imm_spans(fmt, sl, sizeof(PPCWGPipe), n, d + e[4], spmax);
        if (spw == ~0u) {
            s_st.big++;
            flush_pending(); /* the state event; the draw then goes direct with the ring empty */
            return gx_draw_imm_fl(prim, fmt, sl, n);
        }
        s_st.spw += spw;
    }
    e[1] = (u32)prim | (u32)fmt << 8 | spw << 16;
    ring_commit(e, EV_IMM, nw + spw);
    ring_drain();
    return s_k;
}

/* ---- S5: call events, vertex events, spans, the direct-route count ---- */

u32* gx_split_call_open(GxSplitFn fn, u32 nw, int nostate) {
    if (__builtin_expect(gx_split_dec, 0)) {
        plat_fatal("gxsplit: an event written while one decodes (%p)", (void*)fn);
    }
    if (nw + 3u + STATE_MAX_W > s_cap / 2u) {
        s_st.big++;
        flush_pending();
        return NULL;
    }
    if (!nostate || s_pcls != NULL) {
        state_event(0); /* (a no-state call still lets pending nmap classes run first) */
    }
    u32* e = ring_reserve(nw + 3u);
    e[1] = (u32)fn;
    s_co = e;
    s_cok = nostate ? EV_CALLNS : EV_CALL;
    s_cmax = nw;
    return e + 2;
}

u32 gx_split_call_close(u32 nw) {
    if (nw > s_cmax) {
        plat_fatal("gxsplit: call event of %lu words in %lu", (unsigned long)nw, (unsigned long)s_cmax);
    }
    ring_commit(s_co, s_cok, nw + 2u);
    ring_drain();
    return (u32)s_k;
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

static u32 w_nop(const u32* a) {
    (void)a;
    return 0;
}

/* Before a direct route: the pending nmap steps into the ring (and decoded), so they keep their place. */
static void flush_pending(void) {
    if (s_pcls != NULL) {
        state_event(0);
    }
    if (s_pflags != 0) {
        u32* e = ring_reserve(4);
        e[1] = (u32)w_nop;
        ring_commit(e, EV_CALLNS, 2);
    }
    ring_drain();
}

void gx_split_call_abort(void) {
    s_st.big++;
    flush_pending();
    ring_drain(); /* the state event written before it; the direct route then finds the ring empty */
}

int gx_split_verts(u8 prim, const GxVertex* v, u32 n) {
    const u32 vw = (u32)(sizeof(GxVertex) / 4u) * n;
    _Static_assert(sizeof(GxVertex) % 4u == 0, "GxVertex in words");
    if (vw + 5u + STATE_MAX_W > s_cap / 2u) {
        s_st.big++;
        flush_pending();
        return 0;
    }
    gx_batch_flush(); /* gx_draw_vertices' own first step: an open batch draws before this */
    state_event(0);
    u32* e = ring_reserve(vw + 5u);
    e[1] = prim;
    e[2] = n;
    e[3] = (u32)gx_begin_caller;
    memcpy(e + 4, v, vw * 4u);
    ring_commit(e, EV_VERTS, vw + 4u);
    ring_drain();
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
    for (u32 i = 0; i < 8u; i++) {
        if (s_sites[i] == site) {
            return;
        }
        if (s_sites[i] == NULL) {
            s_sites[i] = site;
            PLOG_I("gxsplit: direct-route draw from %p (frame %lu)", site, (unsigned long)gx_perf_frame_no());
            return;
        }
    }
}

void gx_split_copy_tex(void* dest, GXBool clear) {
    state_event(1);
    u32* e = ring_reserve(4);
    e[1] = (u32)dest;
    e[2] = clear;
    ring_commit(e, EV_COPYTEX, 3);
    ring_drain();
}

void gx_split_copy_disp(GXBool clear, const void* caller) {
    state_event(1);
    u32* e = ring_reserve(4);
    e[1] = clear;
    e[2] = (u32)caller;
    ring_commit(e, EV_COPYDISP, 3);
    ring_drain();
}

/* gx_opts_init (every gx_state_init): the switch once, and the next state event carries the whole state. */
void gx_split_ring_init(void) {
    static int s_done;
    s_full = 1;
    if (s_done) {
        return;
    }
    s_done = 1;
    int m = plat_switch_int("gxsplit", 0);
    if (m != 2 && m != 3) {
        return;
    }
    if (gx_rec_mode != 0) {
        PLOG_W("gxsplit=%d ignored: it needs gxthread=0", m);
        return;
    }
    s_ring = (u32*)memalign(8, RING_BYTES);
    if (s_ring == NULL) {
        PLOG_W("gxsplit=%d ignored: no memory for the %u KB ring", m, RING_BYTES / 1024u);
        return;
    }
    s_slots = (PPCWGPipe*)memalign(8, SLOT_MAX * sizeof(PPCWGPipe));
    if (s_slots == NULL) {
        free(s_ring);
        s_ring = NULL;
        PLOG_W("gxsplit=%d ignored: no memory for the slot buffer", m);
        return;
    }
    s_cap = RING_BYTES / 4u;
    s_wdirty = gx_dirty;
    gx_dirty = 0;
    gx_split_mode = m;
    s_abl = plat_debug() ? plat_switch_int("gxsplitabl", 0) : 0;
    PLOG_I("gxsplit=%d: GX events through a %u KB ring, decoded inline (immediate draws, copies, frame end)%s", m,
           RING_BYTES / 1024u, m == 3 ? ", state checked at every draw event" : "");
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
           "(state %lu, imm %lu) | direct takes %lu, oversize %lu, wraps %lu | check %lu, mismatches %lu (total)",
           (unsigned long)gx_perf_frame_no(), (unsigned long)(ev / f), (unsigned long)(s_st.ev[EV_STATE] / f),
           (unsigned long)(s_st.ev[EV_IMM] / f), (unsigned long)(s_st.ev[EV_COPYDISP] / f),
           (unsigned long)s_st.ev[EV_COPYTEX], (unsigned long)(by / f),
           (unsigned long)(s_st.bytes[EV_STATE] / f), (unsigned long)(s_st.bytes[EV_IMM] / f),
           (unsigned long)(s_st.takes / f), (unsigned long)s_st.big, (unsigned long)s_st.wraps,
           (unsigned long)s_st.chk, (unsigned long)s_st.chk_bad);
    PLOG_I("gxsplit   per frame: state words written %lu, slot words written %lu; per event (%lu): state %lu, slots %lu",
           (unsigned long)(s_st.rw / f), (unsigned long)(s_st.sw / f), (unsigned long)(ev / f),
           (unsigned long)(ev != 0 ? s_st.rw / ev : 0), (unsigned long)(ev != 0 ? s_st.sw / ev : 0));
    PLOG_I("gxsplit S5 per frame: call events %lu (%lu KB), no-state calls %lu, vertex events %lu (%lu KB), span KB %lu | "
           "direct-route draws %lu, nmap classes late %lu (total)",
           (unsigned long)(s_st.ev[EV_CALL] / f), (unsigned long)(s_st.bytes[EV_CALL] / f / 1024u),
           (unsigned long)(s_st.ev[EV_CALLNS] / f), (unsigned long)(s_st.ev[EV_VERTS] / f),
           (unsigned long)(s_st.bytes[EV_VERTS] / f / 1024u), (unsigned long)(s_st.spw * 4u / f / 1024u),
           (unsigned long)(s_st.direct / f), (unsigned long)s_st.clslate);
    const u32 chk = s_st.chk, bad = s_st.chk_bad, big = s_st.big, wr = s_st.wraps, cl = s_st.clslate;
    memset(&s_st, 0, sizeof(s_st));
    s_st.chk = chk;
    s_st.chk_bad = bad;
    s_st.big = big;
    s_st.wraps = wr;
    s_st.clslate = cl;
}
