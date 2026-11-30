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
 *   EV_IMM:      prim | fmt << 8, vertex count, caller, pipe slots, pad, the slots (8 bytes each).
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
#define CHUNK 16u
#define NCHUNK ((sizeof(GxState) + CHUNK - 1) / CHUNK)
#define STATE_MAX_W (6u + NCHUNK * 5u + 1u)

static u32* s_ring;
static u32 s_cap, s_wr, s_rd; /* words; s_rd == s_wr: empty */
static u32 s_wdirty;          /* the words side's dirty word (GXWD) */
static u32 s_pend;            /* classes a direct draw took from gx_dirty since the last state event */
static int s_full = 1;        /* the next state event compares the whole state */
static GxState s_m;           /* game side: gx_split_w as the events left it */
static u32 s_m_xfv, s_m_vtxv;
static u64 s_m_vdv;
static u32 s_w_vtxv;          /* words side: the vtx version (S5's list cache reads it) */
static int s_k;               /* the decoded draw's answer (GXI_*), inline only */
static struct {
    u32 ev[5], bytes[5], wraps, big, drains, takes;
    u32 chk, chk_bad;
    u32 rn[9], rw; /* ranges compared, words compared */
} s_st;

/* ---- Words side (decode) ---- */

static void dec_check(void) {
    s_st.chk++;
    if (memcmp(&gx_split_w, &gx, sizeof(GxState)) == 0 && gx_split_w_xfv == gx_xf_version &&
        gx_split_w_vdv == gx_vdesc_ver[0] && s_w_vtxv == gx_vtx_version) {
        return;
    }
    if (s_st.chk_bad++ < 8) {
        const u8* a = (const u8*)&gx_split_w;
        const u8* b = (const u8*)&gx;
        u32 off = 0;
        while (off < sizeof(GxState) && a[off] == b[off]) {
            off++;
        }
        PLOG_W("gxsplit check: frame %lu, state differs at byte %lu of %lu (xfv %lu/%lu vtxv %lu/%lu)",
               (unsigned long)gx_perf_frame_no(), (unsigned long)off, (unsigned long)sizeof(GxState),
               (unsigned long)gx_split_w_xfv, (unsigned long)gx_xf_version, (unsigned long)s_w_vtxv,
               (unsigned long)gx_vtx_version);
    }
}

static void dec_state(const u32* e, u32 n) {
    s_wdirty |= e[1];
    gx_split_w_xfv = e[2];
    s_w_vtxv = e[3];
    gx_split_w_vdv = (u64)e[5] << 32 | e[4];
    u8* w = (u8*)&gx_split_w;
    for (u32 i = 6; i < n;) {
        const u32 r = e[i++];
        if (r == 0) {
            break; /* the pad word */
        }
        const u32 at = (r >> 16) * CHUNK;
        u32 bytes = (r & 0xFFFFu) * CHUNK;
        const u32 words = bytes / 4u;
        if (at + bytes > sizeof(GxState)) {
            bytes = (u32)sizeof(GxState) - at; /* the last chunk: GxState's own bytes only */
        }
        memcpy(w + at, e + i, bytes);
        i += words;
    }
}

static void dec_one(const u32* e) {
    const u32 kind = e[0] >> 24, n = e[0] & 0xFFFFFFu;
    if (kind == EV_STATE) {
        dec_state(e, n);
        return;
    }
    if (gx_split_mode == 3) {
        dec_check();
    }
    switch (kind) {
    case EV_IMM:
        gx_begin_caller = (void*)e[3];
        s_k = gx_draw_imm_fl((u8)e[1], (u8)(e[1] >> 8), (const PPCWGPipe*)(e + 6), e[2]);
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

enum { R_VDESC, R_ARR, R_MTX, R_XFT, R_CHAN, R_TEV, R_TEX, R_PIX, R_TAIL, R_N };
static const u16 s_rlo[R_N + 1] = {
    offsetof(GxState, vtx_desc),  offsetof(GxState, array_base), offsetof(GxState, pos_mtx), offsetof(GxState, cur_pnmtx),
    offsetof(GxState, num_texgens), offsetof(GxState, num_tev), offsetof(GxState, tex_map),
    offsetof(GxState, alpha_comp0), offsetof(GxState, copy_src), sizeof(GxState)};
#define R_ALWAYS (1u << R_TAIL) /* copies, sync, EFB size, box, version: every setter bumps the version */

/* The state event for what changed since the last one (none when nothing did). */
static void state_event(void) {
    const u32 d = gx_dirty, cls = d | s_pend;
    const u32 xfv = gx_xf_version, vtxv = gx_vtx_version;
    const u64 vdv = gx_vdesc_ver[0];
    u32 rm = R_ALWAYS;
    if (s_full) {
        rm = (1u << R_N) - 1u;
        s_full = 0;
    }
    rm |= (cls & GXD_TEV ? 1u << R_TEV : 0u) |
          (cls & GXD_CHAN ? 1u << R_CHAN : 0u) | (cls & (GXD_PIX | GXD_SCI) ? 1u << R_PIX : 0u);
    if (xfv != s_m_xfv || (cls & (GXD_CLIP | GXD_SCI | GXD_TEXROW | GXD_CHAN))) {
        rm |= 1u << R_XFT; /* current matrices (touch_xf), projection, viewport, z scale, texgen matrix ids */
    }
    u32 tm = gx_tex_marks; /* R_TEX: only the 16-byte chunks the setters marked */
    gx_tex_marks = 0;
    if (rm >> R_TEX & 1) {
        tm = ~0u;
    }
    rm &= ~(1u << R_TEX);
    u64 rows = gx_xf_rows; /* R_MTX: only the 48-byte slots the setters marked */
    gx_xf_rows = 0;
    if (rm >> R_MTX & 1) {
        rows = ~0ull;
    }
    rm &= ~(1u << R_MTX);
    if (vdv != s_m_vdv) {
        rm |= 1u << R_VDESC;
    }
    if (vtxv != s_m_vtxv) {
        rm |= 1u << R_ARR;
    }
    u32* e = ring_reserve(STATE_MAX_W);
    u32 n = 6, run = 0, last = 0xFFFFFFFFu;
    const u32* g = (const u32*)&gx;
    u32* m = (u32*)&s_m;
    const u32 gw = (u32)(sizeof(GxState) / 4u);
    for (u32 r = 0, sl = 0; r < R_N; r++) {
        u32 lo = s_rlo[r], hi = s_rlo[r + 1], rc = r;
        if (r == R_MTX) {
            if (rows == 0) {
                continue;
            }
            /* the next run of marked slots (r stays R_MTX until none is left) */
            while (!(rows >> sl & 1)) {
                sl++;
            }
            u32 se = sl;
            while (se < 64u && (rows >> se & 1)) {
                se++;
            }
            rows = se < 64u ? rows & (~0ull << se) : 0;
            lo = s_rlo[R_MTX] + sl * 48u;
            hi = s_rlo[R_MTX] + se * 48u;
            hi = hi < s_rlo[R_MTX + 1] ? hi : s_rlo[R_MTX + 1];
            sl = se;
            if (rows != 0) {
                r--; /* R_MTX again for the next run */
            }
            if (lo >= hi) {
                continue;
            }
        } else if (r == R_TEX) {
            if (tm == 0) {
                continue;
            }
            const u32 c0 = (u32)__builtin_ctz(tm);
            u32 ce = c0;
            while (ce < 32u && (tm >> ce & 1)) {
                ce++;
            }
            tm = ce < 32u ? tm & (~0u << ce) : 0;
            lo = s_rlo[R_TEX] + c0 * 16u;
            hi = s_rlo[R_TEX] + ce * 16u;
            hi = hi < s_rlo[R_TEX + 1] ? hi : s_rlo[R_TEX + 1];
            if (tm != 0) {
                r--; /* R_TEX again for the next run */
            }
            if (lo >= hi) {
                continue;
            }
        } else if (!(rm >> r & 1)) {
            continue;
        }
        const u32 c1 = (hi + CHUNK - 1u) / CHUNK;
        s_st.rn[rc]++;
        s_st.rw += (c1 - lo / CHUNK) * 4u;
        for (u32 c = lo / CHUNK; c < c1; c++) {
            const u32 w0 = c * 4u, wn = w0 + 4u <= gw ? 4u : gw - w0;
            u32 diff;
            if (__builtin_expect(wn == 4u, 1)) {
                diff = (g[w0] ^ m[w0]) | (g[w0 + 1] ^ m[w0 + 1]) | (g[w0 + 2] ^ m[w0 + 2]) | (g[w0 + 3] ^ m[w0 + 3]);
            } else {
                diff = 0;
                for (u32 k = 0; k < wn; k++) {
                    diff |= g[w0 + k] ^ m[w0 + k];
                }
            }
            if (diff == 0 || c == last) {
                continue;
            }
            if (run == 0 || c != last + 1u) {
                run = n++;
                e[run] = c << 16;
            }
            e[run]++;
            for (u32 k = 0; k < 4u; k++) {
                const u32 v = k < wn ? g[w0 + k] : 0u;
                e[n++] = v;
                if (k < wn) {
                    m[w0 + k] = v;
                }
            }
            last = c;
        }
    }
    if (n == 6 && d == 0 && xfv == s_m_xfv && vtxv == s_m_vtxv && vdv == s_m_vdv) {
        s_pend = 0;
        return; /* nothing for the words side */
    }
    e[1] = d;
    e[2] = xfv;
    e[3] = vtxv;
    e[4] = (u32)vdv;
    e[5] = (u32)(vdv >> 32);
    gx_dirty = 0;
    s_pend = 0;
    s_m_xfv = xfv;
    s_m_vtxv = vtxv;
    s_m_vdv = vdv;
    ring_commit(e, EV_STATE, n);
}

int gx_split_imm(u8 prim, u8 fmt, const PPCWGPipe* sl, u32 n) {
    if (n == 0) {
        return GXI_NONE;
    }
    if (gx_draw_imm_old()) {
        return GXI_OLD; /* the game side's flags: the GxVertex path (direct) */
    }
    gx_batch_flush(); /* an open batch (direct route) draws before this one */
    u32 vw;
    const u32 ns = n * gx_imm_plan_slots(gx_imm_plan(fmt, &vw));
    const u32 nw = 6u + ns * 2u;
    if (nw + STATE_MAX_W > s_cap / 2u) {
        s_st.big++;
        return gx_draw_imm_fl(prim, fmt, sl, n); /* too large for the ring: direct (the ring is empty) */
    }
    state_event();
    u32* e = ring_reserve(nw);
    e[1] = (u32)prim | (u32)fmt << 8;
    e[2] = n;
    e[3] = (u32)gx_begin_caller;
    e[4] = ns;
    e[5] = 0;
    memcpy(e + 6, sl, ns * sizeof(PPCWGPipe));
    ring_commit(e, EV_IMM, nw);
    ring_drain();
    return s_k;
}

void gx_split_copy_tex(void* dest, GXBool clear) {
    state_event();
    u32* e = ring_reserve(4);
    e[1] = (u32)dest;
    e[2] = clear;
    ring_commit(e, EV_COPYTEX, 3);
    ring_drain();
}

void gx_split_copy_disp(GXBool clear, const void* caller) {
    state_event();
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
    s_cap = RING_BYTES / 4u;
    s_wdirty = gx_dirty;
    gx_dirty = 0;
    gx_split_mode = m;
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
    PLOG_I("gxsplit   ranges per frame vdesc %lu arrays %lu matrix runs %lu xft %lu chan %lu tev %lu tex %lu pix %lu "
           "tail %lu, words compared %lu",
           (unsigned long)(s_st.rn[0] / f), (unsigned long)(s_st.rn[1] / f), (unsigned long)(s_st.rn[2] / f),
           (unsigned long)(s_st.rn[3] / f), (unsigned long)(s_st.rn[4] / f), (unsigned long)(s_st.rn[5] / f),
           (unsigned long)(s_st.rn[6] / f), (unsigned long)(s_st.rn[7] / f), (unsigned long)(s_st.rn[8] / f),
           (unsigned long)(s_st.rw / f));
    const u32 chk = s_st.chk, bad = s_st.chk_bad, big = s_st.big, wr = s_st.wraps;
    memset(&s_st, 0, sizeof(s_st));
    s_st.chk = chk;
    s_st.chk_bad = bad;
    s_st.big = big;
    s_st.wraps = wr;
}
