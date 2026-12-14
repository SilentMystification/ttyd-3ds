/* Sprite runs (switch nspr, docs/archive/PORT_3DS_NATIVE_RENDER.md step 5): the switch, the counters, the verify and the
 * log. The run is in gx_pipe.c (GXEnd, nspr_add, nspr_flush); the rule is gx_nspr_run.h. Game thread only. */
#include <stdlib.h>
#include <string.h>

#include "gx_internal.h"
#include "gx_nspr_run.h"
#include "plat/plat.h"

#define NSPR_CALLERS 8

static struct {
    u32 runs, quads, joined, longest; /* runs drawn, their sprites, sprites in runs of 2 or more, the longest run */
    u32 end[NSPR_E_N];                /* why runs ended */
    u32 alone[NSPR_X_N];              /* sprites that could not join a run */
    u32 v_checks, v_bad, v_state;     /* nspr=2 (totals) */
    struct {
        const void* ra;
        u32 quads, runs;
    } who[NSPR_CALLERS + 1]; /* by caller; the last row: the others */
} s_ns;

/* nspr=2: the state a run started with (no GX call may change it before the run is drawn) */
static struct {
    u32 version, xf, vtx, dirty;
    u64 vdesc;
} s_snap;

void gx_nspr_init(void) {
    int m = plat_switch_int("nspr", plat_path_sp());
    if (m < 0 || m > 2) {
        m = 0;
    }
    gx_nspr_mode = m;
    if (m != 0) {
        PLOG_I("nspr=%d: consecutive GX_QUADS sprites drawn as one primitive%s", m,
               m == 2 ? " (verify: each run compared with its sprites' own draws, which draw the picture)" : "");
    }
}

void gx_nspr_note_alone(int why) { s_ns.alone[why]++; }

void gx_nspr_note_run(int why, u32 q, const void* ra) {
    s_ns.runs++;
    s_ns.quads += q;
    s_ns.end[why]++;
    if (q > 1) {
        s_ns.joined += q;
    }
    if (q > s_ns.longest) {
        s_ns.longest = q;
    }
    u32 i = 0;
    while (i < NSPR_CALLERS && s_ns.who[i].ra != ra && s_ns.who[i].ra != NULL) {
        i++;
    }
    s_ns.who[i].ra = i < NSPR_CALLERS ? ra : NULL;
    s_ns.who[i].quads += q;
    s_ns.who[i].runs++;
}

void gx_nspr_run_start(void) {
    if (gx_nspr_mode == 2) {
        s_snap.version = gx.version;
        s_snap.xf = gx_xf_version;
        s_snap.vtx = gx_vtx_version;
        s_snap.dirty = gx_dirty;
        s_snap.vdesc = gx_vdesc_ver;
    }
}

/* verify buffers (heap, on first use): the run converted at once, its sprites one by one, the two triangle lists */
static u8 *s_va, *s_vb;
static u16 *s_ia, *s_ib;

/* A run of q sprites (w pipe writes each, 4 whole vertices) at sl: the state is the one it started with; the run
 * converted as one primitive and each sprite converted alone give the same vertex bytes and attribute slots, and the
 * run's triangle list and the sprites' lists, decoded corner by corner, are equal. */
void gx_nspr_verify(void* plan, const PPCWGPipe* sl, u32 q, u32 w) {
    int32_t off[6];
    const u32 stride = gx_vsh_imm_layout(off);
    if (s_va == NULL) {
        s_va = malloc(4u * NSPR_MAX_QUADS * 64u);
        s_vb = malloc(4u * NSPR_MAX_QUADS * 64u);
        s_ia = malloc(6u * NSPR_MAX_QUADS * sizeof(u16));
        s_ib = malloc(6u * NSPR_MAX_QUADS * sizeof(u16));
    }
    if (s_va == NULL || s_vb == NULL || s_ia == NULL || s_ib == NULL || stride > 64u) {
        return;
    }
    s_ns.v_checks++;
    u32 bad = 0;
    if (gx.version != s_snap.version || gx_xf_version != s_snap.xf || gx_vtx_version != s_snap.vtx ||
        gx_dirty != s_snap.dirty || gx_vdesc_ver != s_snap.vdesc) {
        s_ns.v_state++;
        bad++;
    }
    u8 slot_a[8], slot_b[8];
    gx_imm_convert_plan(plan, sl, 4u * q, s_va, slot_a);
    for (u32 i = 0; i < q; i++) {
        gx_imm_convert_plan(plan, sl + i * w, 4u, s_vb + i * 4u * stride, slot_b);
        if (memcmp(slot_a, slot_b, 8) != 0) {
            bad++;
        }
    }
    u32 na = gx_vsh_imm_emit(GX_QUADS, 0, 4u * q, s_ia);
    u32 nb = 0;
    for (u32 i = 0; i < q; i++) {
        nb += gx_vsh_imm_emit(GX_QUADS, 4u * i, 4u, s_ib + nb);
    }
    if (na != nb || na != 6u * q) {
        bad++;
    } else {
        for (u32 k = 0; k < na; k++) {
            if (memcmp(s_va + (u32)s_ia[k] * stride, s_vb + (u32)s_ib[k] * stride, stride) != 0) {
                bad++;
            }
        }
    }
    if (bad != 0 && s_ns.v_bad++ < 8) {
        PLOG_W("nspr verify: frame %lu, run of %lu sprites from %p (%lu writes each): %lu differences (state %s)",
               (unsigned long)gx_perf_frame_no(), (unsigned long)q, gx_begin_caller, (unsigned long)w,
               (unsigned long)bad, s_ns.v_state != 0 ? "changed" : "same");
    }
}

void gx_nspr_log(u32 frames) {
    if (gx_nspr_mode == 0 || frames == 0 || (s_ns.runs | s_ns.alone[0] | s_ns.alone[1] | s_ns.alone[2] |
                                             s_ns.alone[3]) == 0) {
        return;
    }
    const u32 f = frames;
    PLOG_I("nspr frame %lu: per frame %lu sprites in %lu draws (%lu in runs of 2+, longest %lu); runs ended by state "
           "%lu prim %lu fmt %lu caller %lu slots %lu full %lu raw %lu; alone dlrec %lu index %lu big %lu "
           "slots %lu; verify checks %lu differ %lu state %lu (totals)",
           (unsigned long)gx_perf_frame_no(), (unsigned long)(s_ns.quads / f), (unsigned long)(s_ns.runs / f),
           (unsigned long)(s_ns.joined / f), (unsigned long)s_ns.longest, (unsigned long)(s_ns.end[NSPR_E_STATE] / f),
           (unsigned long)(s_ns.end[NSPR_E_PRIM] / f), (unsigned long)(s_ns.end[NSPR_E_FMT] / f),
           (unsigned long)(s_ns.end[NSPR_E_CALLER] / f), (unsigned long)(s_ns.end[NSPR_E_SLOTS] / f),
           (unsigned long)(s_ns.end[NSPR_E_FULL] / f), (unsigned long)(s_ns.end[NSPR_E_RAW] / f),
           (unsigned long)(s_ns.alone[NSPR_X_DLREC] / f),
           (unsigned long)(s_ns.alone[NSPR_X_INDEX] / f), (unsigned long)(s_ns.alone[NSPR_X_BIG] / f),
           (unsigned long)(s_ns.alone[NSPR_X_SLOTS] / f), (unsigned long)s_ns.v_checks, (unsigned long)s_ns.v_bad,
           (unsigned long)s_ns.v_state);
    /* One line for all callers: address sprites/draws over the window. */
    char cl[200];
    int cn = snprintf(cl, sizeof(cl), "nspr callers (sprites/draws in %lu frames):", (unsigned long)f);
    int any = 0;
    for (u32 i = 0; i <= NSPR_CALLERS; i++) {
        if (s_ns.who[i].runs != 0 && cn > 0 && cn < (int)sizeof(cl)) {
            cn += snprintf(cl + cn, sizeof(cl) - (size_t)cn, " %p %lu/%lu", s_ns.who[i].ra,
                           (unsigned long)s_ns.who[i].quads, (unsigned long)s_ns.who[i].runs);
            any = 1;
        }
    }
    if (any) {
        PLOG_I("%s", cl);
    }
    u32 vc = s_ns.v_checks, vb = s_ns.v_bad, vs = s_ns.v_state;
    memset(&s_ns, 0, sizeof(s_ns));
    s_ns.v_checks = vc, s_ns.v_bad = vb, s_ns.v_state = vs;
}
