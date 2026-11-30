/* Core split S4 (docs/PORT_3DS_CORESPLIT.md, section 4): the GX event ring, inline.
 *
 * Switch gxsplit (TEMPORARY, docs/PORT_3DS_SWITCHES.md): 0 off (default); 2 inline: at a converted draw boundary the
 * game side (core 0) writes the GX state it changed and the draw into a bounded ring, and the same thread decodes
 * the ring at once through the unchanged words side (PICA state build, uniform rows, route, conversion, frame list),
 * which then reads only gx_split_w (the state the events carried) and its own dirty word; 3: as 2, plus a check at
 * every draw event: gx_split_w and the versions equal the game side's (`gxsplit check` counts in the stats line).
 * Needs gxthread=0. S6 moves the decode to its own thread; nothing here waits.
 *
 * Converted (S4): immediate primitives on the gximmfl path (gx_draw_imm_fl), GXCopyTex (copy and clear), GXCopyDisp
 * (frame end, frame clear). Not converted yet (S5): display lists and batches, nmap, nanim, the CPU path; they keep
 * their direct route on the game thread, in program order between the events (the ring is empty whenever they run).
 *
 * Ring: RING_BYTES, heap, u32 words, 8-byte aligned events. Header word: kind << 24 | length in words (header
 * included, even). Events:
 *   EV_STATE:    wd (dirty bits for the words side), xf version, vtx version, vdesc version (2 words), then runs:
 *                (first 16-byte chunk << 16 | chunks), the chunks' bytes (of GxState).
 *   EV_IMM:      prim | fmt << 8, vertex count, caller, slot count, the slot values (4 bytes each: the converter reads
 *                at most 4 bytes of a pipe slot; the decode rebuilds the 8-byte slots).
 *   EV_COPYTEX:  destination, clear.
 *   EV_COPYDISP: clear, caller.
 * A state event goes before every draw event whose state changed. Its chunks are the 16-byte blocks of GxState that
 * differ from the game side's mirror of gx_split_w, compared only in the ranges that can have changed: the dirty
 * classes (TEV, TEX, CHAN), the matrices (xf version, CLIP/TEXROW), the vertex description, formats and arrays (vtx
 * and vdesc versions), and always the small rest (current matrices, projection, viewport, pixel engine, copies,
 * version). Full ring: drained (decoded) first, never dropped; an event larger than half the ring takes the direct
 * route. */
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

enum { EV_STATE = 1, EV_IMM, EV_COPYTEX, EV_COPYDISP };
#define HDR(k, n) ((u32)(k) << 24 | (u32)(n))
#define RING_BYTES (256u * 1024u) /* S1: one frame's events est. 85-224 KB with the whole frame converted */
#define SLOT_MAX 8192u /* pipe slots of one immediate event; more takes the direct route */
#define CHUNK 16u
#define NCHUNK ((sizeof(GxState) + CHUNK - 1) / CHUNK)
#define STATE_MAX_W (7u + NCHUNK * 5u + 1u)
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
    u32 ev[5], bytes[5], wraps, big, drains, takes;
    u32 chk, chk_bad;
    u32 rw, sw; /* state words written, slot words written */
} s_st;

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
#define EV_STATE_HDR 7u
static void dec_state(const u32* e, u32 n) {
    s_wdirty |= e[1];
    gx_split_w_xfv = e[2];
    s_w_vtxv = e[3];
    gx_split_w_vdv = (u64)e[5] << 32 | e[4];
    gx_split_w.version = e[6];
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
}

static void dec_one(const u32* e) {
    const u32 kind = e[0] >> 24, n = e[0] & 0xFFFFFFu;
    if (kind == EV_STATE) {
        dec_state(e, n);
        return;
    }
    if (gx_split_mode == 3) {
        dec_check(kind != EV_IMM);
    }
    switch (kind) {
    case EV_IMM:
        gx_begin_caller = (void*)e[3];
        {
            /* the 4-byte slot values back into pipe slots (the converter reads at most 4 bytes of a slot) */
            const u32 ns = e[4];
            const u32* v = e + 5;
            for (u32 i = 0; i < ns; i++) {
                s_slots[i].u32 = v[i];
            }
            s_k = gx_draw_imm_fl((u8)e[1], (u8)(e[1] >> 8), s_slots, e[2]);
        }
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
        s_rd += e[0] & 0xFFFFFFu;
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
    e[0] = HDR(kind, nw);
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

/* One 16-byte chunk of GxState copied into the event (a chunk next to the last one extends its run). */
static inline void chunk_put(SE* s, u32 c) {
    const u32* g = (const u32*)&gx + c * 4u;
    if (c != s->last + 1u || s->run == 0) {
        if (c == s->last) {
            return; /* a chunk two ranges share */
        }
        s->run = s->n++;
        s->e[s->run] = c << 16;
    }
    s->e[s->run]++;
    u32* d = s->e + s->n;
    if (__builtin_expect((c + 1u) * 16u <= (u32)sizeof(GxState), 1)) {
        d[0] = g[0];
        d[1] = g[1];
        d[2] = g[2];
        d[3] = g[3];
    } else {
        u32 k = 0;
        for (; k < (u32)(sizeof(GxState) / 4u) - c * 4u; k++) {
            d[k] = g[k];
        }
        for (; k < 4u; k++) {
            d[k] = 0;
        }
    }
    s->n += 4u;
    s->last = c;
    s->chunks++;
}

static inline void range_put(SE* s, u32 lo, u32 hi) {
    for (u32 c = lo / CHUNK, c1 = (hi + CHUNK - 1u) / CHUNK; c < c1; c++) {
        chunk_put(s, c);
    }
}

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
        vdv == s_m_vdv) {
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
        while (b != 0) {
            const u32 c = i * 32u + (u32)__builtin_ctz(b);
            b &= b - 1u;
            if (c < (u32)GX_CM_END) {
                chunk_put(&se, c);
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
    if (ns > SLOT_MAX || nw + STATE_MAX_W > s_cap / 2u) {
        s_st.big++;
        return gx_draw_imm_fl(prim, fmt, sl, n); /* too large for the ring: direct (the ring is empty) */
    }
    state_event(0);
    u32* e = ring_reserve(nw + 1u);
    e[1] = (u32)prim | (u32)fmt << 8;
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
    ring_commit(e, EV_IMM, nw);
    ring_drain();
    return s_k;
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
    for (int k = 1; k < 5; k++) {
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
    const u32 chk = s_st.chk, bad = s_st.chk_bad, big = s_st.big, wr = s_st.wraps;
    memset(&s_st, 0, sizeof(s_st));
    s_st.chk = chk;
    s_st.chk_bad = bad;
    s_st.big = big;
    s_st.wraps = wr;
}
