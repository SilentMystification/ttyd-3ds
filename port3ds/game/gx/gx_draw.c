/* GX draw emitter: GX vertices -> transformed, lit, textured PICA triangles.
 *
 * The GX transform and lighting unit runs here on the CPU, following the
 * hardware's definitions (as Dolphin implements them): position and normal
 * from the matrix memory (current matrix or per-vertex index), projection,
 * the two color channels with GX lighting, texture coordinate generation
 * with 2x4/3x4 matrices and post-transform matrices. Quads, strips, fans,
 * lines and points become triangle lists. Culling is done here in window
 * coordinates (GX's front face is clockwise on screen), and the bounding box
 * (GXReadBoundingBox) is kept from the drawn vertices.
 *
 * The PICA state (combiners, textures, blending, depth, fog, scissor) is
 * rebuilt when the GX state changed since the last draw.
 */
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "gx_bigmem.h"
#include "gx_internal.h"
#include "gx_ret_cls.h"
#include "plat/owner.h"
#include "plat/plat.h"
#include "port3ds/mapcost.h"
#include "port3ds/posecost.h"

int gx_split_dbg;
GxSplitCnt gx_sc;

/* Core-split S1 counters (gxsplitcnt=1): the bytes a draw-boundary event would carry for the dirty classes d (GXD_*
 * bits, the GX state in force; used stages and maps only), and the log line. */
void gx_split_note_dirty(u32 d) {
    for (u32 k = 0; k < 7; k++) {
        if (!(d >> k & 1)) {
            continue;
        }
        u32 b = 0;
        switch (k) {
        case 0: /* TEV: stages in use, registers, konst colours, swap tables, indirect */
            b = GXW.num_tev * (u32)sizeof(GXW.tev[0]) + (u32)(sizeof(GXW.tev_reg) + sizeof(GXW.tev_kcolor) + sizeof(GXW.swap_table)) +
                GXW.num_ind * (u32)sizeof(GXW.ind[0]) + 4u;
            break;
        case 1: /* TEX: the valid maps */
            for (int m = 0; m < GX_MAX_TEXMAP; m++) {
                b += GXW.tex_map_valid[m] ? (u32)sizeof(GxTexObj) : 0u;
            }
            break;
        case 2: b = (u32)(offsetof(GxState, point_size) + 1 - offsetof(GxState, alpha_comp0)); break;
        case 3: b = (u32)(sizeof(GXW.scissor) + sizeof(GXW.scissor_off) + sizeof(GXW.vp)); break;
        case 4: { /* CHAN: channels, colours, the lights any channel names, texgens */
            u32 lm = 0;
            for (int c = 0; c < 4; c++) {
                lm |= GXW.chan[c].light_mask;
            }
            b = (u32)(sizeof(GXW.chan) + sizeof(GXW.amb) + sizeof(GXW.mat)) + (u32)__builtin_popcount(lm & 0xFFu) * (u32)sizeof(GxLightObj) +
                GXW.num_texgens * (u32)sizeof(GXW.texgen[0]) + 2u;
            break;
        }
        case 5: b = (u32)(sizeof(GXW.pos_mtx[0]) + sizeof(GXW.nrm_mtx[0]) + sizeof(GXW.proj)) + 4u; break;
        default: b = GXW.num_texgens * (u32)sizeof(GXW.tex_mtx[0]); break; /* TEXROW */
        }
        gx_sc.d_n[k]++;
        gx_sc.d_bytes[k] += b;
    }
}

void gx_split_init(void) {
    if (port_abl_on < 0) {
        port_abl_probe();
    }
    int sc = plat_debug() && plat_switch_int("gxsplitcnt", 0) != 0;
    gx_split_dbg = (port_abl_gxw ? 1 : 0) | (sc ? 2 : 0);
    if (gx_split_dbg & 1) {
        PLOG_I("ablate=gxwords: the GX words side is left out (measurement run: the picture is empty)");
    }
    if (sc) {
        PLOG_I("gxsplitcnt=1: draw-boundary counters (docs/archive/PORT_3DS_CORESPLIT.md, S1)");
    }
}

void gx_splitcnt_log(u32 frames) {
    if (!(gx_split_dbg & 2) || frames == 0) {
        return;
    }
    static const char* const nm[7] = {"tev", "tex", "pix", "sci", "chan", "clip", "texrow"};
    const u32 f = frames;
    u32 dn = 0, db = 0;
    for (int k = 0; k < 7; k++) {
        dn += gx_sc.d_n[k];
        db += gx_sc.d_bytes[k];
    }
    u32 bnd = gx_sc.b_list + gx_sc.b_batch + gx_sc.b_imm + gx_sc.b_idx + gx_sc.b_verts;
    u32 hdr = (bnd + gx_sc.cls_calls) * 8u; /* an event header and a draw descriptor per boundary, est. */
    u32 ring = db + hdr + gx_sc.imm_bytes + gx_sc.idx_bytes;
    PLOG_I("gxsplitcnt frame %lu per frame: ensure_state %lu (%lu with a dirty class), class installs %lu | boundaries %lu "
           "(list %lu, batch %lu, imm %lu, nanim %lu, vertices %lu) | list calls %lu",
           (unsigned long)gx_perf_frame_no(), (unsigned long)(gx_sc.ens / f), (unsigned long)(gx_sc.ens_dirty / f),
           (unsigned long)(gx_sc.cls_calls / f), (unsigned long)(bnd / f), (unsigned long)(gx_sc.b_list / f),
           (unsigned long)(gx_sc.b_batch / f), (unsigned long)(gx_sc.b_imm / f), (unsigned long)(gx_sc.b_idx / f),
           (unsigned long)(gx_sc.b_verts / f), (unsigned long)(gx_sc.list_calls / f));
    PLOG_I("gxsplitcnt   imm %lu prims %lu verts %lu pipe bytes | nanim %lu draws %lu unique verts %lu pipe bytes %lu "
           "indices | dirty class events %lu, est. %lu bytes | est. ring %lu bytes",
           (unsigned long)(gx_sc.imm_prims / f), (unsigned long)(gx_sc.imm_verts / f), (unsigned long)(gx_sc.imm_bytes / f),
           (unsigned long)(gx_sc.idx_draws / f), (unsigned long)(gx_sc.idx_verts / f), (unsigned long)(gx_sc.idx_bytes / f),
           (unsigned long)(gx_sc.idx_idx / f), (unsigned long)(dn / f), (unsigned long)(db / f), (unsigned long)(ring / f));
    for (int k = 0; k < 7; k++) {
        PLOG_I("gxsplitcnt   class %s: %lu events, %lu bytes per frame", nm[k], (unsigned long)(gx_sc.d_n[k] / f),
               (unsigned long)(gx_sc.d_bytes[k] / f));
    }
    memset(&gx_sc, 0, sizeof(gx_sc));
}

int gx_unit_of_map[GX_MAX_TEXMAP];
int gx_unit_of_stage[GX_MAX_TEV]; /* the texture unit each TEV stage samples, -1 none */
static int s_unit_coord[3];  /* GX texcoord each PICA unit samples with */
static int s_unit_map[3];
static int s_units;
/* Fog by a ramp texture (switch gxfogramp, default 1): the PICA fog LUT is indexed by window depth, which cannot
 * give fog that starts at an eye depth of a few hundred under a far plane thousands of times the near plane. The
 * ramp instead is fed the eye depth, scaled and offset (u = a * z_eye + b: the vertex shader's texture unit with a
 * row of the position matrix, or the CPU path), interpolated across the triangle perspective-correct, and looked
 * up per pixel in a 256-texel table of the fog function with clamped addressing; one more TEV stage lerps toward
 * the fog colour by it. s_fog_unit is the texture unit that takes the ramp (-1: PICA fog, or no fog). */
static int s_fog_unit = -1;
static u32 s_fog_tex;
static f32 s_fog_a, s_fog_b;
int gx_opt_fogramp = 1;
static int s_color_chan;     /* 0: COLOR0A0, 1: COLOR1A1 feeds the raster color */
static u32 s_built_version = 0xFFFFFFFFu;
static PlatGpuState s_state;

void gx_draw_state_lost(void) {
    GXWD |= GXD_TEX; /* the texture units are looked up again */
}

/* switch gxunlit, set by build_state: the draw needs both colour channels
 * (a texgen reads a colour), and per channel pair whether lighting is off for
 * colour and alpha, and which of them take the vertex colour as material */
static int s_need_both, s_need_nrm;
static u8 s_unlit[2], s_mat_vtx_rgb[2], s_mat_vtx_a[2];
u32 gx_stat_draws, gx_stat_vertices, gx_stat_copies;
u32 gx_stat_draws_done; /* draws of the frames already ended: gx_stat_draws_done + gx_stat_draws is monotonic */
unsigned gx_stat_cpu_draws;
int gx_bbox_active;
int gx_opt_statever = 0, gx_opt_fogcache = 1, gx_opt_unlit = 1;
#define GX_COLD __attribute__((noinline, cold))
static int s_vsh_emu; /* gxvshlit2/gxvshpost/gxvshpal = 2: vsh_emu_check (shader path) */

static void out_alloc(void); /* s_out, below */
static void one_init(void);  /* switch gxone, below */
static void one_log(u32 frames);
static void gx_bbx_init(void); /* switch gxbbox, below */

void gx_opts_init(void) {
    out_alloc();
    gx_pipe_alloc();
    gx_opt_statever = plat_switch_int("gxstatever", 0) != 0; /* off by default: fewer rebuilds, but no time saved (PORT_3DS_GX_PERF.md) */
    gx_opt_fogcache = plat_switch_int("gxfogcache", 1) != 0;
    gx_opt_fogramp = plat_switch_int("gxfogramp", 1) != 0;
    gx_opt_unlit = plat_switch_int("gxunlit", 1) != 0;
    gx_vsh_imm_on = plat_switch_int("gxvshimm", 1) != 0;
    gx_opt_vshbbox = plat_switch_int("gxvshbbox", 1);
    gx_bbx_init();
    gx_opt_vshlit = plat_switch_int("gxvshlit", 1) != 0;
    gx_opt_vshtg = plat_switch_int("gxvshtg", 1) != 0;
    gx_opt_vshlit2 = plat_switch_int("gxvshlit2", 0);
    gx_opt_vshpost = plat_switch_int("gxvshpost", 0);
    gx_opt_vshpal = plat_switch_int("gxvshpal", 0);
    gx_opt_vshlit2 = gx_opt_vshlit2 < 0 || gx_opt_vshlit2 > 2 ? 0 : gx_opt_vshlit2;
    gx_opt_vshpost = gx_opt_vshpost < 0 || gx_opt_vshpost > 2 ? 0 : gx_opt_vshpost;
    gx_opt_vshpal = gx_opt_vshpal < 0 || gx_opt_vshpal > 2 ? 0 : gx_opt_vshpal;
    s_vsh_emu = gx_opt_vshlit2 == 2 || gx_opt_vshpost == 2 || gx_opt_vshpal == 2;
    one_init(); /* switch gxone (GX native step 2): on when the back end took it */
    gx_opt_dirty = gx_opt_one == 2 ? 2 : 1; /* gxone=2 adds the dirty build's checks (verify_dirty) */
    gx_opt_immfl = gx_opt_one == 1 ? plat_gpu_immfl_active() : 0; /* gximmfl: the back end took it (gxchunk on) */
    gx_opt_fifo = plat_switch_int("gxfifo", plat_path_sp());
    if (gx_opt_fifo < 0 || gx_opt_fifo > 2) {
        gx_opt_fifo = 0;
    }
    gx_set_mode_update(); /* the setters' word (gx_set_mode.fifo) reads gxfifo and gxstatededup */
    PLOG_I("gx: statever %d fogcache %d unlit %d dirty %d one %d immfl %d fifo %d", gx_opt_statever, gx_opt_fogcache,
           gx_opt_unlit, gx_opt_dirty, gx_opt_one, gx_opt_immfl, gx_opt_fifo);
    gx_vsh_init();
    gx_own_init(); /* switch gxown (gx_own.c) */
    gx_nspr_init(); /* switch nspr (gx_nspr.c) */
    gx_split_ring_init(); /* switch gxsplit (gx_split.c) */
}

/* ---- State ---- */

static u8 pica_func(u8 gxc) {
    static const u8 map[8] = {0 /*NEVER*/, 4 /*LESS*/, 2 /*EQUAL*/, 5 /*LEQUAL*/, 6 /*GREATER*/, 3 /*NOTEQUAL*/,
                              7 /*GEQUAL*/, 1 /*ALWAYS*/};
    return map[gxc & 7];
}

static u8 blend_factor(u8 f, int is_src) {
    switch (f) {
    case GX_BL_ZERO: return 0;
    case GX_BL_ONE: return 1;
    case GX_BL_SRCCLR: return is_src ? 4 /*DST_COLOR*/ : 2 /*SRC_COLOR*/;
    case GX_BL_INVSRCCLR: return is_src ? 5 : 3;
    case GX_BL_SRCALPHA: return 6;
    case GX_BL_INVSRCALPHA: return 7;
    case GX_BL_DSTALPHA: return 8;
    case GX_BL_INVDSTALPHA: return 9;
    default: return 1;
    }
}

static u8 logic_op(u8 lo) {
    /* GX_LO_* -> GPU_LOGICOP */
    static const u8 map[16] = {0 /*CLEAR*/, 1 /*AND*/, 2 /*REVAND=AND_REVERSE*/, 3 /*COPY*/, 13 /*INVAND*/,
                               6 /*NOOP*/,  11 /*XOR*/, 9 /*OR*/, 10 /*NOR*/, 12 /*EQUIV*/, 7 /*INV*/,
                               14 /*REVOR*/, 5 /*INVCOPY*/, 15 /*INVOR*/, 8 /*NAND*/, 4 /*SET*/};
    return map[lo & 15];
}

static void fog_lut(f32* lut);
static int fog_valid(void);

/* Fog fallback counters (Debug mode, with gxthreadstats=N; no switch): per draw with a valid GX fog, which fog the
 * state in force used. The ramp (a texture stage, exact), or the PICA fog (fallback) because the draw already has
 * 3 texture units, or because gx_tev_add_fog found no free TEV stage, or because gxfogramp=0. */
static struct {
    u32 ramp, units3, tev_full, off, none;
} s_fc;
static int s_fc_on = -1;
u32 gx_stat_fog_sets;

static inline void fog_count(u32 n) {
    if (s_fc_on <= 0) {
        if (s_fc_on < 0) {
            s_fc_on = plat_debug() && plat_switch_int("fogcount", 0) > 0;
        }
        if (!s_fc_on) {
            return;
        }
    }
    if (!fog_valid()) {
        s_fc.none += n;
    } else if (s_fog_unit >= 0) {
        s_fc.ramp += n;
    } else if (!gx_opt_fogramp) {
        s_fc.off += n;
    } else if (s_units >= 3) {
        s_fc.units3 += n;
    } else {
        s_fc.tev_full += n;
    }
}

void gx_fog_stats_log(u32 frames) {
    u32 fog = s_fc.ramp + s_fc.units3 + s_fc.tev_full + s_fc.off;
    if (frames == 0 || s_fc_on <= 0) {
        memset(&s_fc, 0, sizeof(s_fc));
        return;
    }
    PLOG_I("gxthread   fog: per frame %lu.%02lu draws with fog: ramp %lu.%02lu, PICA fallback: 3 units %lu.%02lu, no free TEV stage "
           "%lu.%02lu, gxfogramp=0 %lu.%02lu | %lu.%02lu draws without fog | GXSetFog calls with a fog type %lu",
           (unsigned long)(fog / frames), (unsigned long)(fog * 100 / frames % 100),
           (unsigned long)(s_fc.ramp / frames), (unsigned long)(s_fc.ramp * 100 / frames % 100),
           (unsigned long)(s_fc.units3 / frames), (unsigned long)(s_fc.units3 * 100 / frames % 100),
           (unsigned long)(s_fc.tev_full / frames), (unsigned long)(s_fc.tev_full * 100 / frames % 100),
           (unsigned long)(s_fc.off / frames), (unsigned long)(s_fc.off * 100 / frames % 100),
           (unsigned long)(s_fc.none / frames), (unsigned long)(s_fc.none * 100 / frames % 100), (unsigned long)gx_stat_fog_sets);
    gx_stat_fog_sets = 0;
    memset(&s_fc, 0, sizeof(s_fc));
}

/* switch gxfogcache: the LUT of the last fog parameters, and its id
 * (PlatGpuState.fog_lut_id: a new id only when the LUT's contents change) */
static struct {
    u8 valid, type;
    f32 s, e, n, f;
    u32 id;
    f32 lut[129];
} s_fog;

static void build_fog(PlatGpuState* st) {
    u8 type = GXW.fog_type;
    if (!fog_valid() || s_fog_unit >= 0) { /* none, or done by the ramp stage */
        st->fog_enable = 0;
        return;
    }
    st->fog_enable = 1;
    st->fog_color = (u32)GXW.fog_color.r | (u32)GXW.fog_color.g << 8 | (u32)GXW.fog_color.b << 16;
    if (!gx_opt_fogcache) {
        fog_lut(st->fog_lut); /* fog_lut_id stays 0: the back end hashes the LUT */
        return;
    }
    if (!s_fog.valid || s_fog.type != type || s_fog.s != GXW.fog_start || s_fog.e != GXW.fog_end ||
        s_fog.n != GXW.fog_near || s_fog.f != GXW.fog_far) {
        f32 lut[129];
        fog_lut(lut);
        if (!s_fog.valid || memcmp(lut, s_fog.lut, sizeof(lut)) != 0) {
            memcpy(s_fog.lut, lut, sizeof(lut));
            if (++s_fog.id == 0) {
                s_fog.id = 1;
            }
        }
        s_fog.valid = 1;
        s_fog.type = type;
        s_fog.s = GXW.fog_start;
        s_fog.e = GXW.fog_end;
        s_fog.n = GXW.fog_near;
        s_fog.f = GXW.fog_far;
    }
    /* a nonzero id names the LUT's contents, and the kept state's id and LUT are written only here, as a pair (a
     * disabled fog leaves them as they were): the same id means the LUT is in place already */
    if (st->fog_lut_id != s_fog.id) {
        memcpy(st->fog_lut, s_fog.lut, sizeof(s_fog.lut));
        st->fog_lut_id = s_fog.id;
    }
}

/* The PICA fog LUT for the current GX fog parameters (type not NONE). */
static void fog_lut(f32* lut) {
    u8 type = GXW.fog_type;
    int ortho = type >= GX_FOG_ORTHO_LIN;
    u8 fn = type & 7;
    f32 n = GXW.fog_near, f = GXW.fog_far, s = GXW.fog_start, e = GXW.fog_end;
    for (int i = 0; i <= 128; i++) {
        f32 z = (f32)i / 128.0f; /* window depth, 0 near .. 1 far */
        f32 ze;
        if (ortho) {
            ze = n + z * (f - n);
        } else {
            f32 denom = f - z * (f - n);
            ze = denom > 0 ? (f * n) / denom : f;
        }
        f32 x = (ze - s) / (e - s);
        if (x < 0) {
            x = 0;
        } else if (x > 1) {
            x = 1;
        }
        f32 fog;
        switch (fn) {
        case 4: fog = 1.0f - powf(2.0f, -8.0f * x); break;           /* EXP */
        case 5: fog = 1.0f - powf(2.0f, -8.0f * x * x); break;       /* EXP2 */
        case 6: fog = powf(2.0f, -8.0f * (1.0f - x)); break;         /* REVEXP */
        case 7: fog = powf(2.0f, -8.0f * (1.0f - x) * (1.0f - x)); break; /* REVEXP2 */
        default: fog = x; break;                                     /* LIN */
        }
        lut[i] = 1.0f - fog; /* PICA: 1 keeps the fragment */
    }
    /* The PICA looks the table up by window depth, which is nearly 1 - 1/z_eye: with a far plane thousands of
     * times the near plane the whole fog range (z_eye of a few hundred to a few thousand) falls inside the last
     * table segment, which the hardware interpolates linearly in depth. Entry 127 stays exact; entry 128 is the
     * least-squares end of that segment over the eye depths from its start to four times the fog end. */
    {
        f32 z0 = 127.0f / 128.0f, den0 = f - z0 * (f - n);
        f32 ze0 = ortho ? n + z0 * (f - n) : (den0 > 0 ? (f * n) / den0 : f);
        f32 ze1 = ortho ? f : f;
        f32 lim = (e > s ? e : s) * 4.0f;
        if (lim < ze1) {
            ze1 = lim;
        }
        if (ze1 > ze0 * 1.5f) {
            f32 a = lut[127], num = 0, dd = 0;
            for (int k = 0; k < 32; k++) {
                f32 ze = ze0 * powf(ze1 / ze0, (f32)k / 31.0f);
                f32 z = ortho ? (ze - n) / (f - n) : f * (ze - n) / (ze * (f - n));
                f32 t = (z - z0) / (1.0f - z0);
                f32 x = (ze - s) / (e - s);
                x = x < 0 ? 0 : x > 1 ? 1 : x;
                f32 fg;
                switch (fn) {
                case 4: fg = 1.0f - powf(2.0f, -8.0f * x); break;
                case 5: fg = 1.0f - powf(2.0f, -8.0f * x * x); break;
                case 6: fg = powf(2.0f, -8.0f * (1.0f - x)); break;
                case 7: fg = powf(2.0f, -8.0f * (1.0f - x) * (1.0f - x)); break;
                default: fg = x; break;
                }
                num += t * ((1.0f - fg) - a);
                dd += t * t;
            }
            if (dd > 0) {
                f32 b = a + num / dd;
                lut[128] = b < 0 ? 0 : b > 1 ? 1 : b;
            }
        }
    }
}

static int fog_valid(void) {
    return GXW.fog_type != GX_FOG_NONE && GXW.fog_end != GXW.fog_start && GXW.fog_far != GXW.fog_near;
}

/* The fog amount (0 none .. 1 all fog) of the GX fog function `fn` (fog type & 7) at x = (z_eye - start) / (end - start). */
static f32 fog_amount(u8 fn, f32 x) {
    x = x < 0 ? 0 : x > 1 ? 1 : x;
    switch (fn) {
    case 4: return 1.0f - powf(2.0f, -8.0f * x);
    case 5: return 1.0f - powf(2.0f, -8.0f * x * x);
    case 6: return powf(2.0f, -8.0f * (1.0f - x));
    case 7: return powf(2.0f, -8.0f * (1.0f - x) * (1.0f - x));
    default: return x;
    }
}

static u32 ramp_morton(u32 x, u32 y) {
    u32 r = 0;
    for (u32 i = 0; i < 3; i++) {
        r |= ((x >> i) & 1u) << (2 * i);
        r |= ((y >> i) & 1u) << (2 * i + 1);
    }
    return r;
}

/* The ramp texture of a fog function: L8, 256 x 8 (every row the same), texel i = fog_amount(i / 255). Made once. */
static u32 fog_ramp_tex(u8 fn) {
    static u32 handle[8];
    fn &= 7;
    if (handle[fn] == 0) {
        u8 tiled[256 * 8];
        for (u32 y = 0; y < 8; y++) {
            for (u32 x = 0; x < 256; x++) {
                tiled[(x >> 3) * 64 + ramp_morton(x & 7, y)] = (u8)(fog_amount(fn, (f32)x / 255.0f) * 255.0f + 0.5f);
            }
        }
        handle[fn] = plat_gpu_tex_create(256, 8, PLAT_TEXFMT_L8, tiled, sizeof(tiled));
    }
    return handle[fn];
}

/* The unit and ramp coordinate of the fog in force: with the unit's texture coordinate u = a * z_eye + b
 * (u = 0.5 / 256 at the fog start, 255.5 / 256 at its end: the centres of the first and last texel). */
static void fog_ramp_setup(void) {
    s_fog_unit = -1;
    if (!gx_opt_fogramp || s_units >= 3 || !fog_valid()) {
        return;
    }
    s_fog_tex = fog_ramp_tex(GXW.fog_type & 7);
    if (s_fog_tex == 0) {
        return;
    }
    f32 inv = 1.0f / (GXW.fog_end - GXW.fog_start);
    s_fog_a = inv * (255.0f / 256.0f);
    s_fog_b = -GXW.fog_start * inv * (255.0f / 256.0f) + 0.5f / 256.0f;
    s_fog_unit = s_units;
}

/* Texture units: the (texcoord, map) pairs the active TEV stages sample. */
static void assign_units(void) {
    for (int m = 0; m < GX_MAX_TEXMAP; m++) {
        gx_unit_of_map[m] = -1;
    }
    s_units = 0;
    int num = GXW.num_tev ? GXW.num_tev : 1;
    int chan_votes[2] = {0, 0};
    for (int s = 0; s < num && s < GX_MAX_TEV; s++) {
        u8 map = GXW.tev[s].map;
        if (GXW.tev[s].color == GX_COLOR0A0 || GXW.tev[s].color == GX_COLOR0 || GXW.tev[s].color == GX_ALPHA0) {
            chan_votes[0]++;
        } else if (GXW.tev[s].color == GX_COLOR1A1 || GXW.tev[s].color == GX_COLOR1 || GXW.tev[s].color == GX_ALPHA1) {
            chan_votes[1]++;
        }
        gx_unit_of_stage[s] = -1;
        if (map >= GX_MAX_TEXMAP) {
            continue;
        }
        /* one unit per (map, texcoord): a map sampled at two coordinates takes two units */
        u8 coord = GXW.tev[s].coord < GX_MAX_TEXGEN ? GXW.tev[s].coord : 0;
        int u = 0;
        while (u < s_units && !(s_unit_map[u] == map && s_unit_coord[u] == coord)) {
            u++;
        }
        if (u < s_units) {
            gx_unit_of_stage[s] = u;
            continue;
        }
        if (s_units == 3) {
            static int warned;
            gx_unit_of_stage[s] = gx_unit_of_map[map]; /* units full: the map's first coordinate */
            if (gx_unit_of_stage[s] < 0 && !warned) {
                warned = 1;
                PLOG_W("GX: a TEV setup samples more than 3 textures (PICA has 3 units)");
            }
            continue;
        }
        if (gx_unit_of_map[map] < 0) {
            gx_unit_of_map[map] = s_units;
        }
        gx_unit_of_stage[s] = s_units;
        s_unit_map[s_units] = map;
        s_unit_coord[s_units] = coord;
        s_units++;
    }
    /* a projective (MTX3x4) texgen goes on unit 0, the one PICA unit with a projective lookup (shader path: q is
     * passed on in texcoord0.w; the CPU path has divided already and passes q = 1) */
    for (int k = 1; k < s_units && gx_opt_vshtg; k++) {
        if (GXW.texgen[s_unit_coord[0]].func != GX_TG_MTX3x4 && GXW.texgen[s_unit_coord[k]].func == GX_TG_MTX3x4) {
            int tm = s_unit_map[0], tc = s_unit_coord[0];
            s_unit_map[0] = s_unit_map[k];
            s_unit_coord[0] = s_unit_coord[k];
            s_unit_map[k] = tm;
            s_unit_coord[k] = tc;
            for (int m = 0; m < GX_MAX_TEXMAP; m++) {
                gx_unit_of_map[m] = gx_unit_of_map[m] == 0 ? k : gx_unit_of_map[m] == k ? 0 : gx_unit_of_map[m];
            }
            for (int st = 0; st < GX_MAX_TEV; st++) {
                gx_unit_of_stage[st] = gx_unit_of_stage[st] == 0 ? k : gx_unit_of_stage[st] == k ? 0 : gx_unit_of_stage[st];
            }
            break;
        }
    }
    fog_ramp_setup();
    s_color_chan = chan_votes[1] > chan_votes[0] ? 1 : 0;
    if (chan_votes[0] && chan_votes[1]) {
        static int warned;
        if (!warned) {
            warned = 1;
            PLOG_W("GX: a TEV setup uses both color channels (PICA has one vertex color)");
        }
    }
}

/* The parts of the PICA state, by the GX state they read (build_dirty rebuilds only the dirty ones). */
/* the units (TEV order), the texture maps and TLUTs: the texture tier's lookups for the units given */
static void tex_units_from(PlatGpuTexUnit* units3, int units, const int* umap, const int* ucoord, int fogu, u32 fogt) {
    for (int u = 0; u < 3; u++) {
        PlatGpuTexUnit* tu = &units3[u];
        if (u == fogu) {
            tu->handle = fogt;
            tu->wrap_s = tu->wrap_t = 0; /* clamp to edge */
            tu->min_linear = tu->mag_linear = 1;
            continue;
        }
        if (u >= units) {
            continue;
        }
        u16 w, h;
        int map = umap[u];
        tu->handle = gx_tex_handle_for(map, &w, &h);
        const GxTexObj* t = &GXW.tex_map[map];
        static const u8 wrap[3] = {0 /*CLAMP_TO_EDGE*/, 2 /*REPEAT*/, 3 /*MIRRORED_REPEAT*/};
        tu->wrap_s = wrap[t->wrap_s % 3];
        tu->wrap_t = wrap[t->wrap_t % 3];
        tu->proj = u == 0 && GXW.texgen[ucoord[0]].func == GX_TG_MTX3x4;
        gx_tex_unit_sampler(tu, t, map); /* min/mag filter, mip filter, LOD bias (the texfilter option) */
        if (__builtin_expect(gx_texfmtlog_on, 0)) {
            gx_tex_fmtlog_note(t, tu->handle);
        }
    }
}

static inline __attribute__((always_inline)) void build_tex_units(PlatGpuState* st) {
    tex_units_from(st->tex, s_units, s_unit_map, s_unit_coord, s_fog_unit, s_fog_tex);
}

static void build_tev(PlatGpuState* st) { /* TEV */
    gx_tev_compile_memo(st);
    if (s_fog_unit >= 0) {
        /* the fog stage; with no stage left the PICA fog does it (build_fog) */
        const GXColor fc = GXW.fog_color;
        if (!gx_tev_add_fog(st, s_fog_unit, (u32)fc.r | (u32)fc.g << 8 | (u32)fc.b << 16)) {
            s_fog_unit = -1;
        }
    }
}

static void build_chan_flags(void) { /* the units (TEV order), texgens, channels */
    /* what the transform needs per vertex (gxunlit) */
    s_need_both = 0;
    for (int u = 0; u < s_units; u++) {
        u8 src = GXW.texgen[s_unit_coord[u]].src;
        if (GXW.texgen[s_unit_coord[u]].func == GX_TG_SRTG || src == GX_TG_COLOR0 || src == GX_TG_COLOR1) {
            s_need_both = 1;
        }
    }
    for (int ch = 0; ch < 2; ch++) {
        s_unlit[ch] = !GXW.chan[ch].enable && !GXW.chan[ch + 2].enable;
        s_mat_vtx_rgb[ch] = GXW.chan[ch].mat_src == GX_SRC_VTX;
        s_mat_vtx_a[ch] = GXW.chan[ch + 2].mat_src == GX_SRC_VTX;
    }
    s_need_nrm = !s_unlit[s_color_chan] || (s_need_both && !s_unlit[1 - s_color_chan]);
}

static void build_pix(PlatGpuState* st) { /* the pixel pipeline */
    /* alpha compare */
    u8 c0 = GXW.alpha_comp0, c1 = GXW.alpha_comp1, op = GXW.alpha_op;
    st->alpha_test_enable = 1;
    if ((c0 == GX_ALWAYS && c1 == GX_ALWAYS) || (op == GX_AOP_OR && (c0 == GX_ALWAYS || c1 == GX_ALWAYS))) {
        st->alpha_test_enable = 0;
    } else if (op == GX_AOP_AND && c1 == GX_ALWAYS) {
        st->alpha_test_func = pica_func(c0);
        st->alpha_test_ref = GXW.alpha_ref0;
    } else if (op == GX_AOP_AND && c0 == GX_ALWAYS) {
        st->alpha_test_func = pica_func(c1);
        st->alpha_test_ref = GXW.alpha_ref1;
    } else if (op == GX_AOP_OR && c1 == GX_NEVER) {
        st->alpha_test_func = pica_func(c0);
        st->alpha_test_ref = GXW.alpha_ref0;
    } else if (op == GX_AOP_OR && c0 == GX_NEVER) {
        st->alpha_test_func = pica_func(c1);
        st->alpha_test_ref = GXW.alpha_ref1;
    } else {
        static int warned;
        if (!warned) {
            warned = 1;
            PLOG_W("GX: two-sided alpha compare (%u %u op %u %u %u) uses its first test", c0, GXW.alpha_ref0, op, c1,
                   GXW.alpha_ref1);
        }
        st->alpha_test_func = pica_func(c0);
        st->alpha_test_ref = GXW.alpha_ref0;
    }

    /* blending */
    switch (GXW.blend_type) {
    case GX_BM_BLEND:
        st->blend_mode = 1;
        st->blend_eq_rgb = st->blend_eq_alpha = 0;
        st->blend_src_rgb = st->blend_src_alpha = blend_factor(GXW.blend_src, 1);
        st->blend_dst_rgb = st->blend_dst_alpha = blend_factor(GXW.blend_dst, 0);
        break;
    case GX_BM_SUBTRACT:
        st->blend_mode = 1;
        st->blend_eq_rgb = st->blend_eq_alpha = 2; /* dst - src */
        st->blend_src_rgb = st->blend_src_alpha = 1;
        st->blend_dst_rgb = st->blend_dst_alpha = 1;
        break;
    case GX_BM_LOGIC:
        st->blend_mode = 2;
        st->logic_op = logic_op(GXW.blend_logic);
        break;
    default:
        st->blend_mode = 0;
        break;
    }

    /* depth and writes */
    st->depth_test = GXW.z_enable;
    st->depth_func = GXW.z_enable ? pica_func(GXW.z_func) : 1;
    st->depth_write = GXW.z_update;
    /* RGB8 pixel format has no alpha: destination alpha reads 1, which the
     * port keeps by never writing alpha then (the EFB alpha is cleared to 1). */
    int alpha_writes = GXW.alpha_update && GXW.pixel_fmt != GX_PF_RGB8_Z24;
    st->color_write = (u8)((GXW.color_update ? 0x7 : 0) | (alpha_writes ? 0x8 : 0));
    st->cull = 0; /* culled here */
    build_fog(st);
}

static void build_sci(PlatGpuState* st) { /* scissor and viewport */
    /* scissor (inclusive GX box -> exclusive) and viewport */
    s32 x0 = (s32)GXW.scissor[0] - GXW.scissor_off[0], y0 = (s32)GXW.scissor[1] - GXW.scissor_off[1];
    s32 x1 = x0 + (s32)GXW.scissor[2], y1 = y0 + (s32)GXW.scissor[3];
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > GXW.efb_w) x1 = GXW.efb_w;
    if (y1 > GXW.efb_h) y1 = GXW.efb_h;
    if (__builtin_expect(GXW.wide != 0, 0) && x0 == 0 && x1 >= PLAT_GPU_GAME_EFB_W) {
        /* wide resolution modes, a widened 3D viewport (gx_wide_update): a full-width scissor covers the added
         * columns too (the viewport's extent) */
        x0 = (s32)GXW.vp[0];
        x1 = (s32)(GXW.vp[0] + GXW.vp[2]);
        if (x0 > 0) x0 = 0;
        if (x0 < -1024) x0 = -1024; /* the back end clamps to the shown region */
        if (x1 < PLAT_GPU_GAME_EFB_W) x1 = PLAT_GPU_GAME_EFB_W;
        if (x1 > 2048) x1 = 2048;
    }
    st->scissor_x0 = (s16)x0;
    st->scissor_y0 = (s16)y0;
    st->scissor_x1 = (s16)(x1 > x0 ? x1 : x0);
    st->scissor_y1 = (s16)(y1 > y0 ? y1 : y0);
    st->viewport_x = GXW.vp[0];
    st->viewport_y = GXW.vp[1];
    st->viewport_w = GXW.vp[2];
    st->viewport_h = GXW.vp[3];
    st->depth_near = GXW.vp[4];
    st->depth_far = GXW.vp[5];
}

/* The whole PICA state for the GX state in force, into `st` (and the transform's flags). */
static void build_full(PlatGpuState* st) {
    memset(st, 0, sizeof(*st));
    assign_units();
    build_tev(st);
    build_tex_units(st);
    build_chan_flags();
    build_pix(st);
    build_sci(st);
}

/* ---- The dirty classes only, into the kept state ---- */
int gx_opt_dirty = 1;
u32 gx_dirty = GXD_ALL;
u32 gx_build_serial, gx_cls_epoch = 1;
#define PIX_FROM offsetof(PlatGpuState, alpha_test_enable)
#define PIX_TO offsetof(PlatGpuState, scissor_x0)
static struct {
    u32 builds, classes[5], checks, bad, vchecks, vbad, logged;
} s_dv;

static void build_one(u32 d);
static void build_dirty(u32 d) {
    gx_build_serial++;
    if (gx_opt_one) {
        build_one(d);
        return;
    }
    PlatGpuState* st = &s_state;
    u32 regions = 0;
    if ((d & GXD_TEV) && GXW.fog_type != GX_FOG_NONE) {
        d |= GXD_PIX; /* the fog ramp takes a stage and a unit, or the PICA fog does */
    }
    if (d & GXD_TEV) {
        assign_units();
        memset(st, 0, offsetof(PlatGpuState, tex));
        build_tev(st);
        regions |= PLAT_GPU_R_TEV;
    }
    if (d & (GXD_TEV | GXD_TEX)) {
        memset(st->tex, 0, sizeof(st->tex));
        build_tex_units(st);
        regions |= PLAT_GPU_R_TEX;
    }
    if (d & (GXD_TEV | GXD_CHAN)) {
        build_chan_flags();
    }
    if (d & GXD_PIX) {
        /* not the fog LUT and its id: they are read only while fog_enable is set, and build_fog keeps them as a pair */
        memset((u8*)st + PIX_FROM, 0, offsetof(PlatGpuState, fog_lut_id) - PIX_FROM);
        build_pix(st);
        regions |= PLAT_GPU_R_PIX;
    }
    if (d & GXD_SCI) {
        build_sci(st);
        regions |= PLAT_GPU_R_SCI;
    }
    if (regions != 0) {
        plat_gpu_set_state_dirty(st, regions);
    }
    s_dv.builds++;
    for (int k = 0; k < 5; k++) {
        s_dv.classes[k] += d >> k & 1;
    }
}

/* gx_opt_dirty 2 (gxone=2): the full build of the same GX state must give the kept state and flags. */
static GX_COLD void verify_dirty(u32 d) {
    int units = s_units, cchan = s_color_chan, need_both = s_need_both, need_nrm = s_need_nrm, fogu = s_fog_unit;
    f32 foga = s_fog_a, fogb = s_fog_b;
    u32 fogt = s_fog_tex;
    int ucoord[3], umap[3], uom[GX_MAX_TEXMAP], uos[GX_MAX_TEV];
    u8 unlit[2] = {s_unlit[0], s_unlit[1]}, mrgb[2] = {s_mat_vtx_rgb[0], s_mat_vtx_rgb[1]};
    u8 ma[2] = {s_mat_vtx_a[0], s_mat_vtx_a[1]};
    memcpy(ucoord, s_unit_coord, sizeof(ucoord));
    memcpy(umap, s_unit_map, sizeof(umap));
    memcpy(uom, gx_unit_of_map, sizeof(uom));
    memcpy(uos, gx_unit_of_stage, sizeof(uos));
    static PlatGpuState full;
    build_full(&full);
    u32 bad = 0;
    static const u16 k_rg[5] = {0, offsetof(PlatGpuState, tex), PIX_FROM, PIX_TO, sizeof(PlatGpuState)};
    for (int r = 0; r < 4; r++) {
        size_t to = k_rg[r + 1];
        if (r == 2 && !full.fog_enable) {
            to = offsetof(PlatGpuState, fog_lut_id); /* the LUT and its id are not read with fog off */
        }
        if (memcmp((const u8*)&full + k_rg[r], (const u8*)&s_state + k_rg[r], to - k_rg[r]) != 0) {
            bad |= 1u << r;
        }
    }
    if (units != s_units || fogu != s_fog_unit || cchan != s_color_chan || memcmp(ucoord, s_unit_coord, sizeof(ucoord)) != 0 ||
        memcmp(umap, s_unit_map, sizeof(umap)) != 0 || memcmp(uom, gx_unit_of_map, sizeof(uom)) != 0 ||
        memcmp(uos, gx_unit_of_stage, sizeof(uos)) != 0) {
        bad |= 0x10; /* units */
    }
    if (need_both != s_need_both || need_nrm != s_need_nrm || memcmp(unlit, s_unlit, 2) != 0 ||
        memcmp(mrgb, s_mat_vtx_rgb, 2) != 0 || memcmp(ma, s_mat_vtx_a, 2) != 0) {
        bad |= 0x20; /* transform flags */
    }
    s_dv.checks++;
    if (bad != 0) {
        s_dv.bad++;
        if (s_dv.logged < 20) {
            s_dv.logged++;
            PLOG_W("gxdirty verify: frame %lu state mismatch, parts 0x%02lx (1 TEV, 2 TEX, 4 PIX, 8 SCI, 10 units, "
                   "20 flags), classes rebuilt 0x%02lx",
                   (unsigned long)gx_perf_frame_no(), (unsigned long)bad, (unsigned long)d);
        }
    }
    /* go on with the kept result (what gx_opt_dirty 1 draws) */
    s_units = units;
    s_fog_unit = fogu;
    s_fog_a = foga;
    s_fog_b = fogb;
    s_fog_tex = fogt;
    s_color_chan = cchan;
    s_need_both = need_both;
    s_need_nrm = need_nrm;
    memcpy(s_unit_coord, ucoord, sizeof(ucoord));
    memcpy(s_unit_map, umap, sizeof(umap));
    memcpy(gx_unit_of_map, uom, sizeof(uom));
    memcpy(gx_unit_of_stage, uos, sizeof(uos));
    memcpy(s_unlit, unlit, 2);
    memcpy(s_mat_vtx_rgb, mrgb, 2);
    memcpy(s_mat_vtx_a, ma, 2);
}

/* ---- switch gxone: interned class ids (GX native step 2, docs/archive/PORT_3DS_GX_NATIVE.md) ----
 * The setters mark the classes; at the draw boundary build_one looks each dirty class up by its GX bytes (full
 * key compare) and gets an id whose block of PICA words the back end built once (plat_gpu_one_block, the port's own
 * encoders); plat_gpu_set_state_one gets the ids and compares only them from there on.
 *   TEV: the GX TEV bytes the TEV memo keys on (stages, registers, konst colours, swap tables, the unit of each
 *     stage) with the fog stage's unit and colour; the entry holds the TEV region and the fog unit after the build.
 *     Its block also holds the fog mode and colour (pixel class): a second table keyed by (TEV entry, fog word)
 *     owns the block id.
 *   TEX: the texture units as build_tex_units leaves them (handles from the texture tier, sampler fields): the
 *     lookups that check the texture memory still run on each TEX change.
 *   PIX: the GX pixel-engine bytes (alpha compare, blend, depth, colour and alpha update, pixel format) with the
 *     scissor, its offset, the EFB size and the viewport; the entry holds the PIX region without the fog fields
 *     (build_fog runs on each PIX change, as the LUT and its id are kept apart) and the scissor/viewport region.
 * Tables: power-of-two index of (hash, entry) pairs, linear probing, at most half full; entries and keys in order
 * of first use. A full table is cleared with its back-end store (all ids of the class change). */
int gx_opt_one;
#define ONE_TEV_KEYW 168u /* 4 + 16 stages x 35 + 32 + 16 + 16 + 16 + 4 bytes */
typedef struct {
    u32* slot; /* 2 words per slot: hash, entry + 1 (0: empty) */
    u32 smask;
    u32 n, cap;
    u32* keys; /* key words of all entries, in order */
    u32 kused, kcap;
    u32* kref; /* per entry: key offset << 8 | key words */
    u32* out;  /* per entry: outw words */
    u32 outw;
    u32 hits, misses, resets;
} OneTab;
enum { OT_TEV, OT_TEVB, OT_TEX, OT_PIX, OT_N };
static OneTab s_ot[OT_N];
static u32 s_one_ids[3];      /* the ids in force (PLAT_GPU_C_*) */
static s32 s_one_tev_e = -1;  /* the TEV entry in force */
static u32 s_one_tevb_k[2];   /* the (TEV entry, fog word) the TEV id is for */
static int s_one_tevb_valid;
#define OT_PIX_OUTW 14u /* 4 PIX words, cull, 8 scissor/viewport words, id */

static u32 one_hash(const u32* k, u32 n) {
    u32 h = 2166136261u;
    for (u32 i = 0; i < n; i++) {
        h = (h ^ k[i]) * 16777619u;
    }
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    h *= 0xC2B2AE35u;
    h ^= h >> 16;
    return h;
}

static int one_tab_init(OneTab* t, u32 cap, u32 kcap, u32 outw) {
    t->cap = cap;
    t->smask = cap * 2 - 1;
    t->kcap = kcap;
    t->outw = outw;
    t->slot = calloc((size_t)(t->smask + 1) * 2, 4);
    t->keys = malloc((size_t)kcap * 4);
    t->kref = malloc((size_t)cap * 4);
    t->out = malloc((size_t)cap * outw * 4);
    return t->slot != NULL && t->keys != NULL && t->kref != NULL && t->out != NULL;
}

static void one_tab_clear(OneTab* t) {
    gx_cls_epoch++; /* nmap's class records name entries and ids of the tables */
    memset(t->slot, 0, (size_t)(t->smask + 1) * 8);
    t->n = 0;
    t->kused = 0;
    t->resets++;
}

static s32 one_find(const OneTab* t, const u32* key, u32 kw, u32 h) {
    for (u32 i = h & t->smask;; i = (i + 1) & t->smask) {
        const u32* s = t->slot + 2 * i;
        if (s[1] == 0) {
            return -1;
        }
        if (s[0] == h) {
            u32 e = s[1] - 1, r = t->kref[e];
            if ((r & 0xFFu) == kw && gx_mem_equal(t->keys + (r >> 8), key, kw * 4)) {
                return (s32)e;
            }
        }
    }
}

/* -1: full (the caller clears the table) */
static s32 one_add(OneTab* t, const u32* key, u32 kw, u32 h) {
    if (t->n >= t->cap || t->kused + kw > t->kcap) {
        return -1;
    }
    u32 e = t->n++;
    memcpy(t->keys + t->kused, key, kw * 4);
    t->kref[e] = t->kused << 8 | kw;
    t->kused += kw;
    u32 i = h & t->smask;
    while (t->slot[2 * i + 1] != 0) {
        i = (i + 1) & t->smask;
    }
    t->slot[2 * i] = h;
    t->slot[2 * i + 1] = e + 1;
    return (s32)e;
}

static inline u32* one_out(OneTab* t, s32 e) { return t->out + (size_t)e * t->outw; }

/* the back end's block for the class part of st; a full store is cleared with the table that owns its ids */
static u32 one_block(int cls, OneTab* owner, const PlatGpuState* st) {
    u32 id = plat_gpu_one_block(cls, st);
    if (id == 0) {
        one_tab_clear(owner);
        plat_gpu_one_reset(cls);
        id = plat_gpu_one_block(cls, st);
    }
    return id;
}

static void one_tev(PlatGpuState* st) {
    u32 key[ONE_TEV_KEYW];
    u8* k = (u8*)key;
    u32 n = GXW.num_tev ? GXW.num_tev : 1;
    if (n > 16) {
        n = 16;
    }
    k[0] = GXW.num_tev;
    k[1] = (u8)s_fog_unit;
    k[2] = k[3] = 0;
    u32 p = 4;
    memcpy(k + p, GXW.tev, n * sizeof(GXW.tev[0]));
    p += n * sizeof(GXW.tev[0]);
    memcpy(k + p, GXW.tev_reg, sizeof(GXW.tev_reg));
    p += sizeof(GXW.tev_reg);
    memcpy(k + p, GXW.tev_kcolor, sizeof(GXW.tev_kcolor));
    p += sizeof(GXW.tev_kcolor);
    memcpy(k + p, GXW.swap_table, sizeof(GXW.swap_table));
    p += sizeof(GXW.swap_table);
    for (u32 i = 0; i < n; i++) {
        k[p++] = (u8)gx_unit_of_stage[i];
    }
    if (s_fog_unit >= 0) { /* the fog stage's colour */
        k[p++] = GXW.fog_color.r;
        k[p++] = GXW.fog_color.g;
        k[p++] = GXW.fog_color.b;
    }
    while (p & 3) {
        k[p++] = 0;
    }
    u32 kw = p >> 2;
    OneTab* t = &s_ot[OT_TEV];
    u32 h = one_hash(key, kw);
    s32 e = one_find(t, key, kw, h);
    if (e >= 0) {
        t->hits++;
        const u32* o = one_out(t, e);
        memcpy(st, o, offsetof(PlatGpuState, tex));
        s_fog_unit = (int)(s32)o[offsetof(PlatGpuState, tex) / 4];
    } else {
        t->misses++;
        memset(st, 0, offsetof(PlatGpuState, tex));
        build_tev(st);
        e = one_add(t, key, kw, h);
        if (e < 0) { /* full: the TEV ids go with it (their table keys on TEV entries) */
            one_tab_clear(t);
            one_tab_clear(&s_ot[OT_TEVB]);
            plat_gpu_one_reset(PLAT_GPU_C_TEV);
            s_one_tevb_valid = 0;
            e = one_add(t, key, kw, h);
        }
        if (e >= 0) {
            u32* o = one_out(t, e);
            memcpy(o, st, offsetof(PlatGpuState, tex));
            o[offsetof(PlatGpuState, tex) / 4] = (u32)s_fog_unit;
        }
    }
    if (e != s_one_tev_e) {
        s_one_tevb_valid = 0;
    }
    s_one_tev_e = e;
}

static void one_tevb(const PlatGpuState* st) {
    u32 key[2] = {(u32)s_one_tev_e, st->fog_enable ? (st->fog_color & 0xFFFFFFu) | 0x1000000u : 0};
    if (s_one_tev_e < 0) {
        s_one_ids[PLAT_GPU_C_TEV] = 0;
        return;
    }
    if (s_one_tevb_valid && key[0] == s_one_tevb_k[0] && key[1] == s_one_tevb_k[1]) {
        return; /* the id in force */
    }
    OneTab* t = &s_ot[OT_TEVB];
    u32 h = one_hash(key, 2);
    s32 e = one_find(t, key, 2, h);
    u32 id;
    if (e >= 0) {
        t->hits++;
        id = *one_out(t, e);
    } else {
        t->misses++;
        if (t->n >= t->cap) {
            one_tab_clear(t);
            plat_gpu_one_reset(PLAT_GPU_C_TEV);
        }
        id = one_block(PLAT_GPU_C_TEV, t, st);
        e = one_add(t, key, 2, h);
        if (e >= 0) {
            *one_out(t, e) = id;
        }
    }
    s_one_ids[PLAT_GPU_C_TEV] = id;
    s_one_tevb_k[0] = key[0];
    s_one_tevb_k[1] = key[1];
    s_one_tevb_valid = 1;
}

static void one_tex(const PlatGpuState* st) {
    const u32* key = (const u32*)st->tex;
    enum { KW = sizeof(st->tex) / 4 };
    OneTab* t = &s_ot[OT_TEX];
    u32 h = one_hash(key, KW);
    s32 e = one_find(t, key, KW, h);
    u32 id;
    if (e >= 0) {
        t->hits++;
        id = *one_out(t, e);
    } else {
        t->misses++;
        if (t->n >= t->cap) {
            one_tab_clear(t);
            plat_gpu_one_reset(PLAT_GPU_C_TEX);
        }
        id = one_block(PLAT_GPU_C_TEX, t, st);
        e = one_add(t, key, KW, h);
        if (e >= 0) {
            *one_out(t, e) = id;
        }
    }
    s_one_ids[PLAT_GPU_C_TEX] = id;
}

static void one_pix(PlatGpuState* st, u32 d) {
    u32 key[17];
    key[0] = GXW.alpha_comp0 | (u32)GXW.alpha_ref0 << 8 | (u32)GXW.alpha_op << 16 | (u32)GXW.alpha_comp1 << 24;
    key[1] = GXW.alpha_ref1 | (u32)GXW.blend_type << 8 | (u32)GXW.blend_src << 16 | (u32)GXW.blend_dst << 24;
    key[2] = GXW.blend_logic | (u32)GXW.z_enable << 8 | (u32)GXW.z_func << 16 | (u32)GXW.z_update << 24;
    key[3] = GXW.color_update | (u32)GXW.alpha_update << 8 | (u32)GXW.pixel_fmt << 16;
    memcpy(key + 4, GXW.scissor, 16);
    memcpy(key + 8, GXW.scissor_off, 8);
    key[10] = GXW.efb_w | (u32)GXW.efb_h << 16;
    memcpy(key + 11, GXW.vp, 24);
    OneTab* t = &s_ot[OT_PIX];
    u32 h = one_hash(key, 17);
    s32 e = one_find(t, key, 17, h);
    u8* pix = (u8*)st + PIX_FROM;
    u32 id;
    if (e >= 0) {
        t->hits++;
        const u32* o = one_out(t, e);
        if (d & GXD_PIX) {
            memset(pix, 0, offsetof(PlatGpuState, fog_lut_id) - PIX_FROM);
            memcpy(pix, o, 16);
            st->cull = (u8)o[4];
            build_fog(st);
        }
        if (d & GXD_SCI) {
            memcpy(&st->scissor_x0, o + 5, 32);
        }
        id = o[13];
    } else {
        t->misses++;
        if (d & GXD_PIX) {
            memset(pix, 0, offsetof(PlatGpuState, fog_lut_id) - PIX_FROM);
            build_pix(st);
        }
        if (d & GXD_SCI) {
            build_sci(st);
        }
        if (t->n >= t->cap) {
            one_tab_clear(t);
            plat_gpu_one_reset(PLAT_GPU_C_PIX);
        }
        id = one_block(PLAT_GPU_C_PIX, t, st);
        e = one_add(t, key, 17, h);
        if (e >= 0) {
            u32* o = one_out(t, e);
            memcpy(o, pix, 16);
            o[4] = st->cull;
            memcpy(o + 5, &st->scissor_x0, 32);
            o[13] = id;
        }
    }
    s_one_ids[PLAT_GPU_C_PIX] = id;
}

_Static_assert(offsetof(PlatGpuState, cull) - offsetof(PlatGpuState, alpha_test_enable) == 16, "PIX words before cull");
_Static_assert(sizeof(PlatGpuState) - offsetof(PlatGpuState, scissor_x0) == 32, "scissor and viewport words");
_Static_assert(offsetof(PlatGpuState, tex) % 4 == 0 && sizeof(((PlatGpuState*)0)->tex) % 4 == 0, "TEV and TEX words");

/* build_dirty with ids: the same parts in the same order; a class found by its GX bytes is copied, not built */
static void build_one(u32 d) {
    PlatGpuState* st = &s_state;
    u32 regions = 0;
    if ((d & GXD_TEV) && GXW.fog_type != GX_FOG_NONE) {
        d |= GXD_PIX; /* the fog ramp takes a stage and a unit, or the PICA fog does */
    }
    if (d & GXD_TEV) {
        GX_B2(E_ASSIGN, assign_units());
        GX_B2(E_TEV, one_tev(st));
        regions |= PLAT_GPU_R_TEV;
    }
    if (d & (GXD_TEV | GXD_TEX)) {
        memset(st->tex, 0, sizeof(st->tex));
        GX_B2(E_TEX, build_tex_units(st); one_tex(st));
        regions |= PLAT_GPU_R_TEX;
    }
    if (d & (GXD_TEV | GXD_CHAN)) {
        GX_B2(E_CHAN, build_chan_flags());
    }
    if (d & (GXD_PIX | GXD_SCI)) {
        GX_B2(E_PIX, one_pix(st, d));
        regions |= (d & GXD_PIX ? PLAT_GPU_R_PIX : 0) | (d & GXD_SCI ? PLAT_GPU_R_SCI : 0);
    }
    if (d & (GXD_TEV | GXD_PIX)) {
        GX_B2(E_TEVB, one_tevb(st));
    }
    if (regions != 0) {
        GX_B2(E_SET, plat_gpu_set_state_one(st, regions, s_one_ids));
    }
    s_dv.builds++;
    for (int k = 0; k < 5; k++) {
        s_dv.classes[k] += d >> k & 1;
    }
}

/* switch gxone (gx_opts_init): needs the back end's and the tables */
static void one_init(void) {
    gx_opt_one = plat_gpu_one_active();
    if (!gx_opt_one || s_ot[OT_TEV].slot != NULL) {
        return;
    }
    if (!one_tab_init(&s_ot[OT_TEV], 512, 16384, offsetof(PlatGpuState, tex) / 4 + 1) ||
        !one_tab_init(&s_ot[OT_TEVB], plat_gpu_one_capacity(PLAT_GPU_C_TEV), plat_gpu_one_capacity(PLAT_GPU_C_TEV) * 2, 1) ||
        !one_tab_init(&s_ot[OT_TEX], plat_gpu_one_capacity(PLAT_GPU_C_TEX), plat_gpu_one_capacity(PLAT_GPU_C_TEX) * 12, 1) ||
        !one_tab_init(&s_ot[OT_PIX], plat_gpu_one_capacity(PLAT_GPU_C_PIX), plat_gpu_one_capacity(PLAT_GPU_C_PIX) * 17,
                      OT_PIX_OUTW)) {
        PLOG_W("gxone: no memory for the class tables: off (the back end encodes the classes from the state)");
        gx_opt_one = 0;
        for (int i = 0; i < OT_N; i++) {
            free(s_ot[i].slot);
            free(s_ot[i].keys);
            free(s_ot[i].kref);
            free(s_ot[i].out);
            memset(&s_ot[i], 0, sizeof(s_ot[i]));
        }
    }
}

static void one_log(u32 frames) {
    static const char* const k_name[OT_N] = {"tev", "tevb", "tex", "pix"};
    /* One line for the four class tables: hits/misses per frame, entries/capacity, resets (total). */
    char line[220];
    int n = snprintf(line, sizeof(line), "gxone frame %lu: classes hits/misses per frame, entries/capacity, resets:",
                     (unsigned long)gx_perf_frame_no());
    for (int i = 0; i < OT_N; i++) {
        OneTab* t = &s_ot[i];
        if (n > 0 && n < (int)sizeof(line)) {
            n += snprintf(line + n, sizeof(line) - (size_t)n, " %s %lu/%lu %lu/%lu %lu", k_name[i],
                          (unsigned long)(t->hits / frames), (unsigned long)(t->misses / frames), (unsigned long)t->n,
                          (unsigned long)t->cap, (unsigned long)t->resets);
        }
        t->hits = t->misses = 0;
    }
    PLOG_I("%s", line);
}

/* ---- Lighting ---- */

static f32 clampf(f32 v, f32 lo, f32 hi) { return v < lo ? lo : v > hi ? hi : v; }

static f32 light_channel(int ch, const f32* pos, const f32* nrm, f32 base_mat, f32 base_amb, int comp) {
    /* comp: 0..2 = r,g,b ; 3 = alpha */
    (void)ch;
    const typeof(GXW.chan[0])* c = &GXW.chan[ch];
    f32 acc = base_amb;
    for (int l = 0; l < GX_MAX_LIGHT; l++) {
        if (!(c->light_mask & (1u << l))) {
            continue;
        }
        const GxLightObj* lt = &GXW.light[l];
        f32 ldir[3] = {lt->pos[0] - pos[0], lt->pos[1] - pos[1], lt->pos[2] - pos[2]};
        f32 attn = 1.0f;
        f32 d2 = ldir[0] * ldir[0] + ldir[1] * ldir[1] + ldir[2] * ldir[2];
        f32 d = sqrtf(d2);
        if (d > 0) {
            ldir[0] /= d;
            ldir[1] /= d;
            ldir[2] /= d;
        }
        if (c->attn_fn == GX_AF_SPEC) {
            f32 ndl = nrm[0] * ldir[0] + nrm[1] * ldir[1] + nrm[2] * ldir[2];
            f32 a = ndl >= 0 ? nrm[0] * lt->dir[0] + nrm[1] * lt->dir[1] + nrm[2] * lt->dir[2] : 0;
            if (a < 0) {
                a = 0;
            }
            f32 num = lt->a[0] + lt->a[1] * a + lt->a[2] * a * a;
            f32 den = lt->k[0] + lt->k[1] * a + lt->k[2] * a * a;
            attn = (num > 0 ? num : 0) / (den != 0 ? den : 1e-6f);
        } else if (c->attn_fn == GX_AF_SPOT) {
            f32 cs = ldir[0] * lt->dir[0] + ldir[1] * lt->dir[1] + ldir[2] * lt->dir[2];
            if (cs < 0) {
                cs = 0;
            }
            f32 num = lt->a[0] + lt->a[1] * cs + lt->a[2] * cs * cs;
            f32 den = lt->k[0] + lt->k[1] * d + lt->k[2] * d2;
            attn = (num > 0 ? num : 0) / (den != 0 ? den : 1e-6f);
        }
        f32 diff = 1.0f;
        if (c->diff_fn != GX_DF_NONE) {
            diff = nrm[0] * ldir[0] + nrm[1] * ldir[1] + nrm[2] * ldir[2];
            if (c->diff_fn == GX_DF_CLAMP && diff < 0) {
                diff = 0;
            }
        }
        const u8* lc = &lt->color.r;
        acc += attn * diff * (f32)lc[comp];
    }
    acc = clampf(acc, 0, 255);
    return base_mat * acc / 255.0f;
}

/* Output color of channel pair `ch` (0 = COLOR0/ALPHA0) for a vertex. */
static GXColor channel_color(int ch, const GxVertex* v, const f32* pos, const f32* nrm) {
    GXColor out;
    for (int part = 0; part < 2; part++) { /* color, alpha */
        int c = ch + part * 2;
        const typeof(GXW.chan[0])* cc = &GXW.chan[c];
        GXColor mat = cc->mat_src == GX_SRC_VTX ? v->clr[ch] : GXW.mat[ch];
        GXColor amb = cc->amb_src == GX_SRC_VTX ? v->clr[ch] : GXW.amb[ch];
        if (!cc->enable) {
            if (part == 0) {
                out.r = mat.r;
                out.g = mat.g;
                out.b = mat.b;
            } else {
                out.a = mat.a;
            }
            continue;
        }
        if (part == 0) {
            out.r = (u8)clampf(light_channel(c, pos, nrm, mat.r, amb.r, 0), 0, 255);
            out.g = (u8)clampf(light_channel(c, pos, nrm, mat.g, amb.g, 1), 0, 255);
            out.b = (u8)clampf(light_channel(c, pos, nrm, mat.b, amb.b, 2), 0, 255);
        } else {
            out.a = (u8)clampf(light_channel(c, pos, nrm, mat.a, amb.a, 3), 0, 255);
        }
    }
    return out;
}

/* ---- Texture coordinates ---- */

static const f32* matrix_rows(u32 id) {
    static const f32 ident[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    if (id < 30) {
        return &GXW.pos_mtx[id / 3][0][0];
    }
    if (id < 60) {
        return &GXW.tex_mtx[(id - 30) / 3][0][0];
    }
    return &ident[0][0];
}

static void texgen(int coord, const GxVertex* v, const GXColor* chan_out, f32* out) {
    const typeof(GXW.texgen[0])* tg = &GXW.texgen[coord];
    f32 src[4] = {0, 0, 1, 1};
    switch (tg->src) {
    case GX_TG_POS: src[0] = v->pos[0]; src[1] = v->pos[1]; src[2] = v->pos[2]; break;
    case GX_TG_NRM: src[0] = v->nrm[0]; src[1] = v->nrm[1]; src[2] = v->nrm[2]; break;
    case GX_TG_COLOR0:
    case GX_TG_COLOR1: {
        const GXColor* c = &chan_out[tg->src - GX_TG_COLOR0];
        out[0] = c->r / 255.0f;
        out[1] = c->g / 255.0f;
        return;
    }
    default:
        if (tg->src >= GX_TG_TEX0 && tg->src <= GX_TG_TEX7) {
            int t = tg->src - GX_TG_TEX0;
            src[0] = v->tex[t][0];
            src[1] = v->tex[t][1];
        } else if (tg->src >= GX_TG_TEXCOORD0) {
            /* bump: the source coordinate (embossing offset not applied) */
            int t = tg->src - GX_TG_TEXCOORD0;
            src[0] = v->tex[t][0];
            src[1] = v->tex[t][1];
        }
        break;
    }
    if (tg->func == GX_TG_SRTG) {
        out[0] = chan_out[0].r / 255.0f;
        out[1] = chan_out[0].g / 255.0f;
        return;
    }
    f32 s, t, q = 1.0f;
    if (tg->func == GX_TG_MTX2x4 || tg->func == GX_TG_MTX3x4) {
        u32 id = GXW.vtx_desc[GX_VA_TEX0MTXIDX + coord] != GX_NONE ? v->texmtx[coord] : tg->mtx;
        const f32* m = matrix_rows(id);
        s = m[0] * src[0] + m[1] * src[1] + m[2] * src[2] + m[3] * src[3];
        t = m[4] * src[0] + m[5] * src[1] + m[6] * src[2] + m[7] * src[3];
        if (tg->func == GX_TG_MTX3x4) {
            q = m[8] * src[0] + m[9] * src[1] + m[10] * src[2] + m[11] * src[3];
        }
    } else {
        s = src[0];
        t = src[1];
    }
    if (tg->pt_mtx != GX_PTIDENTITY && tg->pt_mtx >= GX_PTTEXMTX0) {
        if (tg->normalize) {
            f32 len = sqrtf(s * s + t * t + q * q);
            if (len > 0) {
                s /= len;
                t /= len;
                q /= len;
            }
        }
        const f32* p = &GXW.pttex_mtx[((tg->pt_mtx - GX_PTTEXMTX0) / 3) % GX_PTTEX_MTX_COUNT][0][0];
        f32 s2 = p[0] * s + p[1] * t + p[2] * q + p[3];
        f32 t2 = p[4] * s + p[5] * t + p[6] * q + p[7];
        f32 q2 = p[8] * s + p[9] * t + p[10] * q + p[11];
        s = s2;
        t = t2;
        q = q2;
    }
    if (q != 1.0f && q != 0.0f) {
        s /= q;
        t /= q;
    }
    out[0] = s;
    out[1] = t;
}

/* ---- Vertices ---- */

typedef struct {
    PlatGpuVertex v;
    f32 wx, wy; /* window position (EFB pixels), for culling, lines, bbox */
    int front;  /* w > 0 */
    int bad;    /* a clip coordinate the PICA cannot take: NaN, infinite, or |x| >= 2^64 (float24 overflow) */
} Out;

/* gpufinite (temporary switch, default 1): CPU-path triangles with a vertex the PICA cannot take are not sent. The
 * GameCube draws nothing sensible for them; the PICA's clipper and rasterizer have no defined behaviour (a hang is
 * suspected, docs/archive/PORT_3DS_GPU_RULES.md). Removed after its console A/B: the winner stays as plain code. */
static int s_finite_on = -1;
static u32 s_nonfinite_tris, s_nonfinite_logged;
static inline int pica_bad(f32 x) {
    union {
        f32 f;
        u32 u;
    } c = {x};
    return ((c.u >> 23) & 0xFFu) >= 0xBFu;
}

static Out* s_out; /* 4096 + 8, heap (gx_bigmem.h) */
static void out_alloc(void) {
    if (s_out == NULL) {
        s_out = gx_big_alloc("gx transformed vertices", sizeof(Out) * (4096 + 8));
    }
    if (s_finite_on < 0) {
        s_finite_on = plat_switch_int("gpufinite", 1) != 0;
    }
}
static int s_dump; /* this frame's draws are logged (switch gxdump) */

int gx_draw_dumping(void) { return s_dump; }

/* The position part of transform(): eye position p, clip position, front test and window position. Shared by
 * the bounding box of shader-path draws (gxvshbbox), so the box comes out of the same arithmetic. */
static inline __attribute__((always_inline)) void xf_position(const GxVertex* v, Out* o, f32* p) {
    const f32(*m)[4] = GXW.pos_mtx[v->pnmtx % GX_POS_MTX_COUNT];
    for (int r = 0; r < 3; r++) {
        p[r] = m[r][0] * v->pos[0] + m[r][1] * v->pos[1] + m[r][2] * v->pos[2] + m[r][3];
    }
    f32 cx, cy, cz, cw;
    if (GXW.proj[0] == (f32)GX_PERSPECTIVE) {
        cx = GXW.proj[1] * p[0] + GXW.proj[2] * p[2];
        cy = GXW.proj[3] * p[1] + GXW.proj[4] * p[2];
        cz = GXW.proj[5] * p[2] + GXW.proj[6];
        cw = -p[2];
    } else {
        cx = GXW.proj[1] * p[0] + GXW.proj[2];
        cy = GXW.proj[3] * p[1] + GXW.proj[4];
        cz = GXW.proj[5] * p[2] + GXW.proj[6];
        cw = 1.0f;
    }
    o->v.pos[0] = cx;
    o->v.pos[1] = cy;
    o->v.pos[2] = cz;
    o->v.pos[3] = cw;
    o->front = cw > 0.0f;
    o->bad = pica_bad(cx) | pica_bad(cy) | pica_bad(cz) | pica_bad(cw);
    if (o->front) {
        /* the window position in the game's terms (bounding box, line widths, area tests): the game's projection
         * and viewport (wide resolution modes widen only proj and vp; proj_g == proj and vp_g == vp otherwise) */
        f32 gcx = cx;
        if (__builtin_expect(GXW.wide != 0, 0)) {
            gcx = GXW.proj_g[1] * p[0] + GXW.proj_g[2] * p[2]; /* GXW.wide: perspective */
        }
        o->wx = GXW.vp_g[0] + GXW.vp_g[2] * 0.5f * (1.0f + gcx / cw);
        o->wy = GXW.vp_g[1] + GXW.vp_g[3] * 0.5f * (1.0f - cy / cw);
    } else {
        o->wx = o->wy = 0;
    }
}

static void transform(const GxVertex* v, Out* o) {
    f32 p[3];
    xf_position(v, o, p);
    f32 n[3] = {0, 0, 1};
    /* the eye-space normal feeds only the lighting (texgen reads the vertex's own normal) */
    if (v->has_nrm && (!gx_opt_unlit || s_need_nrm)) {
        const f32(*nm)[3] = GXW.nrm_mtx[v->pnmtx % GX_POS_MTX_COUNT];
        for (int r = 0; r < 3; r++) {
            n[r] = nm[r][0] * v->nrm[0] + nm[r][1] * v->nrm[1] + nm[r][2] * v->nrm[2];
        }
        /* unit length, as Dolphin lights: a normal matrix with scale in it must not dim the model */
        f32 len2 = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
        if (len2 > 0.0f && len2 != 1.0f) {
            f32 inv = 1.0f / sqrtf(len2);
            n[0] *= inv;
            n[1] *= inv;
            n[2] *= inv;
        }
    }
    GXColor chan_out[2];
    int need_both = 0;
    if (gx_opt_unlit) {
        /* what channel_color gives with lighting off: the material colour,
         * from the vertex or the register, for colour and alpha apart */
        need_both = s_need_both;
        for (int k = 0; k < 1 + need_both; k++) {
            int ch = k == 0 ? s_color_chan : 1 - s_color_chan;
            if (k == 0 && !need_both && GXW.num_chans == 0) {
                break; /* the colour is not used */
            }
            if (s_unlit[ch]) {
                GXColor rgb = s_mat_vtx_rgb[ch] ? v->clr[ch] : GXW.mat[ch];
                rgb.a = s_mat_vtx_a[ch] ? v->clr[ch].a : GXW.mat[ch].a;
                chan_out[ch] = rgb;
            } else {
                chan_out[ch] = channel_color(ch, v, p, n);
            }
        }
    } else {
        for (int u = 0; u < s_units; u++) {
            u8 src = GXW.texgen[s_unit_coord[u]].src;
            if (GXW.texgen[s_unit_coord[u]].func == GX_TG_SRTG || src == GX_TG_COLOR0 || src == GX_TG_COLOR1) {
                need_both = 1;
            }
        }
        chan_out[s_color_chan] = channel_color(s_color_chan, v, p, n);
        if (need_both) {
            chan_out[1 - s_color_chan] = channel_color(1 - s_color_chan, v, p, n);
        }
    }
    const GXColor* c = &chan_out[s_color_chan];
    if (GXW.num_chans == 0) {
        o->v.color[0] = o->v.color[1] = o->v.color[2] = o->v.color[3] = 0;
    } else {
        o->v.color[0] = c->r;
        o->v.color[1] = c->g;
        o->v.color[2] = c->b;
        o->v.color[3] = c->a;
    }
    f32* tcs[3] = {o->v.tc0, o->v.tc1, o->v.tc2};
    for (int u = 0; u < 3; u++) {
        if (u < s_units) {
            texgen(s_unit_coord[u], v, chan_out, tcs[u]);
        } else {
            tcs[u][0] = tcs[u][1] = 0;
        }
    }
    if (s_fog_unit >= 0) {
        tcs[s_fog_unit][0] = s_fog_a * -p[2] + s_fog_b; /* the fog ramp's coordinate: p[2] is the eye z */
    }
}

/* The bounding box (GXReadBoundingBox) is made per draw: the window positions of the draw's vertices give a
 * box (BoxAcc, not clamped), and box_commit adds the part of it inside the scissor rectangle to the GX box.
 * On the GameCube only pixels that pass the scissor count, so a draw that lies outside it leaves the box as it
 * was (empty: 1023, 1023, 0, 0). Clamping each vertex to the EFB instead gave a draw right of the screen a
 * box on the last column (rsh_00_c: left = 638, and a 12 MB allocation from it). The box of a draw partly
 * inside is its vertices' box cut to the scissor: at least what the GameCube's pixels give. */
typedef struct {
    s32 x0, y0, x1, y1;
} BoxAcc;
#define BOX_ACC_EMPTY ((BoxAcc){0x7FFFFFFF, 0x7FFFFFFF, -0x7FFFFFFF - 1, -0x7FFFFFFF - 1})

static inline void acc_add(BoxAcc* a, const Out* o) {
    f32 fx = o->wx, fy = o->wy;
    if (!(fx > -1.0e6f)) fx = -1.0e6f; /* also NaN */
    if (fx > 1.0e6f) fx = 1.0e6f;
    if (!(fy > -1.0e6f)) fy = -1.0e6f;
    if (fy > 1.0e6f) fy = 1.0e6f;
    s32 x = (s32)fx, y = (s32)fy;
    if (x < a->x0) a->x0 = x;
    if (y < a->y0) a->y0 = y;
    if (x > a->x1) a->x1 = x;
    if (y > a->y1) a->y1 = y;
}

static void box_commit(u16* box, const BoxAcc* a) {
    if (a->x0 > a->x1) {
        return; /* no vertex in front of the eye */
    }
    /* the scissor rectangle as build_state makes it, inside the EFB; inclusive here */
    s32 sx0 = (s32)GXW.scissor[0] - GXW.scissor_off[0], sy0 = (s32)GXW.scissor[1] - GXW.scissor_off[1];
    s32 sx1 = sx0 + (s32)GXW.scissor[2] - 1, sy1 = sy0 + (s32)GXW.scissor[3] - 1;
    if (sx0 < 0) sx0 = 0;
    if (sy0 < 0) sy0 = 0;
    if (sx1 > GXW.efb_w - 1) sx1 = GXW.efb_w - 1;
    if (sy1 > GXW.efb_h - 1) sy1 = GXW.efb_h - 1;
    if (a->x1 < sx0 || a->x0 > sx1 || a->y1 < sy0 || a->y0 > sy1 || sx1 < sx0 || sy1 < sy0) {
        return; /* the draw is outside the scissor: no pixel of it counts */
    }
    s32 x0 = a->x0 < sx0 ? sx0 : a->x0, y0 = a->y0 < sy0 ? sy0 : a->y0;
    s32 x1 = a->x1 > sx1 ? sx1 : a->x1, y1 = a->y1 > sy1 ? sy1 : a->y1;
    if (x0 < box[0]) box[0] = (u16)x0;
    if (y0 < box[1]) box[1] = (u16)y0;
    if (x1 > box[2]) box[2] = (u16)x1;
    if (y1 > box[3]) box[3] = (u16)y1;
}

/* ---- Switch gxbbox: the box of a cached list on the shader path (PORT_3DS_60FPS.md, bounding box) ----
 * exact (default): every vertex through xf_position, as above.
 * cache: the list's box is kept with its cache entry beside the position matrix, projection, viewport and EFB
 *   size it was made under (the entry's own checks cover the list and array contents); the same inputs give
 *   the same box, so a repeat costs a compare.
 * hull: the list's vertices pruned once to a superset of its model-space convex hull vertices (Akl-Toussaint:
 *   a vertex strictly inside a tetrahedron of extreme vertices is not a hull vertex); the screen box of a
 *   convex set lies at its vertices while every vertex is in front of the eye (w > 0), so the box of the kept
 *   vertices is the box of all of them. Any kept vertex behind the eye: exact.
 * corners: the 8 corners of the model-space AABB, a box that can only be larger (for measurement only).
 * gxbbox_verify=1: the exact box is made beside it and compared at each read (the gxthreadstats bbox line). */
enum { BBX_EXACT, BBX_CACHE, BBX_HULL, BBX_CORNERS };
static int s_bbx_mode, s_bbx_verify;
void** gx_bbx_hint; /* set before gx_draw_vsh: the cache entry's box record */
static u16 s_bx_ref[4]; /* gxbbox_verify: the exact box since the clear */
static int s_bx_ref_on;
static struct {
    u32 draws[8], verts[8]; /* lists: exact, cache hit, cache miss, hull, hull fallback, corners, corners fallback;
                             * immediate-mode draws (always exact) */
    u32 list_verts_hull;    /* the lists' vertices on the hull path (the ratio's denominator) */
    u32 reads, mism, shrunk, grow_max, win_reads;
    u32 tot[8];
    u32 cpu_draws, cpu_verts; /* armed draws on the CPU path (their box costs nothing extra) */
    u64 extra_area;
    u32 hulls, hull_in, hull_out;
    u64 t, t_build;
} s_bx;
enum { BX_EXACT, BX_HIT, BX_MISS, BX_HULL, BX_HULL_FB, BX_CORN, BX_CORN_FB, BX_IMM };

typedef struct {
    f32 key[31];  /* position matrix, projection, viewport, EFB size, scissor the box was made under */
    u16 box[4];
    u8 key_ok, one_mtx, hull_done, pad;
    u32 nhull, nall;
    u32* hull;    /* vertex indices */
    f32 lo[3], hi[3];
} GxBbx;

void gx_bbx_free(void* p) {
    GxBbx* b = p;
    if (b != NULL) {
        free(b->hull);
        free(b);
    }
}

static void bbx_key(f32* k, u32 pn) {
    memcpy(k, GXW.pos_mtx[pn % GX_POS_MTX_COUNT], 12 * sizeof(f32));
    memcpy(k + 12, GXW.proj, 7 * sizeof(f32));
    memcpy(k + 19, GXW.vp, 4 * sizeof(f32));
    k[23] = GXW.efb_w;
    k[24] = GXW.efb_h;
    for (int i = 0; i < 4; i++) {
        k[25 + i] = (f32)GXW.scissor[i];
    }
    k[29] = (f32)GXW.scissor_off[0];
    k[30] = (f32)GXW.scissor_off[1];
}

static void bbx_exact(u16* box, const GxVertex* v, const GxDlcDraw* d, u32 nd, u32* nv) {
    Out o;
    f32 p[3];
    for (u32 i = 0; i < nd; i++) {
        BoxAcc a = BOX_ACC_EMPTY;
        for (u32 j = d[i].first; j < d[i].first + d[i].count; j++) {
            xf_position(&v[j], &o, p);
            if (o.front) {
                acc_add(&a, &o);
            }
        }
        box_commit(box, &a);
        *nv += d[i].count;
    }
}

static f32 orient(const f32* a, const f32* b, const f32* c, const f32* p) {
    f32 ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
    f32 vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
    f32 wx = p[0] - a[0], wy = p[1] - a[1], wz = p[2] - a[2];
    return ux * (vy * wz - vz * wy) - uy * (vx * wz - vz * wx) + uz * (vx * wy - vy * wx);
}

/* p strictly inside tetrahedron t (with a margin of 1/1000 of its volume per face) */
static int in_tet(const f32* const* t, f32 vol, const f32* p) {
    f32 m = vol * 1e-3f;
    for (int f = 0; f < 4; f++) {
        const f32* q[4] = {t[0], t[1], t[2], t[3]};
        q[f] = p;
        f32 s = orient(q[0], q[1], q[2], q[3]);
        if (vol > 0 ? s <= m : s >= m) {
            return 0;
        }
    }
    return 1;
}

/* The AABB and the hull candidates of a list's vertices (once per cache entry). */
static void bbx_build(GxBbx* b, const GxVertex* v, const GxDlcDraw* d, u32 nd) {
    u64 t0 = plat_ticks();
    b->hull_done = 1;
    b->one_mtx = 1;
    u32 n = 0;
    for (int k = 0; k < 3; k++) {
        b->lo[k] = 1e30f;
        b->hi[k] = -1e30f;
    }
    u8 pn = nd ? v[d[0].first].pnmtx : 0;
    for (u32 i = 0; i < nd; i++) {
        for (u32 j = d[i].first; j < d[i].first + d[i].count; j++) {
            if (v[j].pnmtx != pn) {
                b->one_mtx = 0;
            }
            for (int k = 0; k < 3; k++) {
                if (v[j].pos[k] < b->lo[k]) b->lo[k] = v[j].pos[k];
                if (v[j].pos[k] > b->hi[k]) b->hi[k] = v[j].pos[k];
            }
        }
        n += d[i].count;
    }
    b->nall = n;
    if (s_bbx_mode != BBX_HULL || !b->one_mtx || n == 0) {
        s_bx.t_build += plat_ticks() - t0;
        return;
    }
    /* extreme vertices in the 26 directions of a cube's faces, edges and corners */
    static const s8 dir[26][3] = {
        {1, 0, 0},  {-1, 0, 0}, {0, 1, 0},   {0, -1, 0}, {0, 0, 1},  {0, 0, -1}, {1, 1, 0},   {1, -1, 0},  {-1, 1, 0},
        {-1, -1, 0}, {1, 0, 1}, {1, 0, -1},  {-1, 0, 1}, {-1, 0, -1}, {0, 1, 1}, {0, 1, -1},  {0, -1, 1},  {0, -1, -1},
        {1, 1, 1},  {1, 1, -1}, {1, -1, 1},  {1, -1, -1}, {-1, 1, 1}, {-1, 1, -1}, {-1, -1, 1}, {-1, -1, -1}};
    u32 ext[26];
    f32 best[26];
    for (int k = 0; k < 26; k++) {
        best[k] = -1e30f;
        ext[k] = d[0].first;
    }
    for (u32 i = 0; i < nd; i++) {
        for (u32 j = d[i].first; j < d[i].first + d[i].count; j++) {
            const f32* p = v[j].pos;
            for (int k = 0; k < 26; k++) {
                f32 s = dir[k][0] * p[0] + dir[k][1] * p[1] + dir[k][2] * p[2];
                if (s > best[k]) {
                    best[k] = s;
                    ext[k] = j;
                }
            }
        }
    }
    f32 c[3] = {0, 0, 0};
    for (int k = 0; k < 26; k++) {
        for (int a = 0; a < 3; a++) {
            c[a] += v[ext[k]].pos[a] * (1.0f / 26);
        }
    }
    /* the 48 triangles of the direction sphere (per octant: axis, axis + one more, corner), each a
     * tetrahedron with the centroid; all of them lie inside the hull of the extreme vertices */
    const f32* tet[48][4];
    f32 vol[48];
    int nt = 0;
    for (int o = 0; o < 8; o++) {
        int sg[3] = {o & 1 ? -1 : 1, o & 2 ? -1 : 1, o & 4 ? -1 : 1};
        int corner = -1;
        for (int k = 18; k < 26; k++) {
            if (dir[k][0] == sg[0] && dir[k][1] == sg[1] && dir[k][2] == sg[2]) corner = k;
        }
        for (int a = 0; a < 3; a++) {
            for (int bb = 0; bb < 3; bb++) {
                if (a == bb) continue;
                s8 ax[3] = {0, 0, 0}, ed[3] = {0, 0, 0};
                ax[a] = (s8)sg[a];
                ed[a] = (s8)sg[a];
                ed[bb] = (s8)sg[bb];
                int ka = -1, ke = -1;
                for (int k = 0; k < 18; k++) {
                    if (!memcmp(dir[k], ax, 3)) ka = k;
                    if (!memcmp(dir[k], ed, 3)) ke = k;
                }
                tet[nt][0] = c;
                tet[nt][1] = v[ext[ka]].pos;
                tet[nt][2] = v[ext[ke]].pos;
                tet[nt][3] = v[ext[corner]].pos;
                vol[nt] = orient(tet[nt][0], tet[nt][1], tet[nt][2], tet[nt][3]);
                if (vol[nt] != 0.0f) nt++;
            }
        }
    }
    b->hull = malloc(n * sizeof(u32));
    if (b->hull == NULL) {
        b->hull_done = 2; /* exact */
        s_bx.t_build += plat_ticks() - t0;
        return;
    }
    u32 m = 0;
    for (u32 i = 0; i < nd; i++) {
        for (u32 j = d[i].first; j < d[i].first + d[i].count; j++) {
            int inside = 0;
            for (int t = 0; t < nt && !inside; t++) {
                inside = in_tet(tet[t], vol[t], v[j].pos);
            }
            if (!inside) {
                b->hull[m++] = j;
            }
        }
    }
    b->nhull = m;
    s_bx.hulls++;
    s_bx.hull_in += n;
    s_bx.hull_out += m;
    s_bx.t_build += plat_ticks() - t0;
}

/* The box of a cached list on the shader path, in mode gxbbox; 0: the caller makes it exactly. */
static GX_COLD int bbx_list(void** slot, const GxVertex* v, const GxDlcDraw* d, u32 nd) {
    if (s_bbx_mode == BBX_EXACT || slot == NULL || nd == 0) {
        return 0;
    }
    GxBbx* b = *slot;
    if (b == NULL) {
        b = calloc(1, sizeof(GxBbx));
        if (b == NULL) {
            return 0;
        }
        *slot = b;
    }
    if (!b->hull_done) {
        bbx_build(b, v, d, nd);
    }
    if (!b->one_mtx) {
        return 0;
    }
    u32 pn = v[d[0].first].pnmtx;
    u64 t0 = plat_ticks();
    u32 nv = 0;
    int path;
    if (s_bbx_mode == BBX_CACHE) {
        f32 k[31];
        bbx_key(k, pn);
        if (b->key_ok && memcmp(k, b->key, sizeof(k)) == 0) {
            path = BX_HIT;
        } else {
            b->box[0] = b->box[1] = 1023;
            b->box[2] = b->box[3] = 0;
            bbx_exact(b->box, v, d, nd, &nv);
            memcpy(b->key, k, sizeof(k));
            b->key_ok = 1;
            path = BX_MISS;
        }
        if (b->box[0] < gx.bbox[0]) gx.bbox[0] = b->box[0];
        if (b->box[1] < gx.bbox[1]) gx.bbox[1] = b->box[1];
        if (b->box[2] > gx.bbox[2]) gx.bbox[2] = b->box[2];
        if (b->box[3] > gx.bbox[3]) gx.bbox[3] = b->box[3];
    } else {
        u16 box[4] = {1023, 1023, 0, 0};
        Out o;
        f32 p[3];
        int behind = 0;
        BoxAcc acc = BOX_ACC_EMPTY; /* the list's box: the scissor is applied to the whole list here */
        if (s_bbx_mode == BBX_HULL && b->hull_done == 1) {
            for (u32 i = 0; i < b->nhull && !behind; i++) {
                xf_position(&v[b->hull[i]], &o, p);
                behind = !o.front;
                acc_add(&acc, &o);
            }
            nv = b->nhull;
            path = BX_HULL;
            s_bx.list_verts_hull += b->nall;
        } else if (s_bbx_mode == BBX_CORNERS) {
            GxVertex c = v[d[0].first];
            for (int k = 0; k < 8 && !behind; k++) {
                c.pos[0] = k & 1 ? b->hi[0] : b->lo[0];
                c.pos[1] = k & 2 ? b->hi[1] : b->lo[1];
                c.pos[2] = k & 4 ? b->hi[2] : b->lo[2];
                xf_position(&c, &o, p);
                behind = !o.front;
                acc_add(&acc, &o);
            }
            nv = 8;
            path = BX_CORN;
        } else {
            behind = 1;
            path = BX_HULL;
        }
        if (behind) {
            nv = 0;
            bbx_exact(box, v, d, nd, &nv);
            path = path == BX_HULL ? BX_HULL_FB : BX_CORN_FB;
        } else {
            box_commit(box, &acc);
        }
        if (box[0] < gx.bbox[0]) gx.bbox[0] = box[0];
        if (box[1] < gx.bbox[1]) gx.bbox[1] = box[1];
        if (box[2] > gx.bbox[2]) gx.bbox[2] = box[2];
        if (box[3] > gx.bbox[3]) gx.bbox[3] = box[3];
    }
    s_bx.t += plat_ticks() - t0;
    s_bx.draws[path]++;
    s_bx.verts[path] += nv;
    if (s_bx_ref_on) {
        u32 dummy = 0;
        bbx_exact(s_bx_ref, v, d, nd, &dummy);
    }
    return 1;
}

static void gx_bbx_init(void) {
    char m[16] = "";
    plat_switch_value("gxbbox", m, sizeof(m));
    s_bbx_mode = !strcmp(m, "cache")     ? BBX_CACHE
                 : !strcmp(m, "hull")    ? BBX_HULL
                 : !strcmp(m, "corners") ? BBX_CORNERS
                                         : BBX_EXACT;
    s_bbx_verify = plat_switch_int("gxbbox_verify", 0) != 0;
    if (s_bbx_mode != BBX_EXACT || s_bbx_verify) {
        PLOG_I("gxbbox %s%s", m, s_bbx_verify ? ", verify" : "");
    }
}

static u32 box_area(const u16* b) {
    return b[2] < b[0] || b[3] < b[1] ? 0 : (u32)(b[2] - b[0] + 1) * (b[3] - b[1] + 1);
}

/* gxbbox_verify: the box against the exact one, at a read */
static void bbx_compare(void) {
    s_bx.reads++;
    if (memcmp(s_bx_ref, gx.bbox, sizeof(s_bx_ref)) == 0) {
        return;
    }
    s_bx.mism++;
    s32 out = 0, in = 0;
    s32 g[4] = {s_bx_ref[0] - gx.bbox[0], s_bx_ref[1] - gx.bbox[1], gx.bbox[2] - s_bx_ref[2], gx.bbox[3] - s_bx_ref[3]};
    for (int k = 0; k < 4; k++) {
        if (g[k] > out) out = g[k];
        if (-g[k] > in) in = -g[k];
    }
    if (in > 0) {
        s_bx.shrunk++; /* smaller than the exact box: wrong */
        if (s_bx.shrunk <= 8) {
            PLOG_W("gxbbox verify: box %u,%u %u,%u smaller than the exact %u,%u %u,%u", gx.bbox[0], gx.bbox[1],
                   gx.bbox[2], gx.bbox[3], s_bx_ref[0], s_bx_ref[1], s_bx_ref[2], s_bx_ref[3]);
        }
    }
    if ((u32)out > s_bx.grow_max) {
        s_bx.grow_max = (u32)out;
    }
    u32 a = box_area(gx.bbox), r = box_area(s_bx_ref);
    s_bx.extra_area += a > r ? a - r : 0;
}

/* The gxthreadstats bbox line (game thread; the counters are the words side's, read without a lock: a stat).
 * Per frame: reads, armed lists and their vertices, the box's time; totals: paths, hull builds, verify. */
void gx_bbox_stats_log(u32 frames) {
    u32 armed = 0, nv = 0;
    for (int k = 0; k < 8; k++) {
        armed += s_bx.draws[k];
        nv += s_bx.verts[k];
    }
    if (frames == 0 || (armed == 0 && s_bx.win_reads == 0 && s_bx.cpu_draws == 0)) {
        return;
    }
    static const char* mode[4] = {"exact", "cache", "hull", "corners"};
    u32 f = frames;
    for (int k = 0; k < 8; k++) {
        s_bx.tot[k] += s_bx.draws[k];
    }
    PLOG_I("gxthread   bbox %s: per frame %lu.%02lu reads; shader path %lu.%02lu armed draws, %lu verts, %lu us; "
           "CPU path %lu.%02lu armed draws, %lu verts",
           mode[s_bbx_mode], (unsigned long)(s_bx.win_reads / f), (unsigned long)(s_bx.win_reads * 100 / f % 100),
           (unsigned long)(armed / f), (unsigned long)(armed * 100 / f % 100), (unsigned long)(nv / f),
           (unsigned long)(s_bx.t * 1000000u / PLAT_TICKS_PER_SEC / f), (unsigned long)(s_bx.cpu_draws / f),
           (unsigned long)(s_bx.cpu_draws * 100 / f % 100), (unsigned long)(s_bx.cpu_verts / f));
    PLOG_I("gxthread   bbox (total): lists exact %lu, cache hit %lu miss %lu, hull %lu fallback %lu, corners %lu "
           "fallback %lu; immediate %lu | hull kept %lu of %lu verts (%lu lists, %lu us)",
           (unsigned long)s_bx.tot[BX_EXACT], (unsigned long)s_bx.tot[BX_HIT], (unsigned long)s_bx.tot[BX_MISS],
           (unsigned long)s_bx.tot[BX_HULL], (unsigned long)s_bx.tot[BX_HULL_FB], (unsigned long)s_bx.tot[BX_CORN],
           (unsigned long)s_bx.tot[BX_CORN_FB], (unsigned long)s_bx.tot[BX_IMM], (unsigned long)s_bx.hull_out,
           (unsigned long)s_bx.hull_in, (unsigned long)s_bx.hulls,
           (unsigned long)(s_bx.t_build * 1000000u / PLAT_TICKS_PER_SEC));
    if (s_bbx_verify) {
        PLOG_I("gxthread   bbox verify (total): reads %lu, mismatches %lu, smaller %lu, grow max %lu px, extra area %lu px",
               (unsigned long)s_bx.reads, (unsigned long)s_bx.mism, (unsigned long)s_bx.shrunk,
               (unsigned long)s_bx.grow_max, (unsigned long)s_bx.extra_area);
    }
    memset(s_bx.draws, 0, sizeof(s_bx.draws));
    memset(s_bx.verts, 0, sizeof(s_bx.verts));
    s_bx.t = 0;
    s_bx.win_reads = 0;
    s_bx.cpu_draws = s_bx.cpu_verts = 0;
}

/* Switch gxvshbbox (default 1 since eki_00's row was found to be texel ties, accepted 2026-11-23). 1: a draw made while the bounding box is armed takes the shader path like any
 * other, and the box gets the window positions of its vertices from xf_position on the CPU (the arithmetic
 * transform() uses, so the box is the same); GXReadBoundingBox disarms it (every TTYD read follows its own
 * GXClearBoundingBox). 0: armed draws stay on the CPU path; the read disarms the box there too.
 * 2: as 1, plus the old box (every draw since the clear, through transform()) kept beside it and compared
 * at each read (`gxstats` bbox line, and a warning). */
int gx_opt_vshbbox = 1;
static u16 s_bref[4];
static int s_bref_on;
static u32 s_bbox_reads, s_bbox_mism;

void gx_bbox_clear(void) {
    gx_batch_flush(); /* draws from here on count for the box */
    gx.bbox[0] = 1023;
    gx.bbox[1] = 1023;
    gx.bbox[2] = 0;
    gx.bbox[3] = 0;
    gx_bbox_active = 1;
    memcpy(s_bref, gx.bbox, sizeof(s_bref));
    s_bref_on = gx_opt_vshbbox == 2;
    memcpy(s_bx_ref, gx.bbox, sizeof(s_bx_ref));
    s_bx_ref_on = s_bbx_verify;
}

void gx_bbox_read(u16* out) {
    memcpy(out, gx.bbox, sizeof(gx.bbox));
    s_bbox_reads++;
    s_bx.win_reads++;
    if (s_bx_ref_on) {
        bbx_compare();
    }
    if (s_bref_on && memcmp(s_bref, gx.bbox, sizeof(s_bref)) != 0) {
        if (s_bbox_mism++ < 8) {
            PLOG_W("gxvshbbox verify: box %u,%u %u,%u, the CPU path's %u,%u %u,%u", gx.bbox[0], gx.bbox[1], gx.bbox[2],
                   gx.bbox[3], s_bref[0], s_bref[1], s_bref[2], s_bref[3]);
        }
    }
    /* every TTYD read follows its own clear: disarm, in every mode (with gxvshbbox=0 only the draws between a
     * clear and its read stay on the CPU; before, the box stayed armed and every later draw did) */
    gx_bbox_active = 0;
}

void gx_bbox_counts(u32* reads, u32* mism) {
    *reads = s_bbox_reads;
    *mism = s_bbox_mism;
}

/* A CPU-path draw's box: its vertices as transform() gave them, committed once per draw. */
static void bbox_draw_out(const Out* o, u32 n) {
    if (!gx_bbox_active && !s_bref_on) {
        return;
    }
    BoxAcc a = BOX_ACC_EMPTY;
    for (u32 i = 0; i < n; i++) {
        if (o[i].front) {
            acc_add(&a, &o[i]);
        }
    }
    if (gx_bbox_active) {
        box_commit(gx.bbox, &a);
        if (s_bx_ref_on) {
            box_commit(s_bx_ref, &a);
        }
    }
    if (s_bref_on) {
        box_commit(s_bref, &a);
    }
}

/* The box of a draw the shader makes: positions only (gxvshbbox=1); with 2 also the old box through transform(). */
static inline int flkclip_on(void);
static u32 s_flkc_vdraws, s_flkc_vcross, s_flkc_vfar;
static void flkclip_shader_draw(const GxVertex* v, u32 n) { /* flkclip: per draw, not per triangle (the index order is the GPU's) */
    Out o;
    f32 p[3];
    u32 front = 0, back = 0, far = 0;
    f32 worst = 0.0f;
    for (u32 i = 0; i < n; i++) {
        xf_position(&v[i], &o, p);
        if (o.front) {
            f32 x = o.v.pos[0] / o.v.pos[3], y = o.v.pos[1] / o.v.pos[3];
            x = x < 0 ? -x : x;
            y = y < 0 ? -y : y;
            f32 m = x > y ? x : y;
            worst = m > worst ? m : worst;
            far += m > 8.0f;
            front++;
        } else {
            back++;
        }
    }
    s_flkc_vdraws++;
    s_flkc_vcross += front != 0 && back != 0;
    s_flkc_vfar += far != 0;
    if (far != 0 && front != 0 && back != 0) {
        static u32 s_logged;
        if (s_logged++ < 64) {
            PLOG_W("flkclip: frame %lu: shader-path draw of %lu vertices, %lu in front, %lu behind the eye, %lu front vertices "
                   "beyond 8 screens (worst %g); draws so far %lu, crossing %lu, far %lu",
                   (unsigned long)gx_perf_frame_no(), (unsigned long)n, (unsigned long)front, (unsigned long)back,
                   (unsigned long)far, (double)worst, (unsigned long)s_flkc_vdraws, (unsigned long)s_flkc_vcross,
                   (unsigned long)s_flkc_vfar);
        }
    }
}
static void bbox_shader_draw(const GxVertex* v, u32 n) {
    if (flkclip_on()) {
        flkclip_shader_draw(v, n);
    }
    if (!gx_bbox_active && !s_bref_on) {
        return;
    }
    u64 t0 = GX_PERF_T();
    Out o;
    f32 p[3];
    BoxAcc a = BOX_ACC_EMPTY, ar = BOX_ACC_EMPTY;
    for (u32 i = 0; i < n; i++) {
        xf_position(&v[i], &o, p);
        if (gx_bbox_active && o.front) {
            acc_add(&a, &o);
        }
        if (s_bref_on) {
            transform(&v[i], &o);
            if (o.front) {
                acc_add(&ar, &o);
            }
        }
    }
    if (gx_bbox_active) {
        box_commit(gx.bbox, &a);
        if (s_bx_ref_on) {
            box_commit(s_bx_ref, &a);
        }
    }
    if (s_bref_on) {
        box_commit(s_bref, &ar);
    }
    if (gx_perf_on > 0) {
        gx_perf.bbox_draws++;
        gx_perf.bbox_verts += n;
        gx_perf.t_bbox += plat_ticks() - t0;
    }
}

/* GX front faces are clockwise on screen (window y down). */
static int culled(const Out* a, const Out* b, const Out* c) {
    if (GXW.cull == GX_CULL_NONE) {
        return 0;
    }
    if (GXW.cull == GX_CULL_ALL) {
        return 1;
    }
    if (!a->front || !b->front || !c->front) {
        return 0; /* crosses the eye plane: let the GPU clip it */
    }
    f32 area = (b->wx - a->wx) * (c->wy - a->wy) - (c->wx - a->wx) * (b->wy - a->wy);
    int clockwise = area > 0; /* y down: positive is clockwise */
    return GXW.cull == GX_CULL_BACK ? !clockwise : clockwise;
}

static PlatGpuVertex* s_tri_out;
static u32 s_tri_n;

/* flkclip (temporary switch, Debug only, default 0): detector for the stray-triangle report. A triangle with a vertex
 * behind the eye (w <= 0) and one in front is clipped by the PICA, which has no guard band: the clipped corner can land
 * far outside the screen, past the rasteriser's coordinate range. Counts such triangles and the ones with a front vertex
 * at |x/w| or |y/w| above 8 screens; logs the first 4, every 256th and every far one (64 lines at most) with the game
 * frame, so the lines can be matched with a flkeye spike frame. Covers the CPU path and the shader-path draws that
 * come through bbox_shader_draw. Removed after its console run (a winner becomes a plain clip). */
static int s_flkclip = -1;
static u32 s_flkc_cross, s_flkc_far;
static void flkclip_check(const Out* a, const Out* b, const Out* c, const char* where) {
    const Out* t[3] = {a, b, c};
    int nf = a->front + b->front + c->front;
    int far = 0;
    f32 worst = 0.0f;
    for (int i = 0; i < 3; i++) {
        if (t[i]->front) {
            f32 w = t[i]->v.pos[3];
            f32 x = t[i]->v.pos[0] / w, y = t[i]->v.pos[1] / w;
            x = x < 0 ? -x : x;
            y = y < 0 ? -y : y;
            f32 m = x > y ? x : y;
            worst = m > worst ? m : worst;
            far |= m > 8.0f;
        }
    }
    int cross = nf != 0 && nf != 3;
    if (!cross && !far) {
        return;
    }
    u32 n = cross ? ++s_flkc_cross : s_flkc_cross;
    s_flkc_far += far != 0;
    if (n <= 4 || (n & 255u) == 0 || far) {
        static u32 s_logged;
        if (s_logged++ < 64) {
            PLOG_W("flkclip: frame %lu: %s: %s triangle, %d of 3 in front, worst |x/w| or |y/w| of a front vertex %g; w %g %g "
                   "%g (crossing so far %lu, far %lu)",
                   (unsigned long)gx_perf_frame_no(), where, cross ? "eye-plane-crossing" : "far", nf, (double)worst,
                   (double)a->v.pos[3], (double)b->v.pos[3], (double)c->v.pos[3], (unsigned long)s_flkc_cross,
                   (unsigned long)s_flkc_far);
        }
    }
}
static inline int flkclip_on(void) {
    if (__builtin_expect(s_flkclip < 0, 0)) {
        s_flkclip = plat_debug() && plat_switch_int("flkclip", 0) != 0;
    }
    return s_flkclip > 0;
}

static void tri(const Out* a, const Out* b, const Out* c) {
    if (culled(a, b, c)) {
        return;
    }
    if (flkclip_on()) {
        flkclip_check(a, b, c, "cpu path");
    }
    if ((a->bad | b->bad | c->bad) && s_finite_on) {
        if (s_nonfinite_logged++ == 0) {
            PLOG_W("gx: CPU-path triangle with a non-finite clip position (%g %g %g %g), not sent to the GPU "
                   "(game frame %lu; logged once)",
                   (double)(a->bad ? a->v.pos[0] : b->bad ? b->v.pos[0] : c->v.pos[0]),
                   (double)(a->bad ? a->v.pos[1] : b->bad ? b->v.pos[1] : c->v.pos[1]),
                   (double)(a->bad ? a->v.pos[2] : b->bad ? b->v.pos[2] : c->v.pos[2]),
                   (double)(a->bad ? a->v.pos[3] : b->bad ? b->v.pos[3] : c->v.pos[3]), (unsigned long)gx_perf_frame_no());
        }
        s_nonfinite_tris++;
        return;
    }
    s_tri_out[s_tri_n++] = a->v;
    s_tri_out[s_tri_n++] = b->v;
    s_tri_out[s_tri_n++] = c->v;
}

/* A screen-space quad for a line from a to b, `width` EFB pixels wide. */
static void line(const Out* a, const Out* b, f32 width) {
    if (!a->front || !b->front) {
        return;
    }
    f32 dx = b->wx - a->wx, dy = b->wy - a->wy;
    f32 len = sqrtf(dx * dx + dy * dy);
    if (len <= 0) {
        return;
    }
    f32 nx = -dy / len * width * 0.5f, ny = dx / len * width * 0.5f;
    Out q[4] = {*a, *a, *b, *b};
    f32 off[4][2] = {{nx, ny}, {-nx, -ny}, {-nx, -ny}, {nx, ny}};
    for (int i = 0; i < 4; i++) {
        f32 w = q[i].v.pos[3];
        q[i].v.pos[0] += off[i][0] * 2.0f / GXW.vp[2] * w;
        q[i].v.pos[1] -= off[i][1] * 2.0f / GXW.vp[3] * w;
    }
    s_tri_out[s_tri_n++] = q[0].v;
    s_tri_out[s_tri_n++] = q[1].v;
    s_tri_out[s_tri_n++] = q[2].v;
    s_tri_out[s_tri_n++] = q[0].v;
    s_tri_out[s_tri_n++] = q[2].v;
    s_tri_out[s_tri_n++] = q[3].v;
}

/* switch gxstats: which GX features the draw's vertices use */
static void perf_draw(u8 prim, const GxVertex* v, u32 n) {
    GxPerf* p = &gx_perf;
    p->xf_draws++;
    p->xf_verts += n;
    static const u8 prim_slot[8] = {0, 0, 1, 2, 3, 4, 5, 6}; /* (prim - 0x80) >> 3 */
    p->v_prim[prim_slot[((prim - 0x80) >> 3) & 7]] += n;
    if (GXW.vtx_desc[GX_VA_PNMTXIDX] != GX_NONE) {
        p->v_pnmtxidx += n;
        u32 seen = 0;
        for (u32 i = 0; i < n; i++) {
            seen |= 1u << (v[i].pnmtx % GX_POS_MTX_COUNT);
        }
        u32 k = (u32)__builtin_popcount(seen);
        if (k > p->max_pnmtx_in_draw) {
            p->max_pnmtx_in_draw = k;
        }
    }
    for (int t = 0; t < 8; t++) {
        if (GXW.vtx_desc[GX_VA_TEX0MTXIDX + t] != GX_NONE) {
            p->v_texmtxidx += n;
            break;
        }
    }
    if (v[0].has_nrm) {
        p->v_nrm += n;
    }
    int need_both = 0;
    for (int u = 0; u < s_units; u++) {
        const typeof(GXW.texgen[0])* tg = &GXW.texgen[s_unit_coord[u]];
        if (tg->func == GX_TG_SRTG || tg->src == GX_TG_COLOR0 || tg->src == GX_TG_COLOR1) {
            need_both = 1;
        }
        if (tg->func == GX_TG_MTX2x4) {
            p->v_tg_2x4 += n;
        } else if (tg->func == GX_TG_MTX3x4) {
            p->v_tg_3x4 += n;
        } else {
            p->v_tg_other += n;
        }
        if (tg->src == GX_TG_POS) {
            p->v_tg_pos += n;
        } else if (tg->src == GX_TG_NRM) {
            p->v_tg_nrm += n;
        } else if (tg->src >= GX_TG_TEX0 && tg->src <= GX_TG_TEX7) {
            p->v_tg_tex += n;
        } else if (tg->src == GX_TG_COLOR0 || tg->src == GX_TG_COLOR1) {
            p->v_tg_color += n;
        }
        if (tg->pt_mtx != GX_PTIDENTITY && tg->pt_mtx >= GX_PTTEXMTX0) {
            p->v_tg_post += n;
            if (tg->normalize) {
                p->v_tg_normalize += n;
            }
        }
    }
    if (need_both) {
        p->v_second_chan += n;
    }
    int lit = 0;
    for (int k = 0; k < (need_both ? 2 : 1); k++) {
        int ch = k == 0 ? s_color_chan : 1 - s_color_chan;
        for (int part = 0; part < 2; part++) {
            const typeof(GXW.chan[0])* c = &GXW.chan[ch + part * 2];
            if (!c->enable) {
                continue;
            }
            lit = 1;
            u32 lights = (u32)__builtin_popcount(c->light_mask & 0xFF);
            p->v_light_evals += n * lights * (part == 0 ? 3 : 1);
            if (lights && c->attn_fn == GX_AF_SPOT) {
                p->v_spot += n;
            } else if (lights && c->attn_fn == GX_AF_SPEC) {
                p->v_spec += n;
            }
            if (c->mat_src == GX_SRC_VTX || c->amb_src == GX_SRC_VTX) {
                p->v_vtx_src += n;
            }
        }
    }
    if (lit) {
        p->v_lit += n;
    } else {
        p->v_unlit += n;
    }
}

/* The PICA state for the GX state in force (rebuilt when the version changed). */
static u32 s_vsh_dirty = GXD_ALL; /* the classes the uniform block has not seen yet */

static inline __attribute__((always_inline)) void ensure_state_body(void);
static __attribute__((noinline)) void ensure_state(void) {
    gx_split_direct(__builtin_return_address(0)); /* gxsplit: a draw boundary outside an event */
    if (__builtin_expect(gx_split_dbg != 0, 0)) {
        u32 d = GXWD & GXD_STATE;
        if (gx_split_dbg & 2) {
            gx_sc.ens++;
            if (d != 0) {
                gx_sc.ens_dirty++;
                gx_split_note_dirty(d);
            }
        }
        if (gx_split_dbg & 1) { /* ablate=gxwords: the dirty bits are read and cleared, the PICA state is not built */
            s_vsh_dirty |= d;
            GXWD &= ~GXD_STATE;
            return;
        }
    }
    const int bp = gx_bp_push((GXWD & GXD_STATE) != 0 ? GBP_ENS : GBP_ENS0);
    ensure_state_body();
    gx_bp_pop(bp);
}

static inline __attribute__((always_inline)) void ensure_state_body(void) {
    u32 d = GXWD & GXD_STATE;
    if (gx_opt_dirty == 2 && (GXW.version != s_built_version || d != 0)) {
        /* where a full rebuild would run: the kept state must be the full build's */
        if (d != 0) {
            build_dirty(d);
        }
        GXWD &= ~GXD_STATE;
        s_vsh_dirty |= d;
        s_built_version = GXW.version;
        verify_dirty(d);
        return;
    }
    if (d == 0) {
        return;
    }
    u64 t0 = GX_PERF_T();
    build_dirty(d);
    GXWD &= ~GXD_STATE;
    s_vsh_dirty |= d;
    if (gx_perf_on > 0) {
        gx_perf.builds++;
        gx_perf.t_state += plat_ticks() - t0;
    }
}

static int empty_target(void) {
    if (__builtin_expect(gx_split_dbg & 1, 0)) {
        return GXW.vp[2] == 0.0f || GXW.vp[3] == 0.0f; /* gxwords: s_state is not built */
    }
    /* empty scissor or viewport: the PICA200 hangs on them */
    return s_state.scissor_x1 <= s_state.scissor_x0 || s_state.scissor_y1 <= s_state.scissor_y0 || GXW.vp[2] == 0.0f ||
           GXW.vp[3] == 0.0f;
}

/* ---- nmap stage 1b: class records (docs/archive/PORT_3DS_NATIVE_RENDER.md, port3ds/game/gx/gx_ret.c) ----
 * A record is everything build_one leaves behind for one GX state: the kept PICA state (s_state without the fog LUT),
 * the three class ids and the TEV table bookkeeping, the texture units and the transform's flags. Taken once after a
 * build (gx_cls_capture), kept in a pool where equal records are one, and put in force again without looking at the
 * GX state (gx_cls_install): the ids go to the back end, which compares only them. Records name table entries and
 * ids: a cleared table ends them all (gx_cls_epoch). Texture handles come from the texture tier's lookups: a record's
 * units are looked up again once per frame (the tier's own once-per-frame check) and after the tier freed a handle;
 * a different handle refuses the record. */
#define CLS_ST_A offsetof(PlatGpuState, fog_lut_id)
#define CLS_ST_B (sizeof(PlatGpuState) - offsetof(PlatGpuState, scissor_x0))
struct GxClsRec {
    u32 hash, tex_gen, tex_frame, pad; /* not content */
    u32 ids[3];
    s32 tev_e;
    u32 tevb_k[2];
    int tevb_valid;
    int units, fog_unit, color_chan, need_both, need_nrm;
    u32 fog_tex;
    f32 fog_a, fog_b;
    int ucoord[3], umap[3], uom[GX_MAX_TEXMAP], uos[GX_MAX_TEV];
    u8 unlit[2], mrgb[2], ma[2], pad2[2];
    u32 lut_id; /* the fog LUT's id when fog_enable */
    u8 st_a[(CLS_ST_A + 3) & ~3u];
    u8 st_b[(CLS_ST_B + 3) & ~3u];
};
#define CLS_FROM offsetof(GxClsRec, ids)
#define CLS_WORDS ((sizeof(GxClsRec) - CLS_FROM) / 4)
_Static_assert(sizeof(GxClsRec) % 4 == 0 && CLS_FROM % 4 == 0, "record words");
#define CLS_POOL_MAX 512u
#define CLS_CHUNK 64u
static GxClsRec* s_cls_chunk[CLS_POOL_MAX / CLS_CHUNK];
static u32* s_cls_slot; /* 2 words per slot: hash, record index + 1 */
static u32 s_cls_n, s_cls_pool_epoch;
static GxClsRec* s_cls_cur; /* the record in force (NULL: a build after it) */
static u32 s_cls_cur_bs;    /* gx_build_serial when it was put in force */
GxClsStats gx_cls_st;

int gx_cls_on(void) { return gx_opt_one && gx_opt_dirty == 1 && gx_opt_fogcache; }

static inline GxClsRec* cls_at(u32 i) { return &s_cls_chunk[i / CLS_CHUNK][i % CLS_CHUNK]; }

/* the record of what is in force now, into r (content only) */
static void cls_fill(GxClsRec* r) {
    memset(r, 0, sizeof(*r));
    memcpy(r->ids, s_one_ids, sizeof(r->ids));
    r->tev_e = s_one_tev_e;
    r->tevb_k[0] = s_one_tevb_k[0];
    r->tevb_k[1] = s_one_tevb_k[1];
    r->tevb_valid = s_one_tevb_valid;
    r->units = s_units;
    r->fog_unit = s_fog_unit;
    r->color_chan = s_color_chan;
    r->need_both = s_need_both;
    r->need_nrm = s_need_nrm;
    r->fog_tex = s_fog_tex;
    r->fog_a = s_fog_a;
    r->fog_b = s_fog_b;
    memcpy(r->ucoord, s_unit_coord, sizeof(r->ucoord));
    memcpy(r->umap, s_unit_map, sizeof(r->umap));
    memcpy(r->uom, gx_unit_of_map, sizeof(r->uom));
    memcpy(r->uos, gx_unit_of_stage, sizeof(r->uos));
    memcpy(r->unlit, s_unlit, 2);
    memcpy(r->mrgb, s_mat_vtx_rgb, 2);
    memcpy(r->ma, s_mat_vtx_a, 2);
    r->lut_id = s_state.fog_enable ? s_state.fog_lut_id : 0;
    memcpy(r->st_a, &s_state, CLS_ST_A);
    memcpy(r->st_b, &s_state.scissor_x0, CLS_ST_B);
}

static void cls_pool_clear(void) {
    memset(s_cls_slot, 0, CLS_POOL_MAX * 2 * 2 * 4);
    s_cls_n = 0;
    s_cls_cur = NULL;
    gx_cls_st.pool_resets++;
}

/* After ensure_state built the state of the draw: its record (equal records are one); NULL without memory. */
GxClsRec* gx_cls_capture(void) {
    if (s_cls_slot == NULL) {
        s_cls_slot = calloc(CLS_POOL_MAX * 2 * 2, 4);
        if (s_cls_slot == NULL) {
            return NULL;
        }
    }
    if (s_cls_pool_epoch != gx_cls_epoch) { /* records of an older epoch name cleared entries */
        cls_pool_clear();
        s_cls_pool_epoch = gx_cls_epoch;
    }
    static GxClsRec t;
    cls_fill(&t);
    const u32* tw = (const u32*)((const u8*)&t + CLS_FROM);
    u32 h = gxrc_hash(tw, CLS_WORDS);
    const u32 mask = CLS_POOL_MAX * 2 - 1;
    u32 i = h & mask;
    for (;; i = (i + 1) & mask) {
        u32* s = s_cls_slot + 2 * i;
        if (s[1] == 0) {
            break;
        }
        GxClsRec* r = cls_at(s[1] - 1);
        if (s[0] == h && memcmp((const u8*)r + CLS_FROM, tw, CLS_WORDS * 4) == 0) {
            gx_cls_st.shared++;
            s_cls_cur = r;
            s_cls_cur_bs = gx_build_serial;
            return r;
        }
    }
    if (s_cls_n >= CLS_POOL_MAX) {
        gx_cls_epoch++; /* full: every record ends; this one starts the next epoch */
        cls_pool_clear();
        s_cls_pool_epoch = gx_cls_epoch;
        i = h & mask;
    }
    if (s_cls_chunk[s_cls_n / CLS_CHUNK] == NULL) {
        s_cls_chunk[s_cls_n / CLS_CHUNK] = malloc(CLS_CHUNK * sizeof(GxClsRec));
        if (s_cls_chunk[s_cls_n / CLS_CHUNK] == NULL) {
            return NULL;
        }
    }
    u32 n = s_cls_n++;
    GxClsRec* r = cls_at(n);
    *r = t;
    r->hash = h;
    r->tex_gen = gx_tex_lookup_gen();
    r->tex_frame = gx_tex_frame_no();
    s_cls_slot[2 * i] = h;
    s_cls_slot[2 * i + 1] = n + 1;
    s_cls_cur = r;
    s_cls_cur_bs = gx_build_serial;
    gx_cls_st.captured++;
    return r;
}

/* The texture units of r looked up again (once per frame per record, and after the tier freed a handle). */
static int cls_tex_ok(GxClsRec* r) {
    u32 g = gx_tex_lookup_gen(), f = gx_tex_frame_no();
    if (__builtin_expect(r->tex_gen == g && r->tex_frame == f, 1)) {
        return 1;
    }
    PlatGpuTexUnit tu[3];
    memset(tu, 0, sizeof(tu));
    tex_units_from(tu, r->units, r->umap, r->ucoord, r->fog_unit, r->fog_tex);
    gx_cls_st.texchecks++;
    if (memcmp(tu, r->st_a + offsetof(PlatGpuState, tex), sizeof(tu)) != 0) {
        gx_cls_st.texbad++;
        return 0;
    }
    r->tex_gen = g;
    r->tex_frame = f;
    return 1;
}

/* Puts r in force for the GX state in force (the caller's key says it is r's): 0 refused (texture handles moved, the
 * fog LUT of r is gone); the caller then builds. */
int gx_cls_install(GxClsRec* r) {
    if (!cls_tex_ok(r)) {
        return 0;
    }
    if (r == s_cls_cur && s_cls_cur_bs == gx_build_serial) {
        /* in force already: nothing since needs building; the uniform block still sees the classes that changed (a
         * light object, a channel colour), as ensure_state passes them on */
        s_vsh_dirty |= GXWD & GXD_STATE;
        GXWD &= ~GXD_STATE;
        gx_cls_st.same++;
        return 1;
    }
    PlatGpuState* st = &s_state;
    gx_batch_flush(); /* an open batch's draws come before the state changes (as bat_open closes it first) */
    if (r->lut_id != 0 && r->lut_id != st->fog_lut_id) {
        if (!s_fog.valid || r->lut_id != s_fog.id) {
            gx_cls_st.lutgone++;
            return 0;
        }
        memcpy(st->fog_lut, s_fog.lut, sizeof(s_fog.lut));
        st->fog_lut_id = s_fog.id;
    } else if (r->st_a[offsetof(PlatGpuState, fog_enable)] && r->lut_id == 0) {
        return 0; /* fog without a LUT id (gxfogcache off) */
    }
    memcpy(st, r->st_a, CLS_ST_A);
    memcpy(&st->scissor_x0, r->st_b, CLS_ST_B);
    memcpy(s_one_ids, r->ids, sizeof(s_one_ids));
    s_one_tev_e = r->tev_e;
    s_one_tevb_k[0] = r->tevb_k[0];
    s_one_tevb_k[1] = r->tevb_k[1];
    s_one_tevb_valid = r->tevb_valid;
    s_units = r->units;
    s_fog_unit = r->fog_unit;
    s_color_chan = r->color_chan;
    s_need_both = r->need_both;
    s_need_nrm = r->need_nrm;
    s_fog_tex = r->fog_tex;
    s_fog_a = r->fog_a;
    s_fog_b = r->fog_b;
    memcpy(s_unit_coord, r->ucoord, sizeof(r->ucoord));
    memcpy(s_unit_map, r->umap, sizeof(r->umap));
    memcpy(gx_unit_of_map, r->uom, sizeof(r->uom));
    memcpy(gx_unit_of_stage, r->uos, sizeof(r->uos));
    memcpy(s_unlit, r->unlit, 2);
    memcpy(s_mat_vtx_rgb, r->mrgb, 2);
    memcpy(s_mat_vtx_a, r->ma, 2);
    plat_gpu_set_state_one(st, PLAT_GPU_R_TEV | PLAT_GPU_R_TEX | PLAT_GPU_R_PIX | PLAT_GPU_R_SCI, s_one_ids);
    GXWD &= ~GXD_STATE;
    s_vsh_dirty |= GXD_STATE; /* the uniform block looks at the classes again (as after a build) */
    s_cls_cur = r;
    s_cls_cur_bs = gx_build_serial;
    gx_cls_st.installed++;
    return 1;
}

void gx_cls_build(void) {
    gx_batch_flush(); /* an open batch's draws come before the state changes (as bat_open closes it first) */
    ensure_state();
}

/* nmap=2: the state in force (a record put in force, or a capture) against a full build from the GX state, which
 * stays in force. The build is not counted as one for the context (it changes no GX state). Returns a bit set:
 * 1 TEV, 2 TEX, 4 PIX block differs, 8 kept PICA state, 16 units or transform flags; *ncmp the blocks compared. */
u32 gx_cls_verify(u32* ncmp, u32* where) {
    static GxClsRec a, b;
    cls_fill(&a);
    u32 bs = gx_build_serial;
    gx_batch_flush();
    GXWD |= GXD_STATE;
    ensure_state();
    gx_build_serial = bs;
    s_cls_cur = NULL;
    cls_fill(&b);
    u32 bad = 0;
    *ncmp = 0;
    *where = 0;
    for (int c = 0; c < 3; c++) {
        u32 wa[64], wb[64];
        u32 na = plat_gpu_one_words(c, a.ids[c], wa), nb = plat_gpu_one_words(c, b.ids[c], wb);
        if (na == 0 || nb == 0) {
            continue; /* an id without a block (direct encode, texture epoch moved): not compared */
        }
        (*ncmp)++;
        if (na != nb || memcmp(wa, wb, na * 4) != 0) {
            bad |= 1u << c;
            u32 k = 0;
            while (k < na && k < nb && wa[k] == wb[k]) {
                k++;
            }
            *where = (u32)c << 16 | k;
        }
    }
    if (memcmp(a.st_a, b.st_a, sizeof(a.st_a)) != 0 || memcmp(a.st_b, b.st_b, sizeof(a.st_b)) != 0 ||
        a.lut_id != b.lut_id) {
        bad |= 8;
    }
    if (memcmp(&a.units, &b.units, offsetof(GxClsRec, lut_id) - offsetof(GxClsRec, units)) != 0) {
        bad |= 16;
    }
    return bad;
}

/* ---- Shader path (switch gxvsh): what the state lets the PICA do, and its uniforms ---- */

static u32 s_vsh_ver = ~0u, s_vsh_xfv = ~0u, s_vsh_pn = ~0u;
static u32 s_vsh_reasons;     /* why the state keeps draws on the CPU (GXV_R_*), 0 if it does not */
static u8 s_vsh_unit_attr[3]; /* GX texture coordinate attribute each PICA unit's texgen reads, 0xFF none */
static PlatGpuVshConst s_vsh_const;
/* The block's id: a new one only when a rebuild changed the block (so the
 * back end compares ids, not 160 bytes, per draw; and equal rebuilds after a
 * setter call keep the draws merging). */
static u32 s_vsh_const_id;
/* nmapfast: the parts of the block (PLAT_VSH_R_*) a new id changed, by id, so a draw can tell the back end which rows of
 * the block last sent may differ (gx_draw_batch_begin) */
static u8 s_vsh_cmask[64];
static void vsh_const_new(u32 mask) {
    if (++s_vsh_const_id == 0) {
        s_vsh_const_id = 1;
    }
    s_vsh_cmask[s_vsh_const_id & 63u] = (u8)(mask & PLAT_VSH_R_ALL);
}
/* switch gxvshlit (default 1): colour channel 0 lit by GX lights in the shader (map materials: diffuse clamp or sign,
 * spot or no attenuation, ambient from the register, alpha unlit); 0 keeps lit draws on the CPU */
int gx_opt_vshlit = 1;
/* switch gxvshtg (default 1): texgen from the position or the normal, and MTX3x4, in the shader */
int gx_opt_vshtg = 1;
static int s_vsh_lit;
static PlatGpuVshLight s_vsh_light;
static u32 s_vsh_light_id;

/* switches gxvshlit2, gxvshpost, gxvshpal (default 0; 2: also the per-vertex check vsh_emu, below):
 * gxvshlit2: besides gxvshlit's case, colour channel 1, lit alpha (with the colour's lights and functions when both
 *   are lit), ambient from the vertex (channel 0) and specular attenuation in the shader;
 * gxvshpost: post-transform texture matrices (texgen()'s normalise, rows and divide) in the shader;
 * gxvshpal: per-vertex position matrices (PNMTXIDX) of unlit immediate draws and decoded lists in the shader: the
 *   rows of matrices 0-9 as uniforms over the light block, the index in the ring's normal slot. */
int gx_opt_vshlit2, gx_opt_vshpost, gx_opt_vshpal;

/* Whether the lit colour channel `ch` can be lit in the shader; fills the light block. */
static int vsh_light_block(int ch, PlatGpuVshLight* L) {
    const typeof(GXW.chan[0])* c = &GXW.chan[ch];
    const typeof(GXW.chan[0])* ca = &GXW.chan[ch + 2];
    int lit_c = c->enable != 0, lit_a = ca->enable != 0;
    if (!gx_opt_vshlit) {
        return 0;
    }
    if (!gx_opt_vshlit2) {
        if (ch != 0 || !lit_c || lit_a || c->amb_src != GX_SRC_REG ||
            (c->attn_fn != GX_AF_NONE && c->attn_fn != GX_AF_SPOT)) {
            return 0;
        }
    } else {
        /* one light loop: colour and alpha lit together need the same lights and functions */
        if (lit_c && lit_a &&
            (c->light_mask != ca->light_mask || c->diff_fn != ca->diff_fn || c->attn_fn != ca->attn_fn)) {
            return 0;
        }
        /* the stream carries colour 0 only */
        if (ch == 1 && ((lit_c && c->amb_src == GX_SRC_VTX) || (lit_a && ca->amb_src == GX_SRC_VTX))) {
            return 0;
        }
    }
    const typeof(GXW.chan[0])* f = lit_c ? c : ca; /* the lights and functions */
    if ((f->diff_fn != GX_DF_NONE && f->diff_fn != GX_DF_CLAMP && f->diff_fn != GX_DF_SIGN) ||
        (f->attn_fn != GX_AF_NONE && f->attn_fn != GX_AF_SPOT && f->attn_fn != GX_AF_SPEC)) {
        return 0;
    }
    memset(L, 0, sizeof(*L));
    const f32(*m)[4] = GXW.pos_mtx[GXW.cur_pnmtx % GX_POS_MTX_COUNT];
    memcpy(L->eye, m, sizeof(L->eye));
    int has_nrm = GXW.vtx_desc[GX_VA_NRM] != GX_NONE || GXW.vtx_desc[GX_VA_NBT] != GX_NONE;
    for (int r = 0; r < 3; r++) {
        for (int k = 0; k < 3; k++) {
            /* transform() leaves a vertex without a normal at (0, 0, 1), untransformed */
            L->nrm[r][k] = has_nrm ? GXW.nrm_mtx[GXW.cur_pnmtx % GX_POS_MTX_COUNT][r][k] : (r == k ? 1.0f : 0.0f);
        }
    }
    if (lit_c) {
        for (int k = 0; k < 3; k++) {
            if (c->amb_src == GX_SRC_VTX) {
                L->ambmix[k] = 1.0f;
            } else {
                L->amb[k] = (f32)(&GXW.amb[ch].r)[k];
            }
        }
    }
    if (lit_a) {
        if (ca->amb_src == GX_SRC_VTX) {
            L->ambmix[3] = 1.0f;
        } else {
            L->amb[3] = (f32)GXW.amb[ch].a;
        }
    }
    L->dmode[0] = f->diff_fn == GX_DF_CLAMP ? 0.0f : -1e15f;
    L->dmode[1] = f->diff_fn == GX_DF_NONE ? 0.0f : 1.0f;
    L->dmode[2] = f->diff_fn == GX_DF_NONE ? 1.0f : 0.0f;
    L->amode[0] = f->attn_fn != GX_AF_NONE ? 1.0f : 0.0f;
    L->amode[1] = f->attn_fn != GX_AF_NONE ? 0.0f : 1.0f;
    L->lsel[0] = f->attn_fn == GX_AF_SPEC ? 1.0f : 0.0f;
    L->lsel[1] = lit_c ? 1.0f : 0.0f;
    L->lsel[2] = lit_a ? 1.0f : 0.0f;
    u32 n = 0;
    for (int l = 0; l < GX_MAX_LIGHT; l++) {
        if (!(f->light_mask & (1u << l))) {
            continue;
        }
        const GxLightObj* lt = &GXW.light[l];
        for (int k = 0; k < 3; k++) {
            L->light[n].pos[k] = lt->pos[k];
            L->light[n].dir[k] = lt->dir[k];
            L->light[n].a[k] = lt->a[k];
            L->light[n].k[k] = lt->k[k];
        }
        L->light[n].color[0] = lt->color.r;
        L->light[n].color[1] = lt->color.g;
        L->light[n].color[2] = lt->color.b;
        L->light[n].color[3] = lit_a ? (f32)lt->color.a : 0.0f;
        n++;
    }
    if (n == 0) {
        /* the shader's loop runs once: a light that adds nothing (colour 0, far away, k0 = 1) */
        L->light[0].pos[2] = 1e6f;
        L->light[0].k[0] = 1.0f;
    }
    L->count = n;
    return 1;
}

/* The identity post-transform rows (gxvshpost off, or a unit without one). */
static void vsh_post_identity(PlatGpuVshConst* c) {
    memset(c->post, 0, sizeof(c->post));
    memset(c->postf, 0, sizeof(c->postf));
    for (int i = 0; i < 9; i++) {
        c->post[i][i % 3] = 1.0f;
    }
}

/* Unit u's post-transform matrix (gxvshpost), as texgen() applies it: normalise (s, t, q), the rows on
 * (s, t, q, 1), the divide by the new q; else the reason. */
static void vsh_unit_post(PlatGpuVshConst* c, int u, const typeof(GXW.texgen[0])* tg, int proj, u32* why) {
    if (tg->pt_mtx == GX_PTIDENTITY || tg->pt_mtx < GX_PTTEXMTX0) {
        return;
    }
    const f32* p = &GXW.pttex_mtx[((tg->pt_mtx - GX_PTTEXMTX0) / 3) % GX_PTTEX_MTX_COUNT][0][0];
    /* the new q is 1 exactly (no divide) when the first stage gives q = 1, nothing is normalised and the q row is
     * (0, 0, 1, 0) (a 2x4 post matrix) */
    int q1 = !proj && !tg->normalize && p[8] == 0.0f && p[9] == 0.0f && p[10] == 1.0f && p[11] == 0.0f;
    if (!gx_opt_vshpost || (u == 0 && !proj && !q1)) {
        *why |= GXV_R_TGPOST; /* unit 0 divides per pixel, which needs its projective lookup (MTX3x4) */
        return;
    }
    memcpy(c->post[3 * u], p, 48);
    c->postf[u] = tg->normalize ? 1.0f : 0.0f;
    c->postf[3] = 1.0f;
    if (!q1) {
        c->tgsrc[u][3] = 1.0f;
    }
}

/* The fog ramp's unit on the shader path: s = a * z_eye + b is a row of the position matrix applied to the position
 * (tgsrc x = 1: the unit's source is the object position), t = 0, no divide. */
static void vsh_fog_unit(PlatGpuVshConst* c) {
    const f32(*m)[4] = GXW.pos_mtx[GXW.cur_pnmtx % GX_POS_MTX_COUNT];
    int u = s_fog_unit;
    for (int j = 0; j < 4; j++) {
        c->tex[3 * u][j] = -s_fog_a * m[2][j] + (j == 3 ? s_fog_b : 0.0f);
    }
    c->tgsrc[u][0] = 1.0f;
}

static void vsh_part_clip(PlatGpuVshConst* c);
static void vsh_prepare(void) {
    u32 why = 0;
    s_vsh_lit = 0;
    PlatGpuVshConst cb;
    PlatGpuVshConst* c = &cb;
    memset(c, 0, sizeof(*c));
    vsh_post_identity(c);
    if (s_need_both) {
        why |= GXV_R_TWOCHAN;
    }
    /* colour: as transform() gives it with the channel unlit */
    if (GXW.num_chans != 0) {
        int ch = s_color_chan;
        if (!s_unlit[ch]) {
            PlatGpuVshLight L;
            if (vsh_light_block(ch, &L)) {
                s_vsh_lit = 1;
                if (s_vsh_light_id == 0 || !gx_mem_equal(&L, &s_vsh_light, sizeof(L))) {
                    s_vsh_light = L;
                    if (++s_vsh_light_id == 0) {
                        s_vsh_light_id = 1;
                    }
                }
            } else {
                why |= GXV_R_LIT;
            }
        }
        if (ch == 1 && (s_mat_vtx_rgb[1] || s_mat_vtx_a[1])) {
            why |= GXV_R_CLR1; /* the stream carries colour 0 */
        }
        const GXColor m = GXW.mat[ch];
        for (int i = 0; i < 3; i++) {
            c->clrmix[i] = s_mat_vtx_rgb[ch] ? 1.0f : 0.0f;
            c->matclr[i] = s_mat_vtx_rgb[ch] ? 0.0f : (f32)(&m.r)[i];
        }
        c->clrmix[3] = s_mat_vtx_a[ch] ? 1.0f : 0.0f;
        c->matclr[3] = s_mat_vtx_a[ch] ? 0.0f : (f32)m.a;
    }
    /* texture units: texgen() with an MTX2x4 or (gxvshtg) MTX3x4 matrix on (s, t, 1, 1), or on the position or the
     * normal (x, y, z, 1); MTX3x4 divides by q per vertex, as texgen() does */
    int has_nrm = GXW.vtx_desc[GX_VA_NRM] != GX_NONE || GXW.vtx_desc[GX_VA_NBT] != GX_NONE;
    for (int u = 0; u < 3; u++) {
        s_vsh_unit_attr[u] = 0xFF;
        c->tex[3 * u + 2][3] = 1.0f; /* q row (0, 0, 0, 1): no divide */
        if (u >= s_units) {
            continue; /* rows 0: the coordinate is (0, 0), as on the CPU */
        }
        const typeof(GXW.texgen[0])* tg = &GXW.texgen[s_unit_coord[u]];
        int proj = tg->func == GX_TG_MTX3x4;
        if (tg->func != GX_TG_MTX2x4 && !(proj && gx_opt_vshtg)) {
            why |= GXV_R_TGFUNC;
        }
        if (tg->src >= GX_TG_TEX0 && tg->src <= GX_TG_TEX7) {
            s_vsh_unit_attr[u] = (u8)(tg->src - GX_TG_TEX0);
            c->tgsrc[u][2] = 1.0f;
        } else if (gx_opt_vshtg && tg->src == GX_TG_POS) {
            c->tgsrc[u][0] = 1.0f;
        } else if (gx_opt_vshtg && tg->src == GX_TG_NRM && has_nrm) {
            c->tgsrc[u][1] = 1.0f;
        } else {
            why |= GXV_R_TGSRC;
        }
        const f32* m = matrix_rows(tg->mtx);
        memcpy(c->tex[3 * u], m, 16);
        memcpy(c->tex[3 * u + 1], m + 4, 16);
        if (proj) {
            memcpy(c->tex[3 * u + 2], m + 8, 16);
            c->tgsrc[u][3] = 1.0f;
        }
        vsh_unit_post(c, u, tg, proj, &why);
    }
    if (s_fog_unit >= 0) {
        c->tex[3 * s_fog_unit + 2][3] = 1.0f;
        vsh_fog_unit(c);
    }
    /* clip rows: projection x position matrix, in 32-bit float on the CPU */
    vsh_part_clip(c); /* one routine builds the clip rows: every path concatenates in the same order */
    const f32* p = GXW.proj;
    c->flags = (p[0] == (f32)GX_PERSPECTIVE ? 0u : PLAT_VSH_ORTHO) | (s_vsh_lit ? PLAT_VSH_LIT : 0u);
    s_vsh_reasons = why;
    if (s_vsh_const_id == 0 || !gx_mem_equal(c, &s_vsh_const, sizeof(*c))) {
        s_vsh_const = *c;
        vsh_const_new(PLAT_VSH_R_ALL);
    }
}

/* ---- The uniform block by parts ----
 * colour part (clrmix, matclr, the light block, why LIT/TWOCHAN/CLR1): TEV and channel classes; when lit, also the
 *   position and normal matrix (GXD_CLIP) and whether the vertex has a normal;
 * texture part (tex, tgsrc, the unit attributes, why TGFUNC/TGSRC/TGPOST): TEV, channel (texgens) and texture
 *   matrix classes, whether the vertex has a normal, and GXD_CLIP when a texgen reads a position matrix;
 * clip part (clip, the ORTHO flag): GXD_CLIP (matrices, projection, current matrix). */
static PlatGpuVshConst s_vw;        /* the block being kept */
static u32 s_vw_why_c, s_vw_why_t;
static int s_vw_has_nrm = -1, s_vw_tex_pos;

static void vsh_part_color(PlatGpuVshConst* c, u32* why) {
    *why = 0;
    s_vsh_lit = 0;
    memset(c->clrmix, 0, sizeof(c->clrmix));
    memset(c->matclr, 0, sizeof(c->matclr));
    if (s_need_both) {
        *why |= GXV_R_TWOCHAN;
    }
    if (GXW.num_chans != 0) {
        int ch = s_color_chan;
        if (!s_unlit[ch]) {
            PlatGpuVshLight L;
            if (vsh_light_block(ch, &L)) {
                s_vsh_lit = 1;
                if (s_vsh_light_id == 0 || !gx_mem_equal(&L, &s_vsh_light, sizeof(L))) {
                    s_vsh_light = L;
                    if (++s_vsh_light_id == 0) {
                        s_vsh_light_id = 1;
                    }
                }
            } else {
                *why |= GXV_R_LIT;
            }
        }
        if (ch == 1 && (s_mat_vtx_rgb[1] || s_mat_vtx_a[1])) {
            *why |= GXV_R_CLR1;
        }
        const GXColor m = GXW.mat[ch];
        for (int i = 0; i < 3; i++) {
            c->clrmix[i] = s_mat_vtx_rgb[ch] ? 1.0f : 0.0f;
            c->matclr[i] = s_mat_vtx_rgb[ch] ? 0.0f : (f32)(&m.r)[i];
        }
        c->clrmix[3] = s_mat_vtx_a[ch] ? 1.0f : 0.0f;
        c->matclr[3] = s_mat_vtx_a[ch] ? 0.0f : (f32)m.a;
    }
}

static void vsh_part_tex(PlatGpuVshConst* c, u32* why, int has_nrm) {
    *why = 0;
    s_vw_tex_pos = 0;
    memset(c->tex, 0, sizeof(c->tex));
    memset(c->tgsrc, 0, sizeof(c->tgsrc));
    vsh_post_identity(c);
    for (int u = 0; u < 3; u++) {
        s_vsh_unit_attr[u] = 0xFF;
        c->tex[3 * u + 2][3] = 1.0f;
        if (u >= s_units) {
            continue;
        }
        const typeof(GXW.texgen[0])* tg = &GXW.texgen[s_unit_coord[u]];
        int proj = tg->func == GX_TG_MTX3x4;
        if (tg->func != GX_TG_MTX2x4 && !(proj && gx_opt_vshtg)) {
            *why |= GXV_R_TGFUNC;
        }
        if (tg->src >= GX_TG_TEX0 && tg->src <= GX_TG_TEX7) {
            s_vsh_unit_attr[u] = (u8)(tg->src - GX_TG_TEX0);
            c->tgsrc[u][2] = 1.0f;
        } else if (gx_opt_vshtg && tg->src == GX_TG_POS) {
            c->tgsrc[u][0] = 1.0f;
        } else if (gx_opt_vshtg && tg->src == GX_TG_NRM && has_nrm) {
            c->tgsrc[u][1] = 1.0f;
        } else {
            *why |= GXV_R_TGSRC;
        }
        s_vw_tex_pos |= tg->mtx < 30;
        const f32* m = matrix_rows(tg->mtx);
        memcpy(c->tex[3 * u], m, 16);
        memcpy(c->tex[3 * u + 1], m + 4, 16);
        if (proj) {
            memcpy(c->tex[3 * u + 2], m + 8, 16);
            c->tgsrc[u][3] = 1.0f;
        }
        vsh_unit_post(c, u, tg, proj, why);
    }
    if (s_fog_unit >= 0) {
        c->tex[3 * s_fog_unit + 2][3] = 1.0f;
        vsh_fog_unit(c);
        s_vw_tex_pos = 1; /* a row of the position matrix */
    }
}

static void vsh_part_clip(PlatGpuVshConst* c) {
    const f32(*m)[4] = GXW.pos_mtx[GXW.cur_pnmtx % GX_POS_MTX_COUNT];
    const f32* p = GXW.proj;
    for (int j = 0; j < 4; j++) {
        if (p[0] == (f32)GX_PERSPECTIVE) {
            c->clip[0][j] = p[1] * m[0][j] + p[2] * m[2][j];
            c->clip[1][j] = p[3] * m[1][j] + p[4] * m[2][j];
            c->clip[2][j] = p[5] * m[2][j] + (j == 3 ? p[6] : 0.0f);
            c->clip[3][j] = -m[2][j];
        } else {
            c->clip[0][j] = p[1] * m[0][j] + (j == 3 ? p[2] : 0.0f);
            c->clip[1][j] = p[3] * m[1][j] + (j == 3 ? p[4] : 0.0f);
            c->clip[2][j] = p[5] * m[2][j] + (j == 3 ? p[6] : 0.0f);
            c->clip[3][j] = j == 3 ? 1.0f : 0.0f;
        }
    }
}

static void vsh_verify(void);

/* The parts of *c (PLAT_VSH_R_* in `mask`) and its flags against the published block: copies the ones that differ,
 * returns which (the flags count with no part, bit 31). */
static u32 vsh_const_sync(const PlatGpuVshConst* c, u32 mask) {
    PlatGpuVshConst* k = &s_vsh_const;
    u32 ch = 0;
    if ((mask & PLAT_VSH_R_CLIP) && !gx_mem_equal(c->clip, k->clip, sizeof(c->clip))) {
        memcpy(k->clip, c->clip, sizeof(c->clip));
        ch |= PLAT_VSH_R_CLIP;
    }
    if ((mask & PLAT_VSH_R_TEX) && !gx_mem_equal(c->tex, k->tex, sizeof(c->tex))) {
        memcpy(k->tex, c->tex, sizeof(c->tex));
        ch |= PLAT_VSH_R_TEX;
    }
    if ((mask & PLAT_VSH_R_TGSRC) && !gx_mem_equal(c->tgsrc, k->tgsrc, sizeof(c->tgsrc))) {
        memcpy(k->tgsrc, c->tgsrc, sizeof(c->tgsrc));
        ch |= PLAT_VSH_R_TGSRC;
    }
    if ((mask & PLAT_VSH_R_CLR) && !gx_mem_equal(c->clrmix, k->clrmix, sizeof(c->clrmix) + sizeof(c->matclr))) {
        memcpy(k->clrmix, c->clrmix, sizeof(c->clrmix) + sizeof(c->matclr));
        ch |= PLAT_VSH_R_CLR;
    }
    if ((mask & PLAT_VSH_R_POST) && !gx_mem_equal(c->post, k->post, sizeof(c->post) + sizeof(c->postf))) {
        memcpy(k->post, c->post, sizeof(c->post) + sizeof(c->postf));
        ch |= PLAT_VSH_R_POST;
    }
    if (c->flags != k->flags) {
        k->flags = c->flags;
        ch |= 1u << 31;
    }
    return ch;
}

static void vsh_state_dirty(void) {
    u32 d = s_vsh_dirty | (GXWD & (GXD_CLIP | GXD_TEXROW));
    if (s_vsh_pn != GXW.cur_pnmtx) {
        d |= GXD_CLIP;
    }
    int has_nrm = GXW.vtx_desc[GX_VA_NRM] != GX_NONE || GXW.vtx_desc[GX_VA_NBT] != GX_NONE;
    int nrm_changed = has_nrm != s_vw_has_nrm;
    if (d == 0 && !nrm_changed) {
        return;
    }
    s_vsh_dirty = 0;
    GXWD &= ~(GXD_CLIP | GXD_TEXROW);
    s_vsh_pn = GXW.cur_pnmtx;
    s_vw_has_nrm = has_nrm;
    PlatGpuVshConst* c = &s_vw;
    int part_c = (d & (GXD_TEV | GXD_CHAN)) || (s_vsh_lit && ((d & GXD_CLIP) || nrm_changed));
    int part_t = (d & (GXD_TEV | GXD_CHAN | GXD_TEXROW)) || nrm_changed || (s_vw_tex_pos && (d & GXD_CLIP));
    int part_p = (d & GXD_CLIP) != 0;
    if (part_c) {
        GX_B2(V_COLOR, vsh_part_color(c, &s_vw_why_c));
    }
    if (part_t) {
        GX_B2(V_TEX, vsh_part_tex(c, &s_vw_why_t, has_nrm));
    }
    if (part_p) {
        GX_B2(V_CLIP, vsh_part_clip(c));
    }
    if (part_c || part_p) {
        c->flags = (GXW.proj[0] == (f32)GX_PERSPECTIVE ? 0u : PLAT_VSH_ORTHO) | (s_vsh_lit ? PLAT_VSH_LIT : 0u);
    }
    s_vsh_reasons = s_vw_why_c | s_vw_why_t;
    if (part_c || part_t || part_p) {
        u32 mask = (part_c ? PLAT_VSH_R_CLR : 0u) | (part_t ? PLAT_VSH_R_TEX | PLAT_VSH_R_TGSRC | PLAT_VSH_R_POST : 0u) |
                   (part_p ? PLAT_VSH_R_CLIP : 0u);
        if (gx_nmapfast && s_vsh_const_id != 0) {
            /* the kept block equals the published one outside the parts rebuilt: only those are compared and copied, and
             * the id's parts are the ones that really changed (nmapfast; =2 compares the whole block) */
            u32 ch;
            GX_B2(V_SYNC, ch = vsh_const_sync(c, mask));
            if (ch != 0) {
                GX_B2(V_NEW, vsh_const_new(ch));
            }
            if (gx_nmapfast == 2) {
                s_dv.vchecks++;
                if (!gx_mem_equal(c, &s_vsh_const, sizeof(*c))) {
                    s_dv.vbad++;
                    if (s_dv.logged < 20) {
                        s_dv.logged++;
                        PLOG_E("nmapfast verify: uniform block differs from the kept one (parts 0x%lx)", (unsigned long)mask);
                    }
                    s_vsh_const = *c; /* go on with the full block's content */
                    vsh_const_new(PLAT_VSH_R_ALL);
                }
            }
        } else {
            int differ;
            GX_B2(V_CMP, differ = s_vsh_const_id == 0 || !gx_mem_equal(c, &s_vsh_const, sizeof(*c)));
            if (differ) {
                s_vsh_const = *c;
                GX_B2(V_NEW, vsh_const_new(mask));
            }
        }
    }
}

static void vsh_state(void) {
    if (__builtin_expect(gx_split_dbg != 0, 0)) {
        if (gx_split_dbg & 2) {
            u32 d = s_vsh_dirty | (GXWD & (GXD_CLIP | GXD_TEXROW));
            gx_split_note_dirty(d & (GXD_CLIP | GXD_TEXROW));
        }
        if (gx_split_dbg & 1) { /* gxwords: no uniform rows */
            s_vsh_dirty = 0;
            GXWD &= ~(GXD_CLIP | GXD_TEXROW);
            return;
        }
    }
    const int bp = gx_bp_push(s_vsh_dirty != 0 || (GXWD & (GXD_CLIP | GXD_TEXROW)) != 0 || s_vsh_pn != GXW.cur_pnmtx
                                  ? GBP_VSH
                                  : GBP_VSH0);
    vsh_state_dirty();
    gx_bp_pop(bp);
    if (gx_opt_dirty == 2 && (s_vsh_ver != GXW.version || s_vsh_xfv != GXW_XFV)) {
        s_vsh_ver = GXW.version;
        s_vsh_xfv = GXW_XFV;
        vsh_verify();
    }
}

/* gx_opt_dirty 2 (gxone=2): vsh_prepare's block, reasons, unit attributes and light flag must be the kept ones. */
static GX_COLD void vsh_verify(void) {
    u32 reasons = s_vsh_reasons, cid = s_vsh_const_id, lid = s_vsh_light_id;
    int lit = s_vsh_lit;
    u8 ua[3] = {s_vsh_unit_attr[0], s_vsh_unit_attr[1], s_vsh_unit_attr[2]};
    PlatGpuVshConst kept = s_vsh_const;
    PlatGpuVshLight kl = s_vsh_light;
    vsh_prepare();
    u32 bad = 0;
    if (!gx_mem_equal(&kept, &s_vsh_const, sizeof(kept))) {
        bad |= 1;
    }
    if (reasons != s_vsh_reasons) {
        bad |= 2;
    }
    if (memcmp(ua, s_vsh_unit_attr, 3) != 0) {
        bad |= 4;
    }
    if (lit != s_vsh_lit || (lit && !gx_mem_equal(&kl, &s_vsh_light, sizeof(kl)))) {
        bad |= 8;
    }
    s_dv.vchecks++;
    if (bad != 0) {
        s_dv.vbad++;
        if (s_dv.logged < 20) {
            s_dv.logged++;
            PLOG_W("gxdirty verify: frame %lu uniform block mismatch, parts 0x%lx (1 block, 2 reasons, 4 units, "
                   "8 light)", (unsigned long)gx_perf_frame_no(), (unsigned long)bad);
        }
    }
    /* go on with the kept result */
    s_vsh_reasons = reasons;
    s_vsh_lit = lit;
    memcpy(s_vsh_unit_attr, ua, 3);
    s_vsh_const = kept;
    s_vsh_const_id = cid;
    s_vsh_light = kl;
    s_vsh_light_id = lid;
}

/* gximmfl=2: the game thread's checks (the old route bits, the old index list; gx_draw_imm_fl) */
static struct {
    u32 checks, route, idx, skipped;
} s_ifv;

void gx_dirty_log(u32 frames) {
    if (frames == 0) {
        return;
    }
    PLOG_I("gxdirty frame %lu: per frame %lu builds (TEV %lu TEX %lu PIX %lu SCI %lu CHAN %lu); verify %lu+%lu "
           "checks, %lu+%lu mismatches (total)",
           (unsigned long)gx_perf_frame_no(), (unsigned long)(s_dv.builds / frames),
           (unsigned long)(s_dv.classes[0] / frames), (unsigned long)(s_dv.classes[1] / frames),
           (unsigned long)(s_dv.classes[2] / frames), (unsigned long)(s_dv.classes[3] / frames),
           (unsigned long)(s_dv.classes[4] / frames), (unsigned long)s_dv.checks, (unsigned long)s_dv.vchecks,
           (unsigned long)s_dv.bad, (unsigned long)s_dv.vbad);
    s_dv.builds = 0;
    memset(s_dv.classes, 0, sizeof(s_dv.classes));
    if (gx_opt_one) {
        one_log(frames);
    }
    if (gx_opt_immfl == 2) {
        plat_gpu_immfl_note(s_ifv.checks, s_ifv.route, s_ifv.idx + s_ifv.skipped); /* totals, the gximmfl line */
    }
}

static u32 vsh_cull(void) { return GXW.cull == GX_CULL_FRONT ? 1u : GXW.cull == GX_CULL_BACK ? 2u : 0u; }

int gx_vsh_imm_on = 1; /* switch gxvshimm (default 1): immediate-mode draws may take the shader path */
static void vsh_emu_check(const PlatGpuVshConst* c, const PlatGpuVshLight* L, int lit, const GxVertex* v, u32 n,
                          int fresh);
static int vsh_emu_fresh(void);

/* An immediate-mode draw (GXBegin/GXEnd) on the shader path, when its group
 * takes it: the vertices go to this frame's ring. 0: draw it on the CPU (it
 * was routed already). */
static int draw_vsh_imm(u8 prim, const GxVertex* v, u32 n, const void* ident, u32 ident_n, int imm) {
    vsh_state();
    u32 why = gx_vsh_imm_on ? s_vsh_reasons | gx_vsh_imm_reasons(prim, n) : GXV_R_IMM;
    if (gx_bbox_active && gx_opt_vshbbox == 0) {
        why |= GXV_R_BBOX;
    }
    if (why == 0 && !gx_vsh_imm_room(n)) {
        why = GXV_R_POOL;
    }
    if (!gx_vsh_route(v[0].pnmtx, why, ident, ident_n, n, imm)) {
        return 0;
    }
    if (gx_bbox_active) {
        u64 t0 = plat_ticks();
        bbox_shader_draw(v, n);
        s_bx.t += plat_ticks() - t0;
        s_bx.draws[BX_IMM]++;
        s_bx.verts[BX_IMM] += n;
    } else {
        bbox_shader_draw(v, n);
    }
    if (GXW.cull == GX_CULL_ALL) {
        return 1;
    }
    const GxVshImm* im = gx_vsh_imm_build(prim, v, n);
    u32 scales = 0;
    for (int u = 0; u < 3; u++) {
        u8 a = s_vsh_unit_attr[u];
        u32 slot = a < 8 ? im->attr_slot[a] : 0xFF;
        scales |= (slot < 3 ? PLAT_VSH_UNIT(slot, 0) : PLAT_VSH_UNIT(3, 0)) << (8 + 8 * u);
    }
    if (s_vsh_lit) {
        GX_B2(W_LIGHT, plat_gpu_vsh_light(&s_vsh_light, s_vsh_light_id));
    }
    GX_B2(W_CONST, plat_gpu_vsh_const(&s_vsh_const, s_vsh_const_id));
    plat_gpu_vsh_draw(im->base, im->layout, scales, vsh_cull(), im->idx, im->nidx);
    if (s_vsh_emu) {
        vsh_emu_check(&s_vsh_const, &s_vsh_light, s_vsh_lit, v, n, vsh_emu_fresh());
    }
    gx_vsh_count_shader(n, im->nidx);
    gx_stat_draws++;
    fog_count(1);
    return 1;
}

/* ---- gxvshlit2=2, gxvshpost=2, gxvshpal=2: the shader path's arithmetic on the CPU, against transform() ----
 * vsh_emu_vertex follows GXW.v.pica's shader path step by step in 32-bit float, from the uniform blocks the draw
 * sends (so it checks what the front end packed: light rows, post rows, palette rows, flags); the draw itself
 * still goes to the shader. The PICA computes in 24-bit floats, so the images are not expected to be identical; a
 * mismatch here (beyond float rounding) is a packing or ordering error. Checked: every shader draw that has its
 * assembled vertices (the ring's, and cached lists'); "new" draws use a feature the three switches moved. */
static struct {
    u32 draws, draws_new, verts, bad_pos, bad_clr, bad_tc, bad_draws_new, logged;
} s_emu;

static f32 emu_dp4(const f32* a, const f32* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]; }
static f32 emu_dp3(const f32* a, const f32* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static f32* pal_row(PlatGpuVshLight* P, u32 k);

static void vsh_emu_vertex(const PlatGpuVshConst* c, const PlatGpuVshLight* L, int lit, const GxVertex* v,
                           f32 clip[4], f32 clr[4], f32 tc[3][2]) {
    f32 r2[4] = {v->pos[0], v->pos[1], v->pos[2], 1.0f};
    f32 nrm[4] = {0.0f, 0.0f, 1.0f, 0.0f};
    if (v->has_nrm) {
        nrm[0] = v->nrm[0];
        nrm[1] = v->nrm[1];
        nrm[2] = v->nrm[2];
    }
    int pal = lit && L->lsel[3] != 0.0f;
    if (pal) {
        PlatGpuVshLight* P = (PlatGpuVshLight*)L;
        u32 m = v->pnmtx % GX_POS_MTX_COUNT;
        f32 e[4] = {emu_dp4(pal_row(P, 3 * m), r2), emu_dp4(pal_row(P, 3 * m + 1), r2),
                    emu_dp4(pal_row(P, 3 * m + 2), r2), 1.0f};
        for (int k = 0; k < 4; k++) {
            clip[k] = emu_dp4(c->clip[k], e);
        }
        nrm[0] = nrm[1] = nrm[2] = 0.0f; /* the index's slot; no texgen reads it */
    } else {
        for (int k = 0; k < 4; k++) {
            clip[k] = emu_dp4(c->clip[k], r2);
        }
    }
    f32 in[4] = {v->clr[0].r, v->clr[0].g, v->clr[0].b, v->clr[0].a};
    for (int k = 0; k < 4; k++) {
        clr[k] = c->matclr[k] + c->clrmix[k] * in[k];
    }
    if (lit && !pal) {
        f32 e[4] = {emu_dp4(L->eye[0], r2), emu_dp4(L->eye[1], r2), emu_dp4(L->eye[2], r2), 0.0f};
        f32 n[4] = {emu_dp4(L->nrm[0], nrm), emu_dp4(L->nrm[1], nrm), emu_dp4(L->nrm[2], nrm), 0.0f};
        f32 inv = 1.0f / sqrtf(emu_dp3(n, n));
        for (int k = 0; k < 3; k++) {
            n[k] *= inv;
        }
        f32 acc[4];
        for (int k = 0; k < 4; k++) {
            acc[k] = L->amb[k] + L->ambmix[k] * in[k];
        }
        u32 cnt = L->count > PLAT_VSH_LIGHTS ? PLAT_VSH_LIGHTS : L->count;
        for (u32 i = 0; i < (cnt ? cnt : 1); i++) {
            f32 l[4] = {L->light[i].pos[0] - e[0], L->light[i].pos[1] - e[1], L->light[i].pos[2] - e[2], 0.0f};
            f32 d2 = emu_dp3(l, l);
            f32 rs = 1.0f / sqrtf(d2);
            for (int k = 0; k < 3; k++) {
                l[k] *= rs;
            }
            f32 d = d2 * rs;
            f32 df = emu_dp3(n, l);
            df = df > L->dmode[0] ? df : L->dmode[0];
            df = L->dmode[1] * df + L->dmode[2];
            f32 cs, vv = d;
            if (L->lsel[0] != 0.0f) {
                f32 a = emu_dp3(L->light[i].dir, n);
                cs = emu_dp3(n, l) >= 0.0f ? (a > 0.0f ? a : 0.0f) : 0.0f;
                vv = cs;
            } else {
                cs = emu_dp3(L->light[i].dir, l);
                cs = cs > 0.0f ? cs : 0.0f;
            }
            f32 num = (L->light[i].a[2] * cs + L->light[i].a[1]) * cs + L->light[i].a[0];
            num = num > 0.0f ? num : 0.0f;
            f32 den = (L->light[i].k[2] * vv + L->light[i].k[1]) * vv + L->light[i].k[0];
            f32 at = num / den * L->amode[0] + L->amode[1];
            for (int k = 0; k < 4; k++) {
                acc[k] += L->light[i].color[k] * at * df;
            }
        }
        for (int k = 0; k < 4; k++) {
            f32 a = acc[k] < 0.0f ? 0.0f : acc[k] > 255.0f ? 255.0f : acc[k];
            f32 r = floorf(clr[k] * a * (1.0f / 255.0f));
            if (k < 3 ? L->lsel[1] != 0.0f : L->lsel[2] != 0.0f) {
                clr[k] = r;
            }
        }
    }
    for (int u = 0; u < 3; u++) {
        u8 at = s_vsh_unit_attr[u];
        f32 r4[4] = {0.0f, 0.0f, c->tgsrc[u][2], 1.0f};
        if (at < 8 && c->tgsrc[u][2] != 0.0f) {
            r4[0] = v->tex[at][0];
            r4[1] = v->tex[at][1];
        }
        for (int k = 0; k < 3; k++) {
            r4[k] += r2[k] * c->tgsrc[u][0] + nrm[k] * c->tgsrc[u][1];
        }
        f32 q[4] = {emu_dp4(c->tex[3 * u], r4), emu_dp4(c->tex[3 * u + 1], r4), emu_dp4(c->tex[3 * u + 2], r4), 1.0f};
        if (c->postf[3] != 0.0f) {
            f32 l2 = emu_dp3(q, q);
            f32 f = 1.0f + c->postf[u] * (1.0f / sqrtf(l2 > 1e-18f ? l2 : 1e-18f) - 1.0f);
            for (int k = 0; k < 3; k++) {
                q[k] *= f;
            }
            f32 p0 = emu_dp4(c->post[3 * u], q), p1 = emu_dp4(c->post[3 * u + 1], q), p2 = emu_dp4(c->post[3 * u + 2], q);
            q[0] = p0;
            q[1] = p1;
            q[2] = p2;
        }
        f32 qq = q[2] == 0.0f ? 1.0f : q[2];
        f32 f = c->tgsrc[u][3] != 0.0f ? 1.0f / qq : 1.0f; /* unit 0: the per-pixel divide by w */
        tc[u][0] = q[0] * f;
        tc[u][1] = q[1] * f;
    }
}

static int emu_far(f32 a, f32 b, f32 scale) {
    f32 d = a - b;
    d = d < 0.0f ? -d : d;
    return !(d <= scale); /* NaN counts */
}

/* Checks a shader draw's vertices; `fresh`: it uses a feature the switches moved. */
static void vsh_emu_check(const PlatGpuVshConst* c, const PlatGpuVshLight* L, int lit, const GxVertex* v, u32 n,
                          int fresh) {
    if (v == NULL || n == 0) {
        return;
    }
    s_emu.draws++;
    s_emu.draws_new += fresh != 0;
    u32 bad0 = s_emu.bad_pos + s_emu.bad_clr + s_emu.bad_tc;
    Out o;
    for (u32 i = 0; i < n; i++) {
        f32 clip[4], clr[4], tc[3][2];
        vsh_emu_vertex(c, L, lit, &v[i], clip, clr, tc);
        transform(&v[i], &o);
        s_emu.verts++;
        f32 w = o.v.pos[3] < 0.0f ? -o.v.pos[3] : o.v.pos[3];
        int bp = 0, bc = 0, bt = 0;
        for (int k = 0; k < 4; k++) {
            f32 a = o.v.pos[k] < 0.0f ? -o.v.pos[k] : o.v.pos[k];
            bp |= emu_far(clip[k], o.v.pos[k], 1e-4f * (a + w) + 1e-6f);
        }
        if (GXW.num_chans != 0) {
            for (int k = 0; k < 4; k++) {
                bc |= emu_far(clr[k], (f32)o.v.color[k], 1.0f);
            }
        }
        const f32* ct[3] = {o.v.tc0, o.v.tc1, o.v.tc2};
        for (int u = 0; u < s_units && u < 3; u++) {
            for (int k = 0; k < 2; k++) {
                f32 a = ct[u][k] < 0.0f ? -ct[u][k] : ct[u][k];
                bt |= emu_far(tc[u][k], ct[u][k], 1e-3f * (1.0f + a));
            }
        }
        s_emu.bad_pos += bp;
        s_emu.bad_clr += bc;
        s_emu.bad_tc += bt;
        if ((bp | bc | bt) && s_emu.logged < 16) {
            s_emu.logged++;
            PLOG_W("gxvsh emu: frame %lu vertex %lu/%lu (%s, pal %d, lit %d, lsel %g %g %g, postf %g): clip %g %g %g %g "
                   "cpu %g %g %g %g | colour %g %g %g %g cpu %u %u %u %u | tc0 %g %g cpu %g %g tc1 %g %g cpu %g %g",
                   (unsigned long)gx_perf_frame_no(), (unsigned long)i, (unsigned long)n, fresh ? "new" : "base",
                   lit && L->lsel[3] != 0.0f, lit, lit ? (double)L->lsel[0] : 0.0, lit ? (double)L->lsel[1] : 0.0,
                   lit ? (double)L->lsel[2] : 0.0, (double)c->postf[3], (double)clip[0], (double)clip[1],
                   (double)clip[2], (double)clip[3], (double)o.v.pos[0], (double)o.v.pos[1], (double)o.v.pos[2],
                   (double)o.v.pos[3], (double)clr[0], (double)clr[1], (double)clr[2], (double)clr[3],
                   o.v.color[0], o.v.color[1], o.v.color[2], o.v.color[3], (double)tc[0][0], (double)tc[0][1],
                   (double)o.v.tc0[0], (double)o.v.tc0[1], (double)tc[1][0], (double)tc[1][1], (double)o.v.tc1[0],
                   (double)o.v.tc1[1]);
        }
    }
    if (fresh && s_emu.bad_pos + s_emu.bad_clr + s_emu.bad_tc != bad0) {
        s_emu.bad_draws_new++;
    }
}

/* Whether the draw uses what gxvshlit2 or gxvshpost moved (the palette is passed in). */
static int vsh_emu_fresh(void) {
    if (s_vsh_const.postf[3] != 0.0f) {
        return 1;
    }
    const PlatGpuVshLight* L = &s_vsh_light;
    return s_vsh_lit && (L->lsel[0] != 0.0f || L->lsel[1] == 0.0f || L->lsel[2] != 0.0f || L->ambmix[0] != 0.0f ||
                         L->ambmix[3] != 0.0f || s_color_chan == 1);
}

void gx_vsh_emu_log(void) {
    if (!s_vsh_emu) {
        return;
    }
    PLOG_I("gxstats   vsh emu (gxvshlit2/post/pal=2, total): draws %lu (new %lu, %lu of them off), vertices %lu, "
           "off: position %lu colour %lu texcoord %lu",
           (unsigned long)s_emu.draws, (unsigned long)s_emu.draws_new, (unsigned long)s_emu.bad_draws_new,
           (unsigned long)s_emu.verts, (unsigned long)s_emu.bad_pos, (unsigned long)s_emu.bad_clr,
           (unsigned long)s_emu.bad_tc);
}

/* ---- gxvshpal: the matrix palette of an unlit draw ----
 * The light block carries the rows of position matrices 0-9 (lsel.w = 1; PlatGpuVshLight) and the uniform block
 * the projection alone as its clip rows (the shader: clip = projection . (palette rows . position)). Both get ids
 * from their own counter with the top bit set, so they never equal a light or uniform block's id. */
static PlatGpuVshLight s_pal_blk;
static PlatGpuVshConst s_pal_const;
static u32 s_pal_blk_id, s_pal_const_id, s_pal_ctr;
static u32 pal_id(void) { return 0x80000000u | (++s_pal_ctr & 0x7FFFFFFFu); }

static f32* pal_row(PlatGpuVshLight* P, u32 k) {
    if (k < 8) {
        return P->light[k].pos;
    }
    if (k < 16) {
        return P->light[k - 8].dir;
    }
    if (k < 24) {
        return P->light[k - 16].color;
    }
    return P->light[k - 24].a;
}

static void vsh_pal_blocks(void) {
    PlatGpuVshLight P;
    memset(&P, 0, sizeof(P));
    for (u32 m = 0; m < GX_POS_MTX_COUNT; m++) {
        for (u32 r = 0; r < 3; r++) {
            memcpy(pal_row(&P, 3 * m + r), GXW.pos_mtx[m][r], 16);
        }
    }
    P.lsel[3] = 1.0f;
    P.count = PLAT_VSH_LIGHTS; /* every row uploaded */
    if (s_pal_blk_id == 0 || !gx_mem_equal(&P, &s_pal_blk, sizeof(P))) {
        s_pal_blk = P;
        s_pal_blk_id = pal_id();
    }
    PlatGpuVshConst c = s_vsh_const;
    const f32* p = GXW.proj;
    memset(c.clip, 0, sizeof(c.clip));
    c.clip[0][0] = p[1];
    c.clip[1][1] = p[3];
    c.clip[2][2] = p[5];
    c.clip[2][3] = p[6];
    if (p[0] == (f32)GX_PERSPECTIVE) {
        c.clip[0][2] = p[2];
        c.clip[1][2] = p[4];
        c.clip[3][2] = -1.0f;
    } else {
        c.clip[0][3] = p[2];
        c.clip[1][3] = p[4];
        c.clip[3][3] = 1.0f;
    }
    c.flags |= PLAT_VSH_LIT;
    if (s_pal_const_id == 0 || !gx_mem_equal(&c, &s_pal_const, sizeof(c))) {
        s_pal_const = c;
        s_pal_const_id = pal_id();
    }
}

/* A draw with per-vertex position matrices (PNMTXIDX) from the ring, when gxvshpal is on and every group of its
 * matrices takes the shader path. 0: draw it on the CPU (routed already: every matrix's group). */
static int draw_vsh_pal(u8 prim, const GxVertex* v, u32 n, const void* ident, u32 ident_n, int imm) {
    vsh_state();
    u32 why = gx_vsh_imm_on ? (s_vsh_reasons | gx_vsh_imm_reasons(prim, n)) & ~(u32)GXV_R_PNMTXIDX : GXV_R_IMM;
    /* unlit only (the palette lies over the light block), no fog ramp (a row of the current matrix), no texgen
     * from the normal (the index lies in its slot) */
    int nrm_tg = 0;
    for (int u = 0; u < s_units && u < 3; u++) {
        nrm_tg |= GXW.texgen[s_unit_coord[u]].src == GX_TG_NRM;
    }
    if (s_vsh_lit || s_fog_unit >= 0 || nrm_tg) {
        why |= GXV_R_PNMTXIDX;
    }
    if (gx_bbox_active && gx_opt_vshbbox == 0) {
        why |= GXV_R_BBOX;
    }
    if (why == 0 && !gx_vsh_imm_room(n)) {
        why = GXV_R_POOL;
    }
    u32 seen = 0;
    for (u32 i = 0; i < n; i++) {
        seen |= 1u << (v[i].pnmtx % GX_POS_MTX_COUNT);
    }
    int all = 1, any = 0;
    for (u32 m = 0; m < GX_POS_MTX_COUNT; m++) {
        if (seen >> m & 1) {
            int path = gx_vsh_route(m, why, ident, ident_n, n, imm);
            all &= path;
            any |= path;
        }
    }
    if (!all) {
        if (any) {
            /* the groups disagree this frame: the ones on the shader take the rest of the frame on the CPU */
            for (u32 m = 0; m < GX_POS_MTX_COUNT; m++) {
                if (seen >> m & 1) {
                    gx_vsh_route(m, GXV_R_PNMTXIDX, NULL, 0, n, imm);
                }
            }
        }
        return 0;
    }
    if (gx_bbox_active) {
        u64 t0 = plat_ticks();
        bbox_shader_draw(v, n);
        s_bx.t += plat_ticks() - t0;
        s_bx.draws[BX_IMM]++;
        s_bx.verts[BX_IMM] += n;
    } else {
        bbox_shader_draw(v, n);
    }
    if (GXW.cull == GX_CULL_ALL) {
        return 1;
    }
    vsh_pal_blocks();
    const GxVshImm* im = gx_vsh_imm_build_pal(prim, v, n);
    u32 scales = 0;
    for (int u = 0; u < 3; u++) {
        u8 a = s_vsh_unit_attr[u];
        u32 slot = a < 8 ? im->attr_slot[a] : 0xFF;
        scales |= (slot < 3 ? PLAT_VSH_UNIT(slot, 0) : PLAT_VSH_UNIT(3, 0)) << (8 + 8 * u);
    }
    plat_gpu_vsh_light(&s_pal_blk, s_pal_blk_id);
    plat_gpu_vsh_const(&s_pal_const, s_pal_const_id);
    plat_gpu_vsh_draw(im->base, im->layout, scales, vsh_cull(), im->idx, im->nidx);
    if (s_vsh_emu) {
        vsh_emu_check(&s_pal_const, &s_pal_blk, 1, v, n, 1);
    }
    gx_vsh_count_shader(n, im->nidx);
    gx_stat_draws++;
    fog_count(1);
    return 1;
}

GxVshLast gx_vsh_last;

/* An immediate draw routed before its vertices are decoded, as gx_draw_vertices and draw_vsh_imm route
 * it. GXI_OLD: not handled here (the caller decodes and calls gx_draw_vertices); GXI_SHADER: the caller writes the
 * ring and calls gx_draw_imm_shader; GXI_CPU: routed to the CPU (decode, gx_draw_vertices_cpu); GXI_NONE: nothing
 * to draw. */
int gx_draw_imm_route(u8 prim, u32 n, const void* caller) {
    if (n == 0) {
        return GXI_NONE;
    }
    if (!gx_vsh_on || gx_vsh_noted || GXW.vtx_desc[GX_VA_PNMTXIDX] != GX_NONE || gx_bbox_active || s_bref_on ||
        s_dump || s_vsh_emu) {
        return GXI_OLD; /* the bounding box, the dump and vsh_emu need the assembled vertices */
    }
    gx_batch_flush(); /* an open batch's draws come before this one */
    ensure_state();
    if (empty_target() || (gx_split_dbg & 1)) {
        return GXI_NONE;
    }
    vsh_state();
    u32 why = gx_vsh_imm_on ? s_vsh_reasons | gx_vsh_imm_reasons(prim, n) : GXV_R_IMM;
    if (why == 0 && !gx_vsh_imm_room(n)) {
        why = GXV_R_POOL;
    }
    if (!gx_vsh_route(GXW.cur_pnmtx, why, caller, 0xFFFFFFFFu, n, 1)) {
        return GXI_CPU;
    }
    if (GXW.cull == GX_CULL_ALL) {
        return GXI_NONE;
    }
    return GXI_SHADER;
}

void gx_draw_imm_shader(const GxVshImm* im, u32 n) {
    u32 scales = 0;
    for (int u = 0; u < 3; u++) {
        u8 a = s_vsh_unit_attr[u];
        u32 slot = a < 8 ? im->attr_slot[a] : 0xFF;
        scales |= (slot < 3 ? PLAT_VSH_UNIT(slot, 0) : PLAT_VSH_UNIT(3, 0)) << (8 + 8 * u);
    }
    if (s_vsh_lit) {
        GX_B2(W_LIGHT, plat_gpu_vsh_light(&s_vsh_light, s_vsh_light_id));
    }
    GX_B2(W_CONST, plat_gpu_vsh_const(&s_vsh_const, s_vsh_const_id));
    plat_gpu_vsh_draw(im->base, im->layout, scales, vsh_cull(), im->idx, im->nidx);
    gx_vsh_count_shader(n, im->nidx);
    gx_stat_draws++;
    fog_count(1);
}

int gx_opt_immfl;
static u16* s_ifv_idx; /* gximmfl=2: the old path's index list (heap, 4096 x 3 x 2 indices) */

/* gximmfl (GX native step 4): an immediate primitive (the pipe slots sl) routed as gx_draw_imm_route
 * routes it, with the eligibility bits of its classes: the uniform block's parts (rebuilt only for the dirty
 * classes) and the vertex class's plan (gx_imm_plan; built once per vertex description and format) and the
 * primitive's own bit. Then converted into the ring chunk and drawn into the frame list (plat_gpu_imm_begin/end: the
 * triangle indices straight into the record's index arena). The pass-group route (gx_vsh_route, the K-frame
 * hysteresis, decal links) is the same call as before, so the same draws take the shader path. GXI_SHADER: drawn;
 * the other answers as gx_draw_imm_route's (the caller draws them). */
int gx_draw_imm_old(void) {
    return !gx_vsh_on || gx_vsh_noted || GXW.vtx_desc[GX_VA_PNMTXIDX] != GX_NONE || gx_bbox_active || s_bref_on ||
           s_dump || s_vsh_emu;
}

/* gxsplit, game side: the same test on the game's state (gx_vsh_noted is the words side's: never set on the game
 * thread with gxsplit=1). s_bref_on and gx_bbox_active change only at fences; s_dump only at the frame's end. */
int gx_draw_imm_old_g(void) {
    return !gx_vsh_on || (!gx_split_thr && gx_vsh_noted) || gx.vtx_desc[GX_VA_PNMTXIDX] != GX_NONE || gx_bbox_active ||
           s_bref_on || s_dump || s_vsh_emu;
}

/* gxsplit, game side: gx_draw_indexed_fl's GXI_OLD test on the game's state */
int gx_draw_indexed_old_g(void) {
    return !gx_vsh_on || (!gx_split_thr && gx_vsh_noted) || gx.vtx_desc[GX_VA_PNMTXIDX] != GX_NONE || gx_bbox_active ||
           s_bref_on || s_dump;
}

int gx_draw_imm_fl(u8 prim, u8 fmt, const PPCWGPipe* sl, u32 n) {
    if (n == 0) {
        return GXI_NONE;
    }
    if (!gx_vsh_on || gx_vsh_noted || GXW.vtx_desc[GX_VA_PNMTXIDX] != GX_NONE || gx_bbox_active || s_bref_on ||
        s_dump || s_vsh_emu) {
        return GXI_OLD;
    }
    gx_batch_flush();
    ensure_state();
    if (empty_target() || (gx_split_dbg & 1)) {
        return GXI_NONE; /* gxwords: nothing past the draw boundary runs */
    }
    vsh_state();
    u32 vwhy;
    void* plan = gx_imm_plan(fmt, &vwhy);
    if (gx_split_dbg & 2) {
        gx_sc.b_imm++;
        gx_sc.imm_prims++;
        gx_sc.imm_verts += n;
        gx_sc.imm_bytes += n * gx_imm_plan_slots(plan) * 4u;
    }
    u32 nidx = n <= 4096u ? gx_vsh_imm_nidx(prim, n) : 0u;
    u32 why = gx_vsh_imm_on ? s_vsh_reasons | vwhy | (nidx == 0 ? GXV_R_PRIM : 0u) : GXV_R_IMM;
    if (gx_opt_immfl == 2) {
        u32 old = gx_vsh_imm_on ? s_vsh_reasons | gx_vsh_imm_reasons(prim, n) : GXV_R_IMM;
        s_ifv.checks++;
        if (old != why) {
            if (s_ifv.route++ < 8) {
                PLOG_W("gximmfl verify: frame %lu, primitive %u of %lu vertices from %p: route bits %08lx, old %08lx",
                       (unsigned long)gx_perf_frame_no(), prim, (unsigned long)n, gx_begin_caller, (unsigned long)why,
                       (unsigned long)old);
            }
            why = old;
        }
    }
    if (why == 0 && !gx_vsh_imm_room(n)) {
        why = GXV_R_POOL;
    }
    int bp = gx_bp_push(GBP_ROUTE);
    const int routed = gx_vsh_route(GXW.cur_pnmtx, why, gx_begin_caller, 0xFFFFFFFFu, n, 1);
    gx_bp_pop(bp);
    if (!routed) {
        return GXI_CPU;
    }
    if (GXW.cull == GX_CULL_ALL) {
        return GXI_NONE;
    }
    u8 attr_slot[8];
    u8* dst = gx_vsh_imm_dst();
    bp = gx_bp_push(GBP_CONV);
    gx_imm_convert_plan(plan, sl, n, dst, attr_slot);
    gx_bp_pop(bp);
    bp = gx_bp_push(GBP_EMIT);
    u32 first, layout;
    const void* base;
    GX_B2(M_COMMIT, base = gx_vsh_imm_commit(n, &first, &layout));
    u32 scales = 0;
    for (int u = 0; u < 3; u++) {
        u8 a = s_vsh_unit_attr[u];
        u32 slot = a < 8 ? attr_slot[a] : 0xFF;
        scales |= (slot < 3 ? PLAT_VSH_UNIT(slot, 0) : PLAT_VSH_UNIT(3, 0)) << (8 + 8 * u);
    }
    int bpi = gx_bp_push(GBP_IBEG);
    u16* ix = plat_gpu_imm_begin(&s_vsh_const, s_vsh_const_id, s_vsh_lit ? &s_vsh_light : NULL, s_vsh_light_id,
                                 layout, nidx);
    gx_bp_pop(bpi);
    if (ix != NULL) {
        GX_B2(M_IEMIT, gx_vsh_imm_emit(prim, first, n, ix));
        if (gx_opt_immfl == 2 && s_ifv_idx == NULL) {
            s_ifv_idx = malloc(4096u * 6u * sizeof(u16)); /* NULL: the index check is skipped (counted) */
        }
        if (gx_opt_immfl == 2 && s_ifv_idx == NULL) {
            s_ifv.skipped++;
        } else if (gx_opt_immfl == 2) {
            /* the old path's list (gx_vsh_imm_done's emit into its own buffer, counted by its end) */
            u32 on = gx_vsh_imm_emit(prim, first, n, s_ifv_idx);
            if (on != nidx || !gx_mem_equal(s_ifv_idx, ix, nidx * 2u)) {
                if (s_ifv.idx++ < 8) {
                    PLOG_W("gximmfl verify: frame %lu, primitive %u of %lu vertices: %lu indices, old %lu, or they "
                           "differ", (unsigned long)gx_perf_frame_no(), prim, (unsigned long)n, (unsigned long)nidx,
                           (unsigned long)on);
                }
            }
        }
        bpi = gx_bp_push(GBP_IEND);
        plat_gpu_imm_end(base, layout, scales, vsh_cull(), nidx);
        gx_bp_pop(bpi);
    }
    gx_bp_pop(bp);
    gx_vsh_count_shader(n, nidx);
    gx_stat_draws++;
    fog_count(1);
    return GXI_SHADER;
}

/* Retained objects (switch nanim, gx_nobj.c): a baked mesh as one gximmfl draw. gx_draw_imm_fl's flow with the
 * mesh's n unique vertices (pipe slots sl, read through the same conversion plan from the arrays the game set) and
 * its own triangle list `idx` (nidx, into those vertices) in place of a primitive's fan expansion. The route is the
 * same gx_vsh_route call with `ident` (once for the whole mesh: the first call of a group decides its path for the
 * frame, so the GX path's later calls per primitive agree). *why gets the eligibility bits when the draw stays on
 * the GX path. GXI_SHADER: drawn; GXI_NONE: nothing to draw; GXI_OLD / GXI_CPU: the caller draws through GX. */
int gx_draw_indexed_fl(u8 fmt, const PPCWGPipe* sl, u32 n, const u16* idx, u32 nidx, const void* ident, u32* why_out) {
    *why_out = 0;
    if (!gx_vsh_on || gx_vsh_noted || GXW.vtx_desc[GX_VA_PNMTXIDX] != GX_NONE || gx_bbox_active || s_bref_on ||
        s_dump) {
        *why_out = gx_bbox_active ? GXV_R_BBOX : GXV_R_IMM;
        return GXI_OLD;
    }
    gx_batch_flush();
    ensure_state();
    if (empty_target() || (gx_split_dbg & 1)) {
        return GXI_NONE; /* gxwords: the vertices were read by the caller, nothing past the boundary runs */
    }
    vsh_state();
    u32 vwhy;
    void* plan = gx_imm_plan(fmt, &vwhy);
    if (gx_split_dbg & 2) {
        gx_sc.b_idx++;
        gx_sc.idx_draws++;
        gx_sc.idx_verts += n;
        gx_sc.idx_bytes += n * gx_imm_plan_slots(plan) * 4u;
        gx_sc.idx_idx += nidx;
    }
    u32 why = gx_vsh_imm_on ? s_vsh_reasons | vwhy : GXV_R_IMM;
    if (why == 0 && !gx_vsh_imm_room(n)) {
        why = GXV_R_POOL;
    }
    const int bpr = gx_bp_push(GBP_ROUTE);
    const int routed = gx_vsh_route(GXW.cur_pnmtx, why, ident, 0xFFFFFFFFu, n, 1);
    gx_bp_pop(bpr);
    if (!routed) {
        *why_out = why ? why : GXV_R_IMM; /* 0 bits: the group's path is the CPU this frame */
        return GXI_CPU;
    }
    if (GXW.cull == GX_CULL_ALL) {
        return GXI_NONE;
    }
    if (PC_ABL(PCA_IDX)) {
        return GXI_NONE; /* ablate=pc_idx: no vertex conversion, commit or index list for a nanim draw */
    }
    u8 attr_slot[8];
    u8* dst = gx_vsh_imm_dst();
    const uint64_t pc_tc = PC_T();
    int bp = gx_bp_push(GBP_CONV);
    gx_imm_convert_plan(plan, sl, n, dst, attr_slot);
    gx_bp_pop(bp);
    PC_ADD(PC_CONV, pc_tc);
    bp = gx_bp_push(GBP_EMIT);
    u32 first, layout;
    const void* base;
    GX_B2(M_COMMIT, base = gx_vsh_imm_commit(n, &first, &layout));
    u32 scales = 0;
    for (int u = 0; u < 3; u++) {
        u8 a = s_vsh_unit_attr[u];
        u32 slot = a < 8 ? attr_slot[a] : 0xFF;
        scales |= (slot < 3 ? PLAT_VSH_UNIT(slot, 0) : PLAT_VSH_UNIT(3, 0)) << (8 + 8 * u);
    }
    int bpi = gx_bp_push(GBP_IBEG);
    u16* ix = plat_gpu_imm_begin(&s_vsh_const, s_vsh_const_id, s_vsh_lit ? &s_vsh_light : NULL, s_vsh_light_id,
                                 layout, nidx);
    gx_bp_pop(bpi);
    if (ix != NULL) {
        bpi = gx_bp_push(GBP_IIDX);
        const u16 f = (u16)first;
        for (u32 i = 0; i < nidx; i++) {
            ix[i] = (u16)(idx[i] + f);
        }
        gx_bp_pop(bpi);
        bpi = gx_bp_push(GBP_IEND);
        plat_gpu_imm_end(base, layout, scales, vsh_cull(), nidx);
        gx_bp_pop(bpi);
    }
    gx_bp_pop(bp);
    gx_vsh_count_shader(n, nidx);
    gx_stat_draws++;
    fog_count(1);
    return GXI_SHADER;
}


int gx_abl_warm, gx_abl_native;
static u32 s_abl_cull;

int gx_draw_batch_begin(const u8 unit_attr[3], u32 bat, const void* list0, u32 nbytes0, u32* hint0, void** group,
                        u32* cull) {
    if (__builtin_expect(gx_abl_warm, 0) && (port_abl_nmapw & 4)) {
        /* ablate=nmapvr (S10 bound): ens and the checks run; vsh_state and the uniform rows are skipped */
        ensure_state();
        if (empty_target()) {
            return 0;
        }
        int bpv = gx_bp_push(GBP_ROUTE);
        void* gv = gx_vsh_batch_route(GXW.cur_pnmtx, bat, list0, nbytes0, hint0);
        gx_bp_pop(bpv);
        if (gv == NULL) {
            return 0;
        }
        *group = gv;
        *cull = s_abl_cull;
        return 1;
    }
    if (__builtin_expect(gx_abl_warm, 0)) {
        /* ablate=nmapw (Debug, measurement): a warm native part's state build, uniform check and uniform rows are
         * skipped; the route's bookkeeping runs */
        int bpa = gx_bp_push(GBP_ROUTE);
        void* ga = gx_vsh_batch_route(GXW.cur_pnmtx, bat, list0, nbytes0, hint0);
        gx_bp_pop(bpa);
        if (ga == NULL) {
            return 0;
        }
        *group = ga;
        *cull = s_abl_cull;
        return 1;
    }
    ensure_state();
    mc_lap_rl(MC_BB_ENS);
    if (empty_target()) {
        return 0;
    }
    vsh_state();
    mc_lap_rl(MC_BB_VSH);
    if (s_vsh_reasons != 0 || gx_bbox_active || s_bref_on || GXW.cull == GX_CULL_ALL || s_dump ||
        unit_attr[0] != s_vsh_unit_attr[0] || unit_attr[1] != s_vsh_unit_attr[1] || unit_attr[2] != s_vsh_unit_attr[2]) {
        return 0;
    }
    int bp = gx_bp_push(GBP_ROUTE);
    void* g = gx_vsh_batch_route(GXW.cur_pnmtx, bat, list0, nbytes0, hint0);
    gx_bp_pop(bp);
    mc_lap_rl(MC_BB_ROUTE);
    if (g == NULL) {
        return 0;
    }
    if (__builtin_expect(gx_split_dbg != 0, 0)) {
        if (gx_split_dbg & 2) {
            gx_sc.b_batch++;
        }
        if (gx_split_dbg & 1) { /* gxwords: the route's bookkeeping ran; no uniform rows, no draws */
            *group = g;
            *cull = vsh_cull();
            return 1;
        }
    }
    bp = gx_bp_push(GBP_ROWS);
    if (s_vsh_lit) {
        GX_B2(W_LIGHT, plat_gpu_vsh_light(&s_vsh_light, s_vsh_light_id));
        mc_lap_rl(MC_BB_LIGHT);
    }
    if (gx_nmapfast && gx_opt_vshpal == 0) {
        u32 cur = s_vsh_const_id, from = plat_gpu_vsh_const_id(), ch = PLAT_VSH_R_ALL;
        if (from != 0 && cur >= from && cur - from <= 64u) {
            ch = 0;
            for (u32 k = from + 1; k <= cur; k++) {
                ch |= s_vsh_cmask[k & 63u];
            }
        }
        GX_B2(W_CONSTD, plat_gpu_vsh_const_d(&s_vsh_const, cur, from, ch, gx_nmapfast == 2));
    } else {
        GX_B2(W_CONST, plat_gpu_vsh_const(&s_vsh_const, s_vsh_const_id));
    }
    gx_bp_pop(bp);
    mc_lap_rl(MC_BB_CONST);
    *group = g;
    *cull = vsh_cull();
    s_abl_cull = *cull;
    return 1;
}

void gx_draw_batch_end(void* group, u32 n, u32 verts, u32 idx) {
    PLAT_OWNER("gx_draw_batch_end");
    gx_vsh_batch_count(group, n, verts, idx);
    gx_stat_draws += n;
    fog_count(n);
}

/* gx_draw_vsh's rare branches, out of line so the hot function stays small (the decode thread's I-cache). */
static GX_COLD void vsh_bbox(void** bbx, const GxVertex* v, const GxDlcDraw* d, u32 nd) {
    if (s_bref_on || !gx_bbox_active || !bbx_list(bbx, v, d, nd)) {
        u64 t0 = plat_ticks();
        for (u32 i = 0; i < nd; i++) { /* the vertices replay() would transform, in its order */
            bbox_shader_draw(v + d[i].first, d[i].count);
            s_bx.verts[BX_EXACT] += d[i].count;
        }
        s_bx.draws[BX_EXACT]++;
        s_bx.t += plat_ticks() - t0;
    }
}

static GX_COLD void vsh_emu_checks(const GxVertex* v, const GxDlcDraw* d, u32 nd) {
    int fresh = vsh_emu_fresh();
    for (u32 i = 0; i < nd; i++) {
        vsh_emu_check(&s_vsh_const, &s_vsh_light, s_vsh_lit, v + d[i].first, d[i].count, fresh);
    }
}

/* gxwords/gxsplitdbg (Debug): the routed draw is counted, not drawn. Returns 1: done. */
static GX_COLD int vsh_split_dbg(const GxVshStream* s, u32 nverts) {
    if (gx_split_dbg & 2) {
        gx_sc.b_list++;
    }
    if (gx_split_dbg & 1) { /* gxwords: routed and counted; no uniform rows, no draw */
        gx_vsh_last = (GxVshLast){(u8)(!gx_bbox_active && !s_bref_on && !s_dump), {0, 0, 0}, NULL, s->layout, 0,
                                  vsh_cull()};
        gx_vsh_count_shader(nverts, s->nidx);
        gx_stat_draws++;
        fog_count(1);
        return 1;
    }
    return 0;
}

int gx_draw_vsh(const GxVshStream* s, u32 entry_reason, const void* list, u32 nbytes, u32 nverts, const GxVertex* v,
                const GxDlcDraw* d, u32 nd) {
    gx_vsh_last.ok = 0;
    ensure_state();
    if (empty_target()) {
        gx_bbx_hint = NULL;
        return 1; /* the CPU path would draw nothing either */
    }
    vsh_state();
    u32 why = s == NULL ? (entry_reason ? entry_reason : GXV_R_POOL) : s_vsh_reasons;
    if (gx_bbox_active && gx_opt_vshbbox == 0) {
        why |= GXV_R_BBOX; /* GXReadBoundingBox needs the window positions on the CPU */
    }
    int bp = gx_bp_push(GBP_ROUTE);
    const int routed = gx_vsh_route(GXW.cur_pnmtx, why, list, nbytes, nverts, 0);
    gx_bp_pop(bp);
    if (!routed) {
        gx_bbx_hint = NULL;
        return 0;
    }
    void** bbx = gx_bbx_hint;
    gx_bbx_hint = NULL;
    if (__builtin_expect(gx_bbox_active || s_bref_on, 0)) {
        vsh_bbox(bbx, v, d, nd);
    }
    if (GXW.cull == GX_CULL_ALL) {
        return 1; /* every triangle culled */
    }
    if (__builtin_expect(gx_split_dbg != 0, 0) && vsh_split_dbg(s, nverts)) {
        return 1;
    }
    u32 scales = s->posk;
    for (int u = 0; u < 3; u++) {
        u8 a = s_vsh_unit_attr[u];
        u32 slot = a < 8 ? s->attr_slot[a] : 0xFF;
        scales |= (slot < 3 ? PLAT_VSH_UNIT(slot, s->slot_k[slot]) : PLAT_VSH_UNIT(3, 0)) << (8 + 8 * u);
    }
    bp = gx_bp_push(GBP_ROWS);
    if (s_vsh_lit) {
        GX_B2(W_LIGHT, plat_gpu_vsh_light(&s_vsh_light, s_vsh_light_id));
    }
    GX_B2(W_CONST, plat_gpu_vsh_const(&s_vsh_const, s_vsh_const_id));
    gx_bp_pop(bp);
    bp = gx_bp_push(GBP_EMIT);
    if (s->lidx != NULL) {
        GX_B2(M_DRAWL, plat_gpu_vsh_drawl(gx_vsh_stream_base(s), s->layout, scales, vsh_cull(), s->lidx, s->nidx)); /* drawn in place */
    } else {
        GX_B2(M_DRAW, plat_gpu_vsh_draw(gx_vsh_stream_base(s), s->layout, scales, vsh_cull(), s->idx, s->nidx));
    }
    gx_bp_pop(bp);
    if (__builtin_expect(s_vsh_emu, 0) && v != NULL) {
        vsh_emu_checks(v, d, nd);
    }
    gx_vsh_last = (GxVshLast){(u8)(!gx_bbox_active && !s_bref_on && !s_dump),
                              {s_vsh_unit_attr[0], s_vsh_unit_attr[1], s_vsh_unit_attr[2]},
                              gx_vsh_stream_base(s), s->layout, scales, vsh_cull()};
    gx_vsh_count_shader(nverts, s->nidx);
    gx_stat_draws++;
    fog_count(1);
    return 1;
}

void gx_draw_vertices(u8 prim, const GxVertex* v, u32 n) {
    if (n == 0) {
        return;
    }
    if (gx_split_game() && gx_split_verts(prim, v, n)) {
        return; /* gxsplit: the vertices (copied) through the ring */
    }
    gx_batch_flush(); /* an open batch's draws come before this one */
    ensure_state();
    if (__builtin_expect(gx_split_dbg != 0, 0)) {
        if (gx_split_dbg & 2) {
            gx_sc.b_verts++;
        }
        if (gx_split_dbg & 1) {
            return; /* gxwords */
        }
    }
    if (gx_vsh_on && !gx_vsh_noted) {
        int in_list = gx_pipe_in_list();
        int pal = GXW.vtx_desc[GX_VA_PNMTXIDX] != GX_NONE;
        if (!pal || gx_opt_vshpal) {
            /* immediate mode, or a display list being decoded (first call, changed, uncached): the shader
             * path from this frame's ring when the draw and its group can take it. Known across frames by
             * the code that began it, or by the list (as its cached hits are). With per-vertex matrices
             * (gxvshpal), when the groups of all its matrices take it. */
            if (empty_target()) {
                return;
            }
            const void* ident = gx_begin_caller;
            u32 ident_n = 0xFFFFFFFFu;
            if (in_list) {
                gx_pipe_cur_list(&ident, &ident_n);
            }
            if (pal ? draw_vsh_pal(prim, v, n, ident, ident_n, !in_list)
                    : draw_vsh_imm(prim, v, n, ident, ident_n, !in_list)) {
                return;
            }
            gx_draw_vertices_cpu(prim, v, n);
            return;
        }
        /* a draw only the CPU path makes (a decoded list, per-vertex matrices): its group goes to the CPU */
        u32 why = in_list ? GXV_R_MISS : GXV_R_IMM;
        if (GXW.vtx_desc[GX_VA_PNMTXIDX] != GX_NONE) {
            u32 seen = 0;
            for (u32 i = 0; i < n; i++) {
                seen |= 1u << (v[i].pnmtx % GX_POS_MTX_COUNT);
            }
            for (u32 m = 0; m < GX_POS_MTX_COUNT; m++) {
                if (seen >> m & 1) {
                    gx_vsh_route(m, why | GXV_R_PNMTXIDX, NULL, 0, n, !in_list);
                }
            }
        } else {
            gx_vsh_route(v[0].pnmtx, why, NULL, 0, n, !in_list);
        }
    }
    gx_draw_vertices_cpu(prim, v, n);
}

/* The CPU path of a draw routed already (gx_draw_vertices, gx_draw_imm_route). */
void gx_draw_vertices_cpu(u8 prim, const GxVertex* v, u32 n) {
    if (empty_target()) {
        return;
    }
    u64 t1 = GX_PERF_T();
    for (u32 i = 0; i < n; i++) {
        transform(&v[i], &s_out[i]);
    }
    bbox_draw_out(s_out, n);
    if (gx_bbox_active) {
        s_bx.cpu_draws++; /* the box came with the CPU transform */
        s_bx.cpu_verts += n;
    }
    if (gx_perf_on > 0) {
        u64 t2 = plat_ticks();
        gx_perf.t_xform += t2 - t1;
        perf_draw(prim, v, n);
        for (u32 i = 0; i < n; i++) {
            gx_perf.v_behind += !s_out[i].front;
        }
        t1 = t2;
    }
    u32 max_tris;
    switch (prim) {
    case GX_QUADS: max_tris = n / 4 * 2; break;
    case GX_TRIANGLES: max_tris = n / 3; break;
    case GX_TRIANGLESTRIP:
    case GX_TRIANGLEFAN: max_tris = n >= 3 ? n - 2 : 0; break;
    case GX_LINES: max_tris = n / 2 * 2; break;
    case GX_LINESTRIP: max_tris = n >= 2 ? (n - 1) * 2 : 0; break;
    default: max_tris = n * 2; break; /* points */
    }
    if (max_tris == 0) {
        return;
    }
    s_tri_out = plat_gpu_alloc_vertices(max_tris * 3);
    if (s_tri_out == NULL) {
        return; /* larger than the vertex arena (logged) */
    }
    if (s_dump) {
        /* switch gxdump=N: the draws of game frame N; a run of draws with the same matrix and texture is one line */
        const GxTexObj* t0 = s_units > 0 && GXW.tex_map_valid[s_unit_map[0]] ? &GXW.tex_map[s_unit_map[0]] : NULL;
        static const void* last_img;
        static f32 last_m[3][4];
        static u32 run;
        const void* img = t0 ? t0->image : NULL;
        if (img == last_img && memcmp(last_m, GXW.pos_mtx[v[0].pnmtx % GX_POS_MTX_COUNT], sizeof(last_m)) == 0) {
            run++;
            goto dumped;
        }
        if (run > 0) {
            PLOG_I("gxdump   (+%lu draws alike)", (unsigned long)run);
        }
        run = 0;
        last_img = img;
        memcpy(last_m, GXW.pos_mtx[v[0].pnmtx % GX_POS_MTX_COUNT], sizeof(last_m));
        PLOG_I("gxdump prim %02x n %lu units %d stages %d tev %d tex0 %p fmt %d %dx%d clip %.2f %.2f %.2f %.2f "
               "col %02x%02x%02x%02x blend %d zc %d atest %d chans %d map %d from %p draw %lu",
               prim, (unsigned long)n, s_units, s_state.num_stages, GXW.num_tev, t0 ? t0->image : NULL,
               t0 ? t0->format : -1, t0 ? t0->width : 0, t0 ? t0->height : 0, (double)s_out[0].v.pos[0],
               (double)s_out[0].v.pos[1], (double)s_out[0].v.pos[2], (double)s_out[0].v.pos[3], s_out[0].v.color[0],
               s_out[0].v.color[1], s_out[0].v.color[2], s_out[0].v.color[3], s_state.blend_mode,
               s_state.color_write, s_state.alpha_test_enable, GXW.num_chans, s_units > 0 ? s_unit_map[0] : -1,
               gx_begin_caller, (unsigned long)gx_stat_draws);
        const f32(*m)[4] = GXW.pos_mtx[v[0].pnmtx % GX_POS_MTX_COUNT];
        PLOG_I("gxdump   v0 %.2f %.2f %.2f mtx[%d] %.3f %.3f %.3f %.2f / %.3f %.3f %.3f %.2f / %.3f %.3f %.3f %.2f",
               (double)v[0].pos[0], (double)v[0].pos[1], (double)v[0].pos[2], v[0].pnmtx, (double)m[0][0],
               (double)m[0][1], (double)m[0][2], (double)m[0][3], (double)m[1][0], (double)m[1][1], (double)m[1][2],
               (double)m[1][3], (double)m[2][0], (double)m[2][1], (double)m[2][2], (double)m[2][3]);
    }
dumped:
    s_tri_n = 0;
    f32 lw = GXW.line_width / 6.0f;
    switch (prim) {
    case GX_QUADS:
        for (u32 i = 0; i + 3 < n; i += 4) {
            tri(&s_out[i], &s_out[i + 1], &s_out[i + 2]);
            tri(&s_out[i], &s_out[i + 2], &s_out[i + 3]);
        }
        break;
    case GX_TRIANGLES:
        for (u32 i = 0; i + 2 < n; i += 3) {
            tri(&s_out[i], &s_out[i + 1], &s_out[i + 2]);
        }
        break;
    case GX_TRIANGLESTRIP:
        for (u32 i = 0; i + 2 < n; i++) {
            if (i & 1) {
                tri(&s_out[i + 1], &s_out[i], &s_out[i + 2]);
            } else {
                tri(&s_out[i], &s_out[i + 1], &s_out[i + 2]);
            }
        }
        break;
    case GX_TRIANGLEFAN:
        for (u32 i = 1; i + 1 < n; i++) {
            tri(&s_out[0], &s_out[i], &s_out[i + 1]);
        }
        break;
    case GX_LINES:
        for (u32 i = 0; i + 1 < n; i += 2) {
            line(&s_out[i], &s_out[i + 1], lw);
        }
        break;
    case GX_LINESTRIP:
        for (u32 i = 0; i + 1 < n; i++) {
            line(&s_out[i], &s_out[i + 1], lw);
        }
        break;
    default: /* points: small screen-space squares */
        for (u32 i = 0; i < n; i++) {
            Out b = s_out[i];
            b.wx += lw;
            line(&s_out[i], &b, lw);
        }
        break;
    }
    plat_gpu_draw(s_tri_out, s_tri_n); /* with 0 (all culled) it only gives the vertices back */
    if (s_tri_n > 0) {
        gx_stat_draws++;
        fog_count(1);
        gx_stat_cpu_draws++; /* switch gxown: the CPU path's share */
        gx_stat_vertices += s_tri_n;
    }
    if (gx_perf_on > 0) {
        gx_perf.t_emit += plat_ticks() - t1;
        if (prim == GX_LINES || prim == GX_LINESTRIP || prim == GX_POINTS) {
            gx_perf.lines += s_tri_n / 6;
        } else {
            gx_perf.tris_out += s_tri_n / 3;
            gx_perf.tris_culled += max_tris - s_tri_n / 3;
        }
    }
}

void gx_draw_frame_begin(void) {
    PLAT_OWNER("gx_draw_frame_begin");
    static u32 frame;
    static int dump_at = -1;
    static int copy_from, copy_left, copy_stride = 1, copy_seen; /* switch gxdumpcopy=N,K[,S] */
    if (dump_at < 0) {
        char buf[32];
        dump_at = plat_switch_int("gxdump", 0);
        if (plat_switch_value("gxdumpcopy", buf, sizeof(buf))) {
            sscanf(buf, "%d,%d,%d", &copy_from, &copy_left, &copy_stride);
            if (copy_stride < 1) {
                copy_stride = 1;
            }
        }
    }
    frame++;
    s_dump = dump_at > 0 && frame == (u32)dump_at;
    if (s_dump) {
        PLOG_I("gxdump: frame %lu", (unsigned long)frame);
    }
    /* gxdumpcopy=N,K: from frame N, the next K frames that follow a frame with an EFB copy (GXCopyTex) are dumped
     * and their picture saved as shots/dumpFFFFF.ppm; no frame number needed for a copy-dependent effect */
    if (copy_left > 0 && copy_from > 0 && frame >= (u32)copy_from && gx_stat_copies > 0 && copy_seen++ % copy_stride == 0) {
        s_dump = 1;
        copy_left--;
        char path[32];
        snprintf(path, sizeof(path), "shots/dump%05lu.ppm", (unsigned long)frame);
        PLOG_I("gxdump: frame %lu present %lu (copy-triggered, %d left)", (unsigned long)frame,
               (unsigned long)plat_gpu_present_count(), copy_left);
        plat_gpu_shot(path);
    }
    if (gx_vsh_on) {
        gx_vsh_frame();
    }
    gx_perf_frame();
    gx_stat_draws_done += gx_stat_draws;
    gx_stat_draws = gx_stat_vertices = gx_stat_copies = 0;
    s_built_version = 0xFFFFFFFFu; /* every frame starts with a full state */
    GXWD = GXD_ALL;
    s_vsh_dirty = GXD_ALL;
}

/* ---- Compiled TEV setups, kept (gxstatecache) ----
 * gx_tev_compile is a function of the stages in use (GXW.tev[0 .. num_tev)), the four TEV registers, the four
 * konst colours, the swap table and the texture unit each stage samples (gx_unit_of_stage); the game's override
 * (gx_tev_game_override) reads a subset of the same. Its result is the combiner part of the PICA state: the six
 * stages, their count and the buffer inputs. The key holds all of those bytes and is compared in full on a hit,
 * so a reused result is the compile's result for the same input. Direct-mapped, two probes; a setup of more
 * stages than the key holds is compiled every time. gxstatecache=2 (verify, Debug mode) compiles every hit again
 * and compares. */
#define TEVM_SLOTS 512
#define TEVM_KEY 320
#define TEVM_OUT offsetof(PlatGpuState, buffer_color)
typedef struct {
    u32 hash;
    u16 klen;
    u8 used, pad;
    u8 key[TEVM_KEY];
    u8 out[TEVM_OUT];
} TevMemo;
static TevMemo* s_tevm;
static u32 s_tevm_hits, s_tevm_misses, s_tevm_big, s_tevm_bad;

void gx_tev_compile_memo(PlatGpuState* st) {
    if (s_tevm == NULL) {
        s_tevm = calloc(TEVM_SLOTS, sizeof(TevMemo));
        if (s_tevm == NULL) {
            gx_tev_compile(st);
            return;
        }
    }
    u8 key[TEVM_KEY];
    u32 n = GXW.num_tev ? GXW.num_tev : 1;
    if (n > 16) {
        n = 16;
    }
    u32 klen = 4 + n * sizeof(GXW.tev[0]) + sizeof(GXW.tev_reg) + sizeof(GXW.tev_kcolor) + sizeof(GXW.swap_table) + n;
    if (klen > TEVM_KEY) {
        s_tevm_big++;
        gx_tev_compile(st);
        return;
    }
    u8* k = key;
    k[0] = GXW.num_tev;
    k[1] = k[2] = k[3] = 0;
    k += 4;
    memcpy(k, GXW.tev, n * sizeof(GXW.tev[0]));
    k += n * sizeof(GXW.tev[0]);
    memcpy(k, GXW.tev_reg, sizeof(GXW.tev_reg));
    k += sizeof(GXW.tev_reg);
    memcpy(k, GXW.tev_kcolor, sizeof(GXW.tev_kcolor));
    k += sizeof(GXW.tev_kcolor);
    memcpy(k, GXW.swap_table, sizeof(GXW.swap_table));
    k += sizeof(GXW.swap_table);
    for (u32 i = 0; i < n; i++) {
        *k++ = (u8)gx_unit_of_stage[i];
    }
    u32 h = gx_hash32(key, klen, 0x7E5Du);
    TevMemo* m = NULL;
    for (u32 p = 0; p < 2; p++) {
        TevMemo* c = &s_tevm[(h + p * 0x9E37u) & (TEVM_SLOTS - 1)];
        if (c->used && c->hash == h && c->klen == klen && gx_mem_equal(c->key, key, klen)) {
            m = c;
            break;
        }
    }
    if (m != NULL) {
        s_tevm_hits++;
        if (gx_opt_statecache == 2) {
            PlatGpuState chk;
            memset(&chk, 0, sizeof(chk));
            gx_tev_compile(&chk);
            if (!gx_mem_equal(&chk, m->out, TEVM_OUT)) {
                if (s_tevm_bad++ == 0) {
                    PLOG_W("gxstatecache verify: a kept TEV result differs from a fresh compile (%u GX stages)", GXW.num_tev);
                }
                memcpy(m->out, &chk, TEVM_OUT);
            }
        }
        memcpy(st, m->out, TEVM_OUT);
        return;
    }
    s_tevm_misses++;
    /* compiled into a clean state, so the kept bytes do not depend on what the caller's state held */
    PlatGpuState fresh;
    memset(&fresh, 0, sizeof(fresh));
    gx_tev_compile(&fresh);
    memcpy(st, &fresh, TEVM_OUT);
    m = &s_tevm[h & (TEVM_SLOTS - 1)];
    if (m->used) {
        TevMemo* alt = &s_tevm[(h + 0x9E37u) & (TEVM_SLOTS - 1)];
        if (!alt->used) {
            m = alt;
        }
    }
    m->used = 1;
    m->hash = h;
    m->klen = (u16)klen;
    memcpy(m->key, key, klen);
    memcpy(m->out, &fresh, TEVM_OUT);
}

void gx_tev_memo_log(u32 frames, u32 dda_skipped, u32 dda_calls) {
    u32 f = frames ? frames : 1;
    /* One line: the state-call filter (calls that returned early) and the kept TEV setups. */
    PLOG_I("gxthread   statecache: %lu of %lu applied state calls per frame returned early (unchanged) | TEV setups per "
           "frame: %lu reused, %lu compiled, %lu too long for the key; verify mismatches %lu (total)",
           (unsigned long)(dda_skipped / f), (unsigned long)(dda_calls / f), (unsigned long)(s_tevm_hits / f),
           (unsigned long)(s_tevm_misses / f), (unsigned long)(s_tevm_big / f), (unsigned long)s_tevm_bad);
    s_tevm_hits = s_tevm_misses = s_tevm_big = 0;
}
