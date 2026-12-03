/* Retained objects (port3ds/nobj.h; docs/PORT_3DS_NATIVE_RENDER.md): the draw, the verify and the counters.
 * Game thread only (gximmfl implies gxthread=0). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gx_internal.h"
#include "gx_nobj_bake.h"
#include "plat/plat.h"
#include "port3ds/posecost.h"

/* A mesh's tuples widened to pipe slots for the conversion plan (heap, on first use; NOBJ_MAX_BAKE_VERTS x
 * NOBJ_MAX_SLOTS slots, 192 KB). The u16 view of a slot is its low bytes. */
static PPCWGPipe* s_exp;

static const PPCWGPipe* widen(const uint16_t* t, u32 n, PPCWGPipe* out) {
    for (u32 i = 0; i < n; i++) {
        out[i].u32 = t[i]; /* the plan reads the u16 (or u8) view */
    }
    return out;
}

static struct {
    u32 draws, verts, src_verts, idx; /* native draws, their unique vertices, the vertices GX would send, indices */
    u32 none;                         /* nothing to draw (empty target, cull all) */
    u32 fb[NOBJ_F_COUNT];             /* fallbacks by reason (draws) */
    u32 pw[NOBJ_P_MASKS];             /* paper fallbacks by the mask of failing tests */
    u32 v_checks, v_bad, v_skipped;   /* verify */
    u32 vc_draws, vc_changed;         /* vchg: native draws noted, those whose pose arrays changed */
} s_ns;

int port_nobj_vchg = -1;

int nobj_available(void) {
    if (port_nobj_vchg < 0) {
        port_nobj_vchg = plat_debug() && plat_switch_int("gxthreadstats", plat_switch_int("gxstats", 0)) > 0;
    }
    return gx_opt_immfl != 0;
}

/* vchg: one entry per pose (direct-mapped by the pose pointer; a collision counts as changed). */
#define VCHG_N 1024u
static struct {
    const void* key;
    u32 frame_seen; /* the frame the arrays were last hashed in */
    u64 hash;
    u8 changed;
} s_vc[VCHG_N];

static u64 vchg_hash(const void* p, u32 bytes, u64 h) {
    const u32* w = (const u32*)p;
    for (u32 i = 0; i < bytes / 4u; i++) {
        h = (h ^ w[i]) * 0x100000001B3ull;
        h ^= h >> 29;
    }
    return h;
}

void nobj_note_vchg(const void* key, const void* a, u32 abytes, const void* b, u32 bbytes) {
    const u32 f = gx_perf_frame_no();
    u32 slot = (u32)((uintptr_t)key >> 4) % VCHG_N;
    if (s_vc[slot].key == key && s_vc[slot].frame_seen == f) {
        s_ns.vc_draws++;
        s_ns.vc_changed += s_vc[slot].changed; /* the pose's other draws of this frame */
        return;
    }
    const u64 h = vchg_hash(b, bbytes, vchg_hash(a, abytes, 0xCBF29CE484222325ull));
    const int same = s_vc[slot].key == key && f - s_vc[slot].frame_seen <= 1u && s_vc[slot].hash == h;
    s_vc[slot].key = key;
    s_vc[slot].frame_seen = f;
    s_vc[slot].hash = h;
    s_vc[slot].changed = !same;
    s_ns.vc_draws++;
    s_ns.vc_changed += !same;
}

void nobj_note_fallback(int reason) {
    if ((unsigned)reason < NOBJ_F_COUNT) {
        s_ns.fb[reason]++;
    }
}

void nobj_note_paper(unsigned mask) {
    s_ns.pw[mask & (NOBJ_P_MASKS - 1)]++;
}

/* gxsplit (S5): the words side of a mesh draw. Args: format, unique vertices, indices, ident, slots per vertex, span
 * words; then the tuples (u16, packed), the triangle list (u16, packed) and the span records of the arrays the tuples
 * index (copied on the game side: the shared skinning buffers may change before the words side reads them). */
/* the words side's widen buffer (gxsplit=1: s_exp stays the game thread's, for the verify) */
static PPCWGPipe* s_exp_w;
static PPCWGPipe* exp_w(void) {
    if (!gx_split_thr) {
        return s_exp;
    }
    if (s_exp_w == NULL) {
        s_exp_w = malloc(NOBJ_MAX_BAKE_VERTS * NOBJ_MAX_SLOTS * sizeof(PPCWGPipe));
        if (s_exp_w == NULL) {
            plat_fatal("nobj: no memory for the gxback widen buffer");
        }
    }
    return s_exp_w;
}

static u32 s_wcpu; /* words side: meshes the route sent to the CPU path (drawn there, gxsplit), counted */

/* The words side's answer for a mesh: drawn by the shader, or nothing to draw, or (the route says the CPU path, or the
 * GxVertex path) drawn here on the CPU path as the triangle list the GX path's fans make (gxsplit S6: the game side
 * does not wait for the answer, so the words side draws the fallback itself). */
/* sl NULL: the u16 tuples t16 (ns of them) go to the conversion as they are (c2cut conv bit); the CPU path widens them */
static u32 nanim_w(u8 fmt, const PPCWGPipe* sl, const u16* t16, u32 ns, u32 n, const u16* idx, u32 nidx, const void* ident) {
    u32 why;
    int k = gx_draw_indexed_fl(fmt, sl, t16, n, idx, nidx, ident, &why);
    if (k == GXI_CPU || k == GXI_OLD) {
        if (sl == NULL) {
            sl = widen(t16, ns, exp_w());
        }
        gx_imm_cpu_indexed_w(fmt, sl, n, idx, nidx);
        s_wcpu++;
        k = GXI_DONE;
    }
    return (u32)k;
}

static u32 w_nanim(const u32* a) {
    const u32 n = a[1], nidx = a[2], ns = n * a[4], spw = a[5];
    const u32 tw = (ns + 1u) / 2u, iw = (nidx + 1u) / 2u;
    const u16* t = (const u16*)(a + 6);
    const u16* idx = (const u16*)(a + 6 + tw);
    if (spw != 0) {
        gx_split_span_apply(a + 6 + tw + iw, spw);
    }
    const PPCWGPipe* sl = NULL;
    u32 vw;
    if (!((gx_c2cut & C2_CONV) || gx_c2par) || !gx_imm_plan_idx16(gx_imm_plan((u8)a[0], &vw))) {
        const int bpw = gx_bp_push(GBP_WIDEN);
        sl = widen(t, ns, exp_w());
        gx_bp_pop(bpw);
    }
    const u32 k = nanim_w((u8)a[0], sl, t, ns, n, idx, nidx, (const void*)a[3]);
    if (spw != 0) {
        gx_split_span_restore();
    }
    return k;
}

GxSplitFn gx_nobj_w_nanim_fn(void) { return w_nanim; }

/* gxsplit=1, a mesh too large for an event: the words side reads the mesh and the arrays in place while the game
 * thread waits (sync) */
static u32 w_nanim_ref(const u32* a) {
    const NobjMesh* m = (const NobjMesh*)a[0];
    return nanim_w((u8)a[1], widen(m->tuples, m->nverts * m->slots, exp_w()), m->tuples, m->nverts * m->slots, m->nverts,
                   m->idx, m->nidx, (const void*)a[2]);
}

/* gxsplit: the mesh as an event. The GxVertex-path answer (GXI_OLD) comes from the game side's own flags: the caller
 * draws through GX at once, as without gxsplit; every other answer is the words side's (GXI_DONE here: no wait). */
static int split_draw(const NobjMesh* m, uint8_t vtxfmt, const void* ident) {
    if (gx_draw_indexed_old_g()) {
        return GXI_OLD;
    }
    const u32 ns = m->nverts * m->slots, tw = (ns + 1u) / 2u, iw = (m->nidx + 1u) / 2u;
    const u32 spmax = gx_imm_spans_any() ? GX_SPLIT_SPAN_MAX_W : 0u;
    gx_batch_flush(); /* gx_draw_indexed_fl's first step */
    u32* a = gx_split_call_open(w_nanim, 6u + tw + iw + spmax, 0);
    if (a == NULL) {
        if (gx_split_thr) {
            const u32 r[3] = {(u32)m, vtxfmt, (u32)ident};
            gx_split_sync(w_nanim_ref, r, 3, 0);
            return GXI_DONE;
        }
        return -1;
    }
    a[0] = vtxfmt;
    a[1] = m->nverts;
    a[2] = m->nidx;
    a[3] = (u32)ident;
    a[4] = m->slots;
    a[tw + 5] = 0; /* the pad half of an odd tuple count */
    memcpy(a + 6, m->tuples, ns * 2u);
    if (iw != 0) {
        a[6 + tw + iw - 1] = 0;
    }
    memcpy(a + 6 + tw, m->idx, m->nidx * 2u);
    u32 spw = 0;
    if (spmax != 0) {
        spw = gx_imm_spans(vtxfmt, m->tuples, 2u, m->nverts, a + 6 + tw + iw, spmax);
        if (spw == ~0u) {
            gx_split_call_abort();
            if (gx_split_thr) {
                const u32 r[3] = {(u32)m, vtxfmt, (u32)ident};
                gx_split_sync(w_nanim_ref, r, 3, 1); /* (the state event is written already) */
                return GXI_DONE;
            }
            return -1;
        }
    }
    a[5] = spw;
    gx_split_call_close(6u + tw + iw + spw);
    return GXI_DONE;
}

int nobj_draw(const NobjMesh* m, uint8_t vtxfmt, const void* ident) {
    if (!gx_pipe_native_begin(ident)) {
        s_ns.fb[NOBJ_F_PIPE]++;
        return 0;
    }
    if (s_exp == NULL) {
        s_exp = malloc(NOBJ_MAX_BAKE_VERTS * NOBJ_MAX_SLOTS * sizeof(PPCWGPipe));
        if (s_exp == NULL) {
            s_ns.fb[NOBJ_F_BAKE]++;
            return 0;
        }
    }
    u32 why;
    int k = gx_split_game() ? split_draw(m, vtxfmt, ident) : -1;
    if (k < 0) {
        const uint64_t pc_t0 = PC_T();
        const PPCWGPipe* pc_sl = widen(m->tuples, m->nverts * m->slots, s_exp);
        PC_ADD(PC_WIDEN, pc_t0);
        PC_N(PCN_NVERTS, m->nverts);
        PC_N(PCN_NIDX, m->nidx);
        const uint64_t pc_t1 = PC_T();
        k = gx_draw_indexed_fl(vtxfmt, pc_sl, m->tuples, m->nverts, m->idx, m->nidx, ident, &why);
        PC_ADD(PC_IDXFL, pc_t1);
    }
    if (k == GXI_SHADER || k == GXI_DONE) { /* GXI_DONE: gxsplit, drawn by the words side (its CPU path counted there) */
        s_ns.draws++;
        s_ns.verts += m->nverts;
        s_ns.src_verts += m->src_verts;
        s_ns.idx += m->nidx;
        return 1;
    }
    if (k == GXI_NONE) {
        s_ns.none++;
        return 1;
    }
    s_ns.fb[k == GXI_OLD ? NOBJ_F_OLD : NOBJ_F_CPU]++;
    return 0;
}

/* verify buffers (heap, on first use, grown to the largest set seen): converted vertices of both sides, the
 * reference's slots and triangles */
static u8 *s_va, *s_vb;
static PPCWGPipe* s_vsl;
static u16* s_vix;
static u32 s_vcap; /* sent vertices s_vb, s_vsl and s_vix hold */

static int verify_room(u32 total, u32 stride) {
    if (s_exp == NULL) {
        s_exp = malloc(NOBJ_MAX_BAKE_VERTS * NOBJ_MAX_SLOTS * sizeof(PPCWGPipe));
    }
    if (s_va == NULL) {
        s_va = malloc(NOBJ_MAX_BAKE_VERTS * stride);
    }
    if (total > s_vcap) {
        u32 cap = s_vcap ? s_vcap : 1024u;
        while (cap < total) {
            cap <<= 1;
        }
        free(s_vb), free(s_vsl), free(s_vix);
        s_vb = malloc(cap * stride);
        s_vsl = malloc(cap * NOBJ_MAX_SLOTS * sizeof(PPCWGPipe));
        s_vix = malloc(cap * 6u * sizeof(u16)); /* at most 2 triangles per sent vertex (quads) */
        s_vcap = s_vb != NULL && s_vsl != NULL && s_vix != NULL ? cap : 0u;
    }
    return s_exp != NULL && s_va != NULL && s_vcap >= total;
}

uint32_t nobj_verify(const NobjMesh* m, uint8_t vtxfmt, const uint16_t* tuples, const uint16_t* counts,
                     uint32_t nprims) {
    int32_t off[6];
    const u32 stride = gx_vsh_imm_layout(off);
    u32 total = 0;
    for (u32 p = 0; p < nprims; p++) {
        total += counts[p];
    }
    if (total > NOBJ_MAX_SENT || !verify_room(total, stride)) {
        s_ns.v_skipped++;
        return 0;
    }
    s_ns.v_checks++;
    u32 bad = 0;
    u32 vwhy;
    void* plan = gx_imm_plan(vtxfmt, &vwhy);
    u8 slot_a[8], slot_b[8];
    gx_imm_convert_plan(plan, widen(m->tuples, m->nverts * m->slots, s_exp), m->nverts, s_va, slot_a);
    gx_imm_convert_plan(plan, widen(tuples, total * m->slots, s_vsl), total, s_vb, slot_b);
    u32 nref = nobj_ref_tris(m->prim, counts, nprims, s_vix);
    if (nref != m->nidx || memcmp(slot_a, slot_b, 8) != 0) {
        bad = 1;
    } else {
        for (u32 i = 0; i < nref; i++) {
            if (memcmp(s_va + (u32)m->idx[i] * stride, s_vb + (u32)s_vix[i] * stride, stride) != 0) {
                bad++;
            }
        }
    }
    if (bad != 0 && s_ns.v_bad++ < 8) {
        PLOG_W("nobj verify: frame %lu, mesh %p (%lu vertices, %lu indices; GX %lu vertices, %lu indices): %lu "
               "triangle vertices differ",
               (unsigned long)gx_perf_frame_no(), (const void*)m, (unsigned long)m->nverts, (unsigned long)m->nidx,
               (unsigned long)total, (unsigned long)nref, (unsigned long)bad);
    }
    return bad;
}

void gx_nobj_log(u32 frames) {
    u32 any = s_ns.draws | s_ns.none | s_ns.v_checks | s_ns.v_skipped | s_ns.vc_draws;
    for (int i = 0; i < NOBJ_F_COUNT; i++) {
        any |= s_ns.fb[i];
    }
    for (int i = 0; i < NOBJ_P_MASKS; i++) {
        any |= s_ns.pw[i];
    }
    if (any == 0 || frames == 0) {
        return;
    }
    const u32 f = frames;
    if (gx_split_mode != 0) {
        PLOG_I("nobj gxsplit: %lu meshes drawn on the CPU path by the words side (total)", (unsigned long)s_wcpu);
    }
    PLOG_I("nobj frame %lu: per frame %lu native draws (%lu vertices for %lu GX vertices, %lu indices), %lu empty; "
           "fallback draws paper %lu gxfunc %lu drawshape %lu offscreen %lu bake %lu pipe %lu old %lu cpu %lu "
           "verify %lu; verify checks %lu differ %lu skipped %lu (totals)",
           (unsigned long)gx_perf_frame_no(), (unsigned long)(s_ns.draws / f), (unsigned long)(s_ns.verts / f),
           (unsigned long)(s_ns.src_verts / f), (unsigned long)(s_ns.idx / f), (unsigned long)(s_ns.none / f),
           (unsigned long)(s_ns.fb[NOBJ_F_PAPER] / f), (unsigned long)(s_ns.fb[NOBJ_F_GXFUNC] / f),
           (unsigned long)(s_ns.fb[NOBJ_F_DRAWSHAPE] / f), (unsigned long)(s_ns.fb[NOBJ_F_OFFSCREEN] / f),
           (unsigned long)(s_ns.fb[NOBJ_F_BAKE] / f), (unsigned long)(s_ns.fb[NOBJ_F_PIPE] / f),
           (unsigned long)(s_ns.fb[NOBJ_F_OLD] / f), (unsigned long)(s_ns.fb[NOBJ_F_CPU] / f),
           (unsigned long)(s_ns.fb[NOBJ_F_VERIFY] / f), (unsigned long)s_ns.v_checks, (unsigned long)s_ns.v_bad,
           (unsigned long)s_ns.v_skipped);
    if (s_ns.vc_draws != 0) { /* its own line: the nobj line is at the log line's length limit */
        PLOG_I("nobj vchg frame %lu: per frame %lu of %lu draws had pose arrays changed since the pose's last draw (%lu%%)",
               (unsigned long)gx_perf_frame_no(), (unsigned long)(s_ns.vc_changed / f),
               (unsigned long)(s_ns.vc_draws / f), (unsigned long)((u64)s_ns.vc_changed * 100u / s_ns.vc_draws));
    }
    /* paperwhy: paper fallbacks per frame by the tests that failed (t type flag, p pera, o overlay, d data not base),
     * non-zero masks only; the three totals count a test whatever else failed */
    {
        char b[160];
        int n = 0;
        u32 tt = 0, tp = 0, to = 0, td = 0;
        for (u32 k = 1; k < NOBJ_P_MASKS; k++) {
            tt += (k & NOBJ_P_TYPE) ? s_ns.pw[k] : 0;
            tp += (k & NOBJ_P_PERA) ? s_ns.pw[k] : 0;
            to += (k & NOBJ_P_OVERLAY) ? s_ns.pw[k] : 0;
            td += (k & NOBJ_P_DATA) ? s_ns.pw[k] : 0;
            if (s_ns.pw[k] != 0 && n < 120) {
                n += snprintf(b + n, sizeof(b) - (u32)n, " %s%s%s%s=%lu", (k & NOBJ_P_TYPE) ? "t" : "",
                              (k & NOBJ_P_PERA) ? "p" : "", (k & NOBJ_P_OVERLAY) ? "o" : "",
                              (k & NOBJ_P_DATA) ? "d" : "", (unsigned long)(s_ns.pw[k] / f));
            }
        }
        PLOG_I("nobj paperwhy per frame: type %lu pera %lu overlay %lu data %lu; by mask:%s", (unsigned long)(tt / f),
               (unsigned long)(tp / f), (unsigned long)(to / f), (unsigned long)(td / f), n ? b : " none");
    }
    u32 vc = s_ns.v_checks, vb = s_ns.v_bad, vs = s_ns.v_skipped;
    memset(&s_ns, 0, sizeof(s_ns));
    s_ns.v_checks = vc, s_ns.v_bad = vb, s_ns.v_skipped = vs;
}
