/* GX vertex pipe, primitives and display lists.
 *
 * Vertex data reaches the GPU three ways on the GameCube, all handled here:
 *   1. GXBegin, then GXPosition/GXColor/GXTexCoord calls or direct writes to
 *      GXWGFifo, then GXEnd. On ports each write fills one 8-byte slot of
 *      the pipe (GXVert.h); GXEnd decodes the slots with the vertex format.
 *   2. GXCallDisplayList on display lists from the disc (map meshes): the
 *      GameCube's big-endian command stream (primitive opcodes with vertex
 *      data, NOPs, register loads).
 *   3. GXCallDisplayList on display lists the game recorded between
 *      GXBeginDisplayList and GXEndDisplayList. They are written in the same
 *      GameCube encoding, so they fit the game's buffers and can be copied
 *      like the originals; GX state calls inside them are stored as port
 *      opcodes (0xC0..0xFF, unused by the GameCube) and replayed in order.
 * Raw commands written with GXCmd/GXParam outside a primitive (DEMOInit's
 * performance-counter setup) are parsed from the pipe like a display list.
 *
 * Array data (GXSetArray) is native-endian on the port: the game writes
 * its own arrays natively and the disc loaders swap file arrays at load.
 */
#include <stdlib.h>
#include <string.h>

#include "gx_bigmem.h"
#include "gx_internal.h"
#include "gx_nspr_run.h"
#include "plat/memstable.h"
#include "plat/plat.h"

#define PIPE_SLOTS (64 * 1024)

static PPCWGPipe* s_pipe; /* PIPE_SLOTS, heap (gx_bigmem.h); set by gx_pipe_alloc */
volatile PPCWGPipe* port_gx_wg_ptr;
volatile PPCWGPipe* port_gx_wg_end;

/* current primitive */
static int s_in_begin;
static u8 s_prim, s_fmt;
static u16 s_nverts;

/* display list recording */
static u8* s_dl_buf;
static u32 s_dl_size, s_dl_used;
static int s_dl_overflow;

#define VERTS_MAX 4096
static GxVertex* s_verts; /* VERTS_MAX, heap */

/* Lists are recorded by the game thread; a translating thread is never inside one. */
int gx_dl_recording(void) { return s_dl_buf != NULL; }

void gx_dl_put(const void* bytes, u32 n) {
    if (s_dl_used + n > s_dl_size) {
        s_dl_overflow = 1;
        return;
    }
    memcpy(s_dl_buf + s_dl_used, bytes, n);
    s_dl_used += n;
}

/* ---- Readers: pipe slots (native) or display-list bytes (big-endian) ---- */

typedef struct {
    const PPCWGPipe* slot; /* pipe mode */
    const u8* p;           /* byte mode */
    const u8* end;
} Reader;

static inline u32 rd_u8(Reader* r) {
    if (r->slot) {
        return (r->slot++)->u8;
    }
    if (r->p + 1 > r->end) {
        return 0;
    }
    return *r->p++;
}

static inline u32 rd_u16(Reader* r) {
    if (r->slot) {
        return (r->slot++)->u16;
    }
    if (r->p + 2 > r->end) {
        r->p = r->end;
        return 0;
    }
    u32 v = (u32)r->p[0] << 8 | r->p[1];
    r->p += 2;
    return v;
}

static inline u32 rd_u32(Reader* r) {
    if (r->slot) {
        return (r->slot++)->u32;
    }
    if (r->p + 4 > r->end) {
        r->p = r->end;
        return 0;
    }
    u32 v = (u32)r->p[0] << 24 | (u32)r->p[1] << 16 | (u32)r->p[2] << 8 | r->p[3];
    r->p += 4;
    return v;
}

static inline f32 rd_f32(Reader* r) {
    if (r->slot) {
        return (r->slot++)->f32;
    }
    union {
        u32 u;
        f32 f;
    } c;
    c.u = rd_u32(r);
    return c.f;
}

/* One numeric component of `type` (GX_U8..GX_F32), dequantized by frac. */
static inline f32 rd_comp(Reader* r, u8 type, f32 scale) {
    switch (type) {
    case GX_U8: return (f32)(u8)rd_u8(r) * scale;
    case GX_S8: return (f32)(s8)rd_u8(r) * scale;
    case GX_U16: return (f32)(u16)rd_u16(r) * scale;
    case GX_S16: return (f32)(s16)rd_u16(r) * scale;
    default: return rd_f32(r);
    }
}

/* The same from native array memory. */
static inline f32 mem_comp(const u8* p, u8 type, f32 scale, u32 i) {
    switch (type) {
    case GX_U8: return (f32)((const u8*)p)[i] * scale;
    case GX_S8: return (f32)((const s8*)p)[i] * scale;
    case GX_U16: return (f32)((const u16*)p)[i] * scale;
    case GX_S16: return (f32)((const s16*)p)[i] * scale;
    default: return ((const f32*)p)[i];
    }
}

static GXColor color_from_bits(u8 type, u32 v) {
    GXColor c;
    switch (type) {
    case GX_RGB565:
        c.r = (u8)((v >> 11 & 31) * 255 / 31);
        c.g = (u8)((v >> 5 & 63) * 255 / 63);
        c.b = (u8)((v & 31) * 255 / 31);
        c.a = 255;
        break;
    case GX_RGB8:
    case GX_RGBX8:
        c.r = (u8)(v >> 24);
        c.g = (u8)(v >> 16);
        c.b = (u8)(v >> 8);
        c.a = 255;
        break;
    case GX_RGBA4:
        c.r = (u8)((v >> 12 & 15) * 17);
        c.g = (u8)((v >> 8 & 15) * 17);
        c.b = (u8)((v >> 4 & 15) * 17);
        c.a = (u8)((v & 15) * 17);
        break;
    case GX_RGBA6:
        c.r = (u8)((v >> 18 & 63) * 255 / 63);
        c.g = (u8)((v >> 12 & 63) * 255 / 63);
        c.b = (u8)((v >> 6 & 63) * 255 / 63);
        c.a = (u8)((v & 63) * 255 / 63);
        break;
    default: /* RGBA8 */
        c.r = (u8)(v >> 24);
        c.g = (u8)(v >> 16);
        c.b = (u8)(v >> 8);
        c.a = (u8)v;
        break;
    }
    return c;
}

/* Direct color: the component layout depends on the type. */
static GXColor rd_color(Reader* r, u8 type) {
    switch (type) {
    case GX_RGB565:
    case GX_RGBA4: return color_from_bits(type, rd_u16(r));
    case GX_RGB8: {
        /* three byte writes (GXColor3u8) or bytes in a list */
        u32 v = rd_u8(r) << 24;
        v |= rd_u8(r) << 16;
        v |= rd_u8(r) << 8;
        return color_from_bits(type, v);
    }
    case GX_RGBA6: {
        u32 v = rd_u8(r) << 16;
        v |= rd_u8(r) << 8;
        v |= rd_u8(r);
        return color_from_bits(type, v);
    }
    default: {
        /* RGBX8/RGBA8: four bytes (GXColor4u8; the port's GXColor1u32 writes
         * four byte slots too) */
        u32 v = rd_u8(r) << 24;
        v |= rd_u8(r) << 16;
        v |= rd_u8(r) << 8;
        v |= rd_u8(r);
        return color_from_bits(type, v);
    }
    }
}

static GXColor mem_color(const u8* p, u8 type) {
    /* Arrays are native memory written by the game (or swapped at load):
     * byte-ordered formats are plain bytes, 16-bit formats native u16. */
    switch (type) {
    case GX_RGB565:
    case GX_RGBA4: return color_from_bits(type, *(const u16*)p);
    case GX_RGB8:
    case GX_RGBX8:
    case GX_RGBA8: return color_from_bits(type, (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]);
    case GX_RGBA6: return color_from_bits(type, (u32)p[0] << 16 | (u32)p[1] << 8 | p[2]);
    default: return color_from_bits(type, 0xFFFFFFFFu);
    }
}

static inline u32 rd_index(Reader* r, u8 type) { return type == GX_INDEX8 ? rd_u8(r) : rd_u16(r); }

/* 1 / 2^frac, exact: the float's bits are (127 - frac) << 23 (a normal power of two for frac 0..31). */
static inline f32 frac_scale(u8 frac) {
    union { u32 u; f32 f; } c;
    c.u = (u32)(127 - (frac & 31)) << 23;
    return c.f;
}

/* Decodes one vertex in format `fmt` under vertex state g. */
static inline __attribute__((always_inline)) void read_vertex_g(Reader* r, u8 fmt, GxVertex* v, const GxState* g) {
    const GxAttrFmt* vat = g->vat[fmt];
    v->pnmtx = (u8)g->cur_pnmtx;
    memcpy(v->texmtx, g->cur_texmtx, sizeof(v->texmtx));
    v->has_nrm = 0;
    v->clr[0] = v->clr[1] = (GXColor){255, 255, 255, 255};

    if (g->vtx_desc[GX_VA_PNMTXIDX] != GX_NONE) {
        v->pnmtx = (u8)(rd_u8(r) / 3);
    }
    for (int t = 0; t < 8; t++) {
        if (g->vtx_desc[GX_VA_TEX0MTXIDX + t] != GX_NONE) {
            v->texmtx[t] = (u8)rd_u8(r);
        }
    }
    /* position */
    {
        u8 d = g->vtx_desc[GX_VA_POS];
        const GxAttrFmt* f = &vat[GX_VA_POS];
        int n = f->cnt == GX_POS_XY ? 2 : 3;
        f32 sc = f->type == GX_F32 ? 1.0f : frac_scale(f->frac);
        v->pos[2] = 0.0f;
        if (d == GX_DIRECT) {
            for (int i = 0; i < n; i++) {
                v->pos[i] = rd_comp(r, f->type, sc);
            }
        } else if (d != GX_NONE) {
            u32 idx = rd_index(r, d);
            if (gx_dlc_capturing) {
                gx_dlc_track(GX_VA_POS, idx);
            }
            const u8* p = g->array_base[GX_VA_POS] + idx * g->array_stride[GX_VA_POS];
            for (int i = 0; i < n; i++) {
                v->pos[i] = mem_comp(p, f->type, sc, (u32)i);
            }
        }
    }
    /* normal (NBT: normal, binormal, tangent; only the normal is used) */
    {
        u8 d = g->vtx_desc[GX_VA_NRM] != GX_NONE ? g->vtx_desc[GX_VA_NRM] : g->vtx_desc[GX_VA_NBT];
        if (d != GX_NONE) {
            const GxAttrFmt* f = &vat[GX_VA_NRM];
            int vecs = f->cnt == GX_NRM_XYZ ? 1 : 3;
            f32 sc = f->type == GX_S8 ? 1.0f / 64.0f : f->type == GX_S16 ? 1.0f / 16384.0f : 1.0f;
            v->has_nrm = 1;
            if (d == GX_DIRECT) {
                for (int k = 0; k < vecs; k++) {
                    f32 c[3];
                    for (int i = 0; i < 3; i++) {
                        c[i] = rd_comp(r, f->type, sc);
                    }
                    if (k == 0) {
                        memcpy(v->nrm, c, sizeof(c));
                    }
                }
            } else {
                int per_vec_index = f->cnt == GX_NRM_NBT3;
                u32 idx = rd_index(r, d);
                if (gx_dlc_capturing) {
                    gx_dlc_track(GX_VA_NRM, idx); /* only the first vector is read from the array */
                }
                for (int k = 0; k < vecs; k++) {
                    if (k > 0 && per_vec_index) {
                        idx = rd_index(r, d);
                    }
                    const u8* p = g->array_base[GX_VA_NRM] + idx * g->array_stride[GX_VA_NRM];
                    if (k == 0) {
                        for (int i = 0; i < 3; i++) {
                            v->nrm[i] = mem_comp(p, f->type, sc, (u32)i);
                        }
                    }
                }
            }
        }
    }
    /* colors */
    for (int c = 0; c < 2; c++) {
        u8 d = g->vtx_desc[GX_VA_CLR0 + c];
        const GxAttrFmt* f = &vat[GX_VA_CLR0 + c];
        if (d == GX_DIRECT) {
            v->clr[c] = rd_color(r, f->type);
        } else if (d != GX_NONE) {
            u32 idx = rd_index(r, d);
            if (gx_dlc_capturing) {
                gx_dlc_track(GX_VA_CLR0 + c, idx);
            }
            v->clr[c] = mem_color(g->array_base[GX_VA_CLR0 + c] + idx * g->array_stride[GX_VA_CLR0 + c], f->type);
        }
        if (f->cnt == GX_CLR_RGB) {
            v->clr[c].a = 255;
        }
    }
    /* texture coordinates */
    for (int t = 0; t < 8; t++) {
        u8 d = g->vtx_desc[GX_VA_TEX0 + t];
        if (d == GX_NONE) {
            v->tex[t][0] = v->tex[t][1] = 0.0f;
            continue;
        }
        const GxAttrFmt* f = &vat[GX_VA_TEX0 + t];
        int n = f->cnt == GX_TEX_S ? 1 : 2;
        f32 sc = f->type == GX_F32 ? 1.0f : frac_scale(f->frac);
        v->tex[t][1] = 0.0f;
        if (d == GX_DIRECT) {
            for (int i = 0; i < n; i++) {
                v->tex[t][i] = rd_comp(r, f->type, sc);
            }
        } else {
            u32 idx = rd_index(r, d);
            if (gx_dlc_capturing) {
                gx_dlc_track(GX_VA_TEX0 + t, idx);
            }
            const u8* p = g->array_base[GX_VA_TEX0 + t] + idx * g->array_stride[GX_VA_TEX0 + t];
            for (int i = 0; i < n; i++) {
                v->tex[t][i] = mem_comp(p, f->type, sc, (u32)i);
            }
        }
    }
}

static void read_vertex(Reader* r, u8 fmt, GxVertex* v) { read_vertex_g(r, fmt, v, &gx); }

/* ---- Immediate primitives: pipe writes straight into the ring's PICA layout (gximmdirect) ----
 * A plan of steps is built once per primitive from the vertex description and
 * format, then run per vertex over the slots. Each step reads what read_vertex
 * reads and converts it with the same expressions, so the bytes equal those
 * gx_vsh_imm_write makes from read_vertex's GxVertex. */
/* ImmStep, IS_*: gx_internal.h (the c2par conversion job carries steps) */

static u32 s_imm_stride_c;
static int32_t s_imm_off_c[6];

static inline u32 slot_index(const PPCWGPipe** sl, int idx16) {
    const PPCWGPipe* p = (*sl)++;
    return idx16 ? p->u16 : p->u8;
}

static inline f32 slot_comp(const PPCWGPipe* p, u8 type, f32 scale) {
    switch (type) {
    case GX_U8: return (f32)(u8)p->u8 * scale;
    case GX_S8: return (f32)(s8)p->u8 * scale;
    case GX_U16: return (f32)(u16)p->u16 * scale;
    case GX_S16: return (f32)(s16)p->u16 * scale;
    default: return p->f32;
    }
}

static inline void put_color(u8* o, GXColor c, int rgb) {
    o[0] = c.r;
    o[1] = c.g;
    o[2] = c.b;
    o[3] = rgb ? 255 : c.a;
}

static void imm_layout_c(void) {
    if (s_imm_stride_c == 0) {
        s_imm_stride_c = gx_vsh_imm_layout(s_imm_off_c);
    }
}

/* A primitive's plan: built from the vertex description and the format's attribute formats only (the array bases
 * and strides of its indexed steps are taken from the state at each primitive), so it is kept and used again while
 * those bytes are the same. */
typedef struct {
    const GxState* g; /* NULL: empty */
    u64 ok_ver;       /* gx_vdesc_ver of g's state when the plan last matched it (0: not since it was built) */
    u8 fmt, ns, vs;
    u8 vd[GX_VA_MAX_ATTR];
    GxAttrFmt vat[GX_VA_MAX_ATTR];
    u8 idx_attr[24]; /* the array of an indexed step, 0xFF for the others */
    u8 tmpl[64];     /* the vertex every step writes into */
    u8 attr_slot[8];
    u32 vwhy; /* gximmfl: the vertex description's GXV_R_* bits (gx_vsh_imm_vtx_reasons) */
    u8 nfill;
    u8 fill_w[16];  /* the template's words no step writes */
    u32 fill_v[16];
    ImmStep st[24];
} ImmPlan;
#define IMM_PLANS 4
static ImmPlan s_plans[2][IMM_PLANS]; /* per thread (the translating thread, the other), as gx_imm_verify's */
static u32 s_plan_next[2];

static void imm_plan_build(const GxState* g, u8 fmt, ImmPlan* pl) {
    const int32_t* off = s_imm_off_c;
    const u8* d = g->vtx_desc;
    const GxAttrFmt* vat = g->vat[fmt];
    ImmStep* st = pl->st;
    u8* attr_slot = pl->attr_slot;
    u32 ns = 0;
    /* the vertex every step writes into: white colour, zero texture slots, the normal (0, 0, 1) when there is none */
    u8* tmpl = pl->tmpl;
    memset(tmpl, 0, sizeof(pl->tmpl));
    tmpl[off[1]] = tmpl[off[1] + 1] = tmpl[off[1] + 2] = tmpl[off[1] + 3] = 255;
    u32 skip = 0;
#define FLUSH_SKIP()                                                                                                   \
    do {                                                                                                               \
        if (skip != 0) {                                                                                               \
            st[ns++] = (ImmStep){IS_SKIP, 0, (u8)skip, 0, 0, 0, 0, 0.0f, NULL, 0};                                     \
            skip = 0;                                                                                                  \
        }                                                                                                              \
    } while (0)
    if (d[GX_VA_PNMTXIDX] != GX_NONE) {
        skip++;
    }
    for (int t = 0; t < 8; t++) {
        skip += d[GX_VA_TEX0MTXIDX + t] != GX_NONE;
    }
    /* position */
    {
        u8 dp = d[GX_VA_POS];
        const GxAttrFmt* f = &vat[GX_VA_POS];
        u8 cnt = f->cnt == GX_POS_XY ? 2 : 3;
        f32 sc = f->type == GX_F32 ? 1.0f : frac_scale(f->frac);
        if (dp == GX_DIRECT) {
            FLUSH_SKIP();
            st[ns++] = (ImmStep){IS_COMP, f->type, cnt, 0, (s16)off[0], 0, 0, sc, NULL, 0};
        } else if (dp != GX_NONE) {
            FLUSH_SKIP();
            st[ns++] = (ImmStep){IS_COMP_IDX, f->type,   cnt, dp != GX_INDEX8, (s16)off[0], 0, 0, sc,
                                 g->array_base[GX_VA_POS], g->array_stride[GX_VA_POS]};
        }
    }
    /* normal (only the first vector of NBT is used) */
    {
        u8 dn = d[GX_VA_NRM] != GX_NONE ? d[GX_VA_NRM] : d[GX_VA_NBT];
        if (dn != GX_NONE) {
            const GxAttrFmt* f = &vat[GX_VA_NRM];
            u32 vecs = f->cnt == GX_NRM_XYZ ? 1 : 3;
            f32 sc = f->type == GX_S8 ? 1.0f / 64.0f : f->type == GX_S16 ? 1.0f / 16384.0f : 1.0f;
            FLUSH_SKIP();
            if (dn == GX_DIRECT) {
                st[ns++] = (ImmStep){IS_COMP, f->type, 3, 0, (s16)off[5], 0, 0, sc, NULL, 0};
                skip += (vecs - 1) * 3;
            } else {
                st[ns++] = (ImmStep){IS_COMP_IDX, f->type,   3, dn != GX_INDEX8, (s16)off[5], 0, 0, sc,
                                     g->array_base[GX_VA_NRM], g->array_stride[GX_VA_NRM]};
                skip += f->cnt == GX_NRM_NBT3 ? 2 : 0;
            }
        } else {
            static const f32 up[3] = {0, 0, 1}; /* as the CPU path lights a vertex without a normal */
            memcpy(tmpl + off[5], up, 12);
        }
    }
    /* colours: 0 into the vertex, 1 read and dropped (the shader path has one colour) */
    for (int c = 0; c < 2; c++) {
        u8 dc = d[GX_VA_CLR0 + c];
        const GxAttrFmt* f = &vat[GX_VA_CLR0 + c];
        if (dc == GX_NONE) {
            continue;
        }
        if (c == 1) {
            u8 ty = f->type;
            skip += dc != GX_DIRECT ? 1u : ty == GX_RGB565 || ty == GX_RGBA4 ? 1u : ty == GX_RGB8 || ty == GX_RGBA6 ? 3u : 4u;
            continue;
        }
        FLUSH_SKIP();
        st[ns++] = (ImmStep){dc == GX_DIRECT ? IS_CLR : IS_CLR_IDX,
                             f->type,
                             0,
                             dc != GX_INDEX8,
                             (s16)off[1],
                             f->cnt == GX_CLR_RGB,
                             0,
                             0.0f,
                             g->array_base[GX_VA_CLR0],
                             g->array_stride[GX_VA_CLR0]};
    }
    /* texture coordinates: the first three present attributes take slots 0..2 */
    memset(attr_slot, 0xFF, 8);
    u32 nslots = 0;
    for (int t = 0; t < 8; t++) {
        u8 dt = d[GX_VA_TEX0 + t];
        if (dt == GX_NONE) {
            continue;
        }
        const GxAttrFmt* f = &vat[GX_VA_TEX0 + t];
        u8 cnt = f->cnt == GX_TEX_S ? 1 : 2;
        if (nslots == 3) {
            skip += dt == GX_DIRECT ? cnt : 1u; /* a fourth: never drawn from the ring (GXV_R_SLOTS) */
            continue;
        }
        attr_slot[t] = (u8)nslots;
        f32 sc = f->type == GX_F32 ? 1.0f : frac_scale(f->frac);
        FLUSH_SKIP();
        if (dt == GX_DIRECT) {
            st[ns++] = (ImmStep){IS_COMP, f->type, cnt, 0, (s16)off[2 + nslots], 0, 0, sc, NULL, 0};
        } else {
            st[ns++] = (ImmStep){IS_COMP_IDX, f->type,   cnt, dt != GX_INDEX8, (s16)off[2 + nslots], 0, 0, sc,
                                 g->array_base[GX_VA_TEX0 + t], g->array_stride[GX_VA_TEX0 + t]};
        }
        nslots++;
    }
    FLUSH_SKIP();
#undef FLUSH_SKIP
    /* Each step's first slot in a vertex, and the slots a vertex takes: every step takes a fixed count. */
    u32 vs = 0;
    for (u32 k = 0; k < ns; k++) {
        ImmStep* p = &st[k];
        p->so = (u8)vs;
        switch (p->op) {
        case IS_SKIP:
        case IS_COMP: vs += p->n; break;
        case IS_CLR: {
            u8 ty = p->type;
            vs += ty == GX_RGB565 || ty == GX_RGBA4 ? 1u : ty == GX_RGB8 || ty == GX_RGBA6 ? 3u : 4u;
            break;
        }
        default: vs += 1; break; /* an index */
        }
        /* an indexed step's array, from where it writes */
        u8 a = 0xFF;
        if (p->op == IS_COMP_IDX || p->op == IS_CLR_IDX) {
            if (p->dst == off[0]) {
                a = GX_VA_POS;
            } else if (p->dst == off[5]) {
                a = GX_VA_NRM;
            } else if (p->dst == off[1]) {
                a = GX_VA_CLR0;
            } else {
                for (int t = 0; t < 8; t++) {
                    if (attr_slot[t] < 3 && p->dst == off[2 + attr_slot[t]]) {
                        a = (u8)(GX_VA_TEX0 + t);
                    }
                }
            }
        }
        pl->idx_attr[k] = a;
    }
    /* the template's words no step writes (each step writes whole words: components, a colour) */
    {
        const u32 stride = s_imm_stride_c;
        u32 covered[2] = {0, 0}; /* a bit per word of the vertex (64 bytes at most) */
        for (u32 k = 0; k < ns; k++) {
            const ImmStep* p = &st[k];
            u32 words = p->op == IS_COMP || p->op == IS_COMP_IDX ? p->n : p->op == IS_SKIP ? 0u : 1u;
            for (u32 i = 0; i < words; i++) {
                u32 w = (u32)p->dst / 4u + i;
                covered[w >> 5] |= 1u << (w & 31);
            }
        }
        u32 nf = 0;
        for (u32 w = 0; w < stride / 4u; w++) {
            if (!(covered[w >> 5] >> (w & 31) & 1)) {
                pl->fill_w[nf] = (u8)w;
                __builtin_memcpy(&pl->fill_v[nf], tmpl + w * 4u, 4);
                nf++;
            }
        }
        pl->nfill = (u8)nf;
    }
    pl->vwhy = gx_vsh_imm_vtx_reasons(d);
    pl->g = g;
    pl->fmt = fmt;
    pl->ns = (u8)ns;
    pl->vs = (u8)vs;
    memcpy(pl->vd, d, sizeof(pl->vd));
    memcpy(pl->vat, vat, sizeof(pl->vat));
}

/* The plan of the vertex description and format `fmt` of g (thread set t_): kept, or built now. */
static inline __attribute__((always_inline)) ImmPlan* imm_plan_get(const GxState* g, u8 fmt, int t_) {
    ImmPlan* pl = NULL;
    /* every write to the vertex description or formats of gx bumps its gx_vdesc_ver: a plan that matched the state
     * at this version still does, without the compare of its 104 bytes (2 us a primitive in Azahar) */
    const u64 ver = g == &gx ? gx_vdesc_ver : g == &gx_split_w ? gx_split_w_vdv : 0;
    for (u32 i = 0; ver != 0 && i < IMM_PLANS; i++) {
        ImmPlan* e = &s_plans[t_][i];
        if (e->ok_ver == ver && e->g == g && e->fmt == fmt) {
            pl = e;
            break;
        }
    }
    for (u32 i = 0; pl == NULL && i < IMM_PLANS; i++) {
        ImmPlan* e = &s_plans[t_][i];
        if (e->g == g && e->fmt == fmt && gx_mem_equal(e->vd, g->vtx_desc, sizeof(e->vd)) &&
            gx_mem_equal(e->vat, g->vat[fmt], sizeof(e->vat))) {
            pl = e;
            pl->ok_ver = ver;
        }
    }
    if (pl == NULL) {
        pl = &s_plans[t_][s_plan_next[t_]++ % IMM_PLANS];
        imm_plan_build(g, fmt, pl);
        pl->ok_ver = ver;
    }
    return pl;
}

/* The primitive's n vertices in pipe slots sl through plan pl, into out. */
static inline __attribute__((always_inline)) int imm_run(ImmPlan* pl, const GxState* g, const PPCWGPipe* sl, u32 n,
                                                         u8* out, u8 attr_slot[8]) {
    const u32 stride = s_imm_stride_c;
    ImmStep* st = pl->st;
    const u32 ns = pl->ns, vs = pl->vs;
    for (u32 k = 0; k < ns; k++) {
        u8 a = pl->idx_attr[k];
        if (a != 0xFF) {
            st[k].base = g->array_base[a];
            st[k].stride = g->array_stride[a];
        }
    }
    memcpy(attr_slot, pl->attr_slot, 8);
    /* The template's words that no step writes (the plan's fill list), into every vertex; then step by step over
     * all vertices: the step's kind, type and count are decided once a primitive, not once a vertex. The steps
     * write disjoint bytes of a vertex, so the order changes nothing in the result; each component is converted
     * with read_vertex's expression, and a float component is copied as its bits (a load and store of the f32
     * writes the same bytes). */
    const u32 b2f_ = gx_bp2_begin();
    {
        const u32 nf = pl->nfill;
        const u8* fw = pl->fill_w;
        const u32* fv = pl->fill_v;
        u8* o = out;
        for (u32 v = 0; v < n; v++, o += stride) {
            for (u32 i = 0; i < nf; i++) {
                __builtin_memcpy(o + fw[i] * 4u, &fv[i], 4);
            }
        }
    }
    gx_bp2_end(B2_C_FILL, b2f_);
    for (u32 k = 0; k < ns; k++) {
        const u32 b2s_ = gx_bp2_begin();
        const ImmStep* p = &st[k];
        const PPCWGPipe* s0 = sl + p->so;
        u8* q0 = out + p->dst;
        const int flt = p->type != GX_U8 && p->type != GX_S8 && p->type != GX_U16 && p->type != GX_S16;
        switch (p->op) {
        case IS_SKIP: break;
        case IS_COMP: {
            const u32 cn = p->n;
            if (flt && cn == 3) {
                for (u32 v = 0; v < n; v++, s0 += vs, q0 += stride) {
                    u32 c0 = s0[0].u32, c1 = s0[1].u32, c2 = s0[2].u32;
                    __builtin_memcpy(q0, &c0, 4);
                    __builtin_memcpy(q0 + 4, &c1, 4);
                    __builtin_memcpy(q0 + 8, &c2, 4);
                }
                break;
            }
            if (flt && cn == 2) {
                for (u32 v = 0; v < n; v++, s0 += vs, q0 += stride) {
                    u32 c0 = s0[0].u32, c1 = s0[1].u32;
                    __builtin_memcpy(q0, &c0, 4);
                    __builtin_memcpy(q0 + 4, &c1, 4);
                }
                break;
            }
            for (u32 v = 0; v < n; v++, s0 += vs, q0 += stride) {
                for (u32 i = 0; i < cn; i++) {
                    f32 c = slot_comp(s0 + i, p->type, p->sc);
                    __builtin_memcpy(q0 + i * 4, &c, 4);
                }
            }
            break;
        }
        case IS_COMP_IDX: {
            const u32 cn = p->n;
            const u8* base = p->base;
            const u32 as = p->stride;
            if (flt && (cn == 2 || cn == 3)) {
                /* the index as slot_index reads it: the u16 or u8 view of the slot */
#define IDX_LOOP(IDX)                                                                                                  \
    do {                                                                                                               \
        if (cn == 3) {                                                                                                 \
            for (u32 v = 0; v < n; v++, s0 += vs, q0 += stride) {                                                      \
                const u8* a = base + (u32)(IDX) * as;                                                                  \
                u32 c0, c1, c2;                                                                                        \
                __builtin_memcpy(&c0, a, 4);                                                                           \
                __builtin_memcpy(&c1, a + 4, 4);                                                                       \
                __builtin_memcpy(&c2, a + 8, 4);                                                                       \
                __builtin_memcpy(q0, &c0, 4);                                                                          \
                __builtin_memcpy(q0 + 4, &c1, 4);                                                                      \
                __builtin_memcpy(q0 + 8, &c2, 4);                                                                      \
            }                                                                                                          \
        } else {                                                                                                       \
            for (u32 v = 0; v < n; v++, s0 += vs, q0 += stride) {                                                      \
                const u8* a = base + (u32)(IDX) * as;                                                                  \
                u32 c0, c1;                                                                                            \
                __builtin_memcpy(&c0, a, 4);                                                                           \
                __builtin_memcpy(&c1, a + 4, 4);                                                                       \
                __builtin_memcpy(q0, &c0, 4);                                                                          \
                __builtin_memcpy(q0 + 4, &c1, 4);                                                                      \
            }                                                                                                          \
        }                                                                                                              \
    } while (0)
                if (p->idx16) {
                    IDX_LOOP(s0->u16);
                } else {
                    IDX_LOOP(s0->u8);
                }
#undef IDX_LOOP
                break;
            }
            for (u32 v = 0; v < n; v++, s0 += vs, q0 += stride) {
                u32 i_ = p->idx16 ? s0->u16 : s0->u8;
                const u8* a = base + i_ * as;
                for (u32 i = 0; i < cn; i++) {
                    f32 c = mem_comp(a, p->type, p->sc, i);
                    __builtin_memcpy(q0 + i * 4, &c, 4);
                }
            }
            break;
        }
        case IS_CLR: {
            if (p->type == GX_RGBA8 || p->type == GX_RGBX8) {
                /* four byte writes: rd_color's default case and color_from_bits, without the calls */
                const int opaque = p->rgb || p->type == GX_RGBX8;
                for (u32 v = 0; v < n; v++, s0 += vs, q0 += stride) {
                    q0[0] = s0[0].u8;
                    q0[1] = s0[1].u8;
                    q0[2] = s0[2].u8;
                    q0[3] = opaque ? 255 : s0[3].u8;
                }
                break;
            }
            for (u32 v = 0; v < n; v++, s0 += vs, q0 += stride) {
                Reader r = {s0, NULL, NULL};
                put_color(q0, rd_color(&r, p->type), p->rgb);
            }
            break;
        }
        default: { /* IS_CLR_IDX */
            const u8* base = p->base;
            const u32 as = p->stride;
            if (p->type == GX_RGBA8 || p->type == GX_RGBX8 || p->type == GX_RGB8) {
                /* mem_color's byte order, without the calls: a word copy, alpha 255 when forced */
                const u32 force = p->rgb || p->type != GX_RGBA8 ? 0xFFu << 24 : 0u;
                for (u32 v = 0; v < n; v++, s0 += vs, q0 += stride) {
                    u32 i_ = p->idx16 ? s0->u16 : s0->u8;
                    u32 c;
                    __builtin_memcpy(&c, base + i_ * as, 4);
                    c |= force;
                    __builtin_memcpy(q0, &c, 4);
                }
                break;
            }
            for (u32 v = 0; v < n; v++, s0 += vs, q0 += stride) {
                u32 i_ = p->idx16 ? s0->u16 : s0->u8;
                put_color(q0, mem_color(base + i_ * as, p->type), p->rgb);
            }
            break;
        }
        }
            gx_bp2_end((p->op == IS_COMP || p->op == IS_COMP_IDX) ? B2_C_COMP : B2_C_CLR, b2s_);
    }
    return 1;
}

int gx_imm_convert(const GxState* g, u8 fmt, const PPCWGPipe* sl, u32 n, u8* out, u8 attr_slot[8]) {
    imm_layout_c();
    return imm_run(imm_plan_get(g, fmt, 0), g, sl, n, out, attr_slot);
}

/* gximmfl (gx_draw_imm_fl, the game thread): the plan of gx's vertex class for format fmt, and its eligibility
 * bits (GXV_R_* of the vertex description, computed once when the plan is built). */
u32 gx_imm_plan_slots(void* plan) { return ((ImmPlan*)plan)->vs; }

void* gx_imm_plan(u8 fmt, u32* vwhy) {
    imm_layout_c();
    /* gxsplit: an event's decode reads the words side's copy, with the other plan set */
    ImmPlan* pl = gx_wp == &gx ? imm_plan_get(&gx, fmt, 0) : imm_plan_get(gx_wp, fmt, 1);
    *vwhy = pl->vwhy;
    return pl;
}

/* gximmfl: the primitive through a plan gx_imm_plan gave (gx unchanged since), as gx_imm_convert writes it. */
void gx_imm_convert_plan(void* plan, const PPCWGPipe* sl, u32 n, u8* out, u8 attr_slot[8]) {
    imm_run(plan, gx_wp, sl, n, out, attr_slot);
}

/* ---- c2cut conv bit: a baked mesh's u16 tuples converted as they are ----
 * A retained mesh's slots are indices (gx_nobj.c widens each u16 to a pipe slot only for imm_run to read its u16 or u8
 * view). A plan with index steps only (IS_COMP_IDX, IS_CLR_IDX, IS_SKIP) reads the tuples directly: same loads of the
 * index, same array reads, same bytes written, with no widen pass and no 4-byte slot array. */
int gx_imm_plan_idx16(void* plan) {
    const ImmPlan* pl = plan;
    for (u32 k = 0; k < pl->ns; k++) {
        const u8 op = pl->st[k].op;
        if (op != IS_SKIP && op != IS_COMP_IDX && op != IS_CLR_IDX) {
            return 0;
        }
    }
    return 1;
}

/* The conversion proper (c2cut conv bit): pure, reads only its arguments; the steps carry their array bases. Runs on the
 * decode thread, or on the c2par worker for a job (the same code, so the same bytes). */
static void conv16_run(const ImmStep* st, u32 ns, u32 vs, u32 nf, const u8* fw, const u32* fv, const u16* t, u32 n, u8* out,
                       u32 stride) {
    const u32 b2f_ = gx_bp2_begin();
    {
        u8* o = out;
        for (u32 v = 0; v < n; v++, o += stride) {
            for (u32 i = 0; i < nf; i++) {
                __builtin_memcpy(o + fw[i] * 4u, &fv[i], 4);
            }
        }
    }
    gx_bp2_end(B2_C_FILL, b2f_);
    for (u32 k = 0; k < ns; k++) {
        const u32 b2s_ = gx_bp2_begin();
        const ImmStep* p = &st[k];
        const u16* s0 = t + p->so;
        u8* q0 = out + p->dst;
        const int flt = p->type != GX_U8 && p->type != GX_S8 && p->type != GX_U16 && p->type != GX_S16;
        const u8* base = p->base;
        const u32 as = p->stride;
        /* the index: the slot's u16 view, or its low byte (the u8 view of a little endian slot) */
        const u32 imask = p->idx16 ? 0xFFFFu : 0xFFu;
        if (p->op == IS_SKIP) {
            continue;
        }
        if (p->op == IS_COMP_IDX) {
            const u32 cn = p->n;
            if (flt && cn == 3) {
                for (u32 v = 0; v < n; v++, s0 += vs, q0 += stride) {
                    const u8* a = base + (u32)(*s0 & imask) * as;
                    u32 c0, c1, c2;
                    __builtin_memcpy(&c0, a, 4);
                    __builtin_memcpy(&c1, a + 4, 4);
                    __builtin_memcpy(&c2, a + 8, 4);
                    __builtin_memcpy(q0, &c0, 4);
                    __builtin_memcpy(q0 + 4, &c1, 4);
                    __builtin_memcpy(q0 + 8, &c2, 4);
                }
            } else if (flt && cn == 2) {
                for (u32 v = 0; v < n; v++, s0 += vs, q0 += stride) {
                    const u8* a = base + (u32)(*s0 & imask) * as;
                    u32 c0, c1;
                    __builtin_memcpy(&c0, a, 4);
                    __builtin_memcpy(&c1, a + 4, 4);
                    __builtin_memcpy(q0, &c0, 4);
                    __builtin_memcpy(q0 + 4, &c1, 4);
                }
            } else {
                for (u32 v = 0; v < n; v++, s0 += vs, q0 += stride) {
                    const u32 i_ = *s0 & imask;
                    const u8* a = base + i_ * as;
                    for (u32 i = 0; i < cn; i++) {
                        f32 c = mem_comp(a, p->type, p->sc, i);
                        __builtin_memcpy(q0 + i * 4, &c, 4);
                    }
                }
            }
        } else if (p->type == GX_RGBA8 || p->type == GX_RGBX8 || p->type == GX_RGB8) {
            const u32 force = p->rgb || p->type != GX_RGBA8 ? 0xFFu << 24 : 0u;
            for (u32 v = 0; v < n; v++, s0 += vs, q0 += stride) {
                u32 c;
                __builtin_memcpy(&c, base + (u32)(*s0 & imask) * as, 4);
                c |= force;
                __builtin_memcpy(q0, &c, 4);
            }
        } else {
            for (u32 v = 0; v < n; v++, s0 += vs, q0 += stride) {
                put_color(q0, mem_color(base + (u32)(*s0 & imask) * as, p->type), p->rgb);
            }
        }
            gx_bp2_end((p->op == IS_COMP || p->op == IS_COMP_IDX) ? B2_C_COMP : B2_C_CLR, b2s_);
    }
}

static void conv16_bind(ImmPlan* pl) {
    const GxState* g = gx_wp;
    ImmStep* st = pl->st;
    for (u32 k = 0; k < pl->ns; k++) {
        u8 a = pl->idx_attr[k];
        if (a != 0xFF) {
            st[k].base = g->array_base[a];
            st[k].stride = g->array_stride[a];
        }
    }
}

void gx_imm_convert_plan16(void* plan, const u16* t, u32 n, u8* out, u8 attr_slot[8]) {
    ImmPlan* pl = plan;
    conv16_bind(pl);
    memcpy(attr_slot, pl->attr_slot, 8);
    conv16_run(pl->st, pl->ns, pl->vs, pl->nfill, pl->fill_w, pl->fill_v, t, n, out, s_imm_stride_c);
}

/* c2par: the same conversion as a job for the worker (the steps copied with their bases bound now). 0: the plan has too
 * many steps for a job. */
int gx_imm_conv16_job(void* plan, const u16* t, u32 n, u8* out, u8 attr_slot[8], GxConvJob* j) {
    ImmPlan* pl = plan;
    if (pl->ns > C2P_MAXSTEPS) {
        return 0;
    }
    conv16_bind(pl);
    memcpy(attr_slot, pl->attr_slot, 8);
    j->ns = pl->ns;
    j->vs = pl->vs;
    j->nf = pl->nfill;
    j->stride = s_imm_stride_c;
    memcpy(j->st, pl->st, pl->ns * sizeof(ImmStep));
    memcpy(j->fw, pl->fill_w, pl->nfill);
    memcpy(j->fv, pl->fill_v, pl->nfill * sizeof(u32));
    j->t = t;
    j->n = n;
    j->out = out;
    return 1;
}

void gx_conv16_job_run(const GxConvJob* j) { conv16_run(j->st, j->ns, j->vs, j->nf, j->fw, j->fv, j->t, j->n, j->out, j->stride); }

/* c2cut verify: the widened path's bytes against the u16 path's (counted; the first mismatches logged) */
static struct {
    u32 checks, bad;
} s_c16;
void gx_imm_conv16_check(void* plan, const u16* t, u32 n, const u8* got) {
    static PPCWGPipe* wide;
    static u8* ref;
    static u32 cap;
    const u32 vs = ((ImmPlan*)plan)->vs, stride = s_imm_stride_c;
    if (n > cap) {
        free(wide);
        free(ref);
        wide = malloc((size_t)n * vs * sizeof(PPCWGPipe));
        ref = malloc((size_t)n * stride);
        cap = wide != NULL && ref != NULL ? n : 0;
        if (cap == 0) {
            return;
        }
    }
    u8 slot_b[8];
    for (u32 i = 0; i < n * vs; i++) {
        wide[i].u32 = t[i];
    }
    gx_imm_convert_plan(plan, wide, n, ref, slot_b);
    s_c16.checks++;
    if (memcmp(ref, got, (size_t)n * stride) != 0 && s_c16.bad++ < 8) {
        PLOG_E("c2cut verify: the u16 conversion differs from the widened one (%lu vertices, frame %lu)", (unsigned long)n,
               (unsigned long)gx_perf_frame_no());
    }
}
void gx_c2_log(void) {
    if (s_c16.checks != 0 || s_c16.bad != 0) {
        PLOG_I("c2cut verify: %lu conversions compared, %lu differ", (unsigned long)s_c16.checks, (unsigned long)s_c16.bad);
    }
}

/* ---- gxsplit S5 (gx_split.c): the array spans of an indexed draw, copied on the game side ---- */

static u64 s_spx_ver = ~0ull;
static u32 s_spx_any;

u32 gx_imm_spans_any(void) {
    if (s_spx_ver != gx_vdesc_ver) {
        const u8* d = gx.vtx_desc;
        u32 any = d[GX_VA_POS] >= GX_INDEX8 || d[GX_VA_NRM] >= GX_INDEX8 || d[GX_VA_NBT] >= GX_INDEX8 ||
                  d[GX_VA_CLR0] >= GX_INDEX8;
        for (int t = 0; t < 8; t++) {
            any |= d[GX_VA_TEX0 + t] >= GX_INDEX8;
        }
        s_spx_any = any;
        s_spx_ver = gx_vdesc_ver;
    }
    return s_spx_any;
}

/* the bytes one element of an indexed step reads (read_vertex's and the plan's reads) */
static u32 step_elem(const ImmStep* st) {
    if (st->op == IS_CLR_IDX) {
        return st->type == GX_RGB565 || st->type == GX_RGBA4 ? 2u : st->type == GX_RGBA6 ? 3u : 4u;
    }
    const u32 c = st->type == GX_U8 || st->type == GX_S8 ? 1u : st->type == GX_U16 || st->type == GX_S16 ? 2u : 4u;
    return c * st->n;
}

u32 gx_imm_spans(u8 fmt, const void* sl, u32 esz, u32 n, u32* out, u32 max) {
    if (n == 0) {
        return 0;
    }
    imm_layout_c();
    ImmPlan* pl = imm_plan_get(&gx, fmt, 0);
    const u32 step = pl->vs * esz;
    u32 w = 0;
    for (u32 k = 0; k < pl->ns; k++) {
        const u8 a = pl->idx_attr[k];
        if (a == 0xFF) {
            continue;
        }
        const ImmStep* st = &pl->st[k];
        const u8* p = (const u8*)sl + st->so * esz;
        const u32 mask = st->idx16 ? 0xFFFFu : 0xFFu;
        u32 lo = 0xFFFFu, hi = 0;
        for (u32 v = 0; v < n; v++, p += step) {
            const u32 ix = *(const u16*)p & mask; /* the slot's low 16 bits (little endian: its u16 and u8 views) */
            lo = ix < lo ? ix : lo;
            hi = ix > hi ? ix : hi;
        }
        const u32 stride = gx.array_stride[a];
        const u32 off = lo * stride, bytes = (hi - lo) * stride + step_elem(st);
        const u32 nw = 3u + (bytes + 3u) / 4u;
        if (w + nw > max) {
            return ~0u;
        }
        out[w] = a;
        out[w + 1] = off;
        out[w + 2] = bytes;
        memcpy(out + w + 3, gx.array_base[a] + off, bytes);
        w += nw;
    }
    return w;
}

/* counters (the gxthreadstats gximmdirect line) */
static struct {
    u32 shader, cpu, old, none;
} s_id;

/* gxsplit: an immediate primitive the shader path refused, drawn by the words side from its slots (the arrays it
 * indexes are the event's span copies while it decodes). old: the GxVertex path (gx_draw_vertices). */
static GxVertex* s_verts_w; /* gxsplit=1: the words side's own (s_verts is the game thread's list decode buffer) */

void gx_imm_cpu_w(u8 prim, u8 fmt, const PPCWGPipe* sl, u32 n, int old) {
    Reader r = {sl, NULL, NULL};
    GxVertex* v = s_verts;
    if (gx_split_thr) {
        if (s_verts_w == NULL) {
            s_verts_w = gx_big_alloc("gx pipe vertices (gxback)", sizeof(GxVertex) * VERTS_MAX);
        }
        v = s_verts_w;
    }
    for (u32 i = 0; i < n; i++) {
        read_vertex_g(&r, fmt, &v[i], gx_wp);
    }
    if (old) {
        gx_draw_vertices(prim, v, n);
        s_id.old++;
    } else {
        gx_draw_vertices_cpu(prim, v, n);
        s_id.cpu++;
    }
}

/* gxsplit: a nanim mesh the route sent to the CPU path, drawn by the words side as the triangles of its list (the
 * triangles the GX path's fans give, in their order): the n unique vertices read once, then the triangles in chunks. */
static GxVertex* s_tri_w; /* IDX_CHUNK vertices, heap, on first use */
#define IDX_CHUNK 1536u   /* 512 triangles */

void gx_imm_cpu_indexed_w(u8 fmt, const PPCWGPipe* sl, u32 n, const u16* idx, u32 nidx) {
    if (n == 0 || nidx < 3 || n > VERTS_MAX) {
        return;
    }
    if (s_verts_w == NULL) {
        s_verts_w = gx_big_alloc("gx pipe vertices (gxback)", sizeof(GxVertex) * VERTS_MAX);
    }
    if (s_tri_w == NULL) {
        s_tri_w = gx_big_alloc("gx pipe triangles (gxback)", sizeof(GxVertex) * IDX_CHUNK);
    }
    Reader r = {sl, NULL, NULL};
    for (u32 i = 0; i < n; i++) {
        read_vertex_g(&r, fmt, &s_verts_w[i], gx_wp);
    }
    for (u32 done = 0; done + 3u <= nidx;) {
        u32 c = nidx - done;
        if (c > IDX_CHUNK) {
            c = IDX_CHUNK;
        }
        c -= c % 3u;
        for (u32 i = 0; i < c; i++) {
            s_tri_w[i] = s_verts_w[idx[done + i] < n ? idx[done + i] : 0];
        }
        gx_draw_vertices_cpu(GX_TRIANGLES, s_tri_w, c);
        done += c;
    }
    s_id.cpu++;
}

/* gxsplit: the game side's view, whatever gx_wp is (gxsplit=1 points it at the words side's state) */
void gx_imm_layout_init(void) { imm_layout_c(); }

u32 gx_imm_plan_slots_g(u8 fmt) {
    imm_layout_c();
    return imm_plan_get(&gx, fmt, 0)->vs;
}

/* The immediate primitive in pipe slots `sl`. 0: the caller takes the GxVertex path. */
static int imm_direct(const PPCWGPipe* sl, u8 prim, u8 fmt, u32 n) {
    int k;
    if (gx_opt_immfl) {
        /* gximmfl: routed, converted and written into the frame list in one pass (GXI_SHADER: drawn) */
        k = gx_split_mode != 0 ? gx_split_imm(prim, fmt, sl, n, sl == s_pipe ? (u32)((const PPCWGPipe*)port_gx_wg_ptr - s_pipe) : 0u) : gx_draw_imm_fl(prim, fmt, sl, n);
        if (k == GXI_SHADER) {
            s_id.shader++;
            return 1;
        }
        if (k == GXI_DONE) {
            return 1; /* gxsplit: the words side drew it (its CPU path counted there) */
        }
    } else {
        k = gx_draw_imm_route(prim, n, gx_begin_caller);
    }
    switch (k) {
    case GXI_SHADER: {
        u8 attr_slot[8];
        u8* dst = gx_vsh_imm_dst();
        gx_imm_convert(&gx, fmt, sl, n, dst, attr_slot);
        gx_draw_imm_shader(gx_vsh_imm_done(prim, n, attr_slot), n);
        s_id.shader++;
        return 1;
    }
    case GXI_CPU: {
        Reader r = {sl, NULL, NULL};
        for (u32 i = 0; i < n; i++) {
            read_vertex(&r, fmt, &s_verts[i]);
        }
        gx_draw_vertices_cpu(prim, s_verts, n);
        s_id.cpu++;
        return 1;
    }
    case GXI_NONE: s_id.none++; return 1;
    default: s_id.old++; return 0;
    }
}

void gx_immdirect_log(u32 frames) {
    u32 f = frames ? frames : 1;
    PLOG_I("gximmdirect frame %lu: per frame %lu to the ring, %lu routed to the cpu, %lu the old way, %lu nothing to "
           "draw",
           (unsigned long)gx_perf_frame_no(), (unsigned long)(s_id.shader / f), (unsigned long)(s_id.cpu / f),
           (unsigned long)(s_id.old / f), (unsigned long)(s_id.none / f));
    s_id.shader = s_id.cpu = s_id.old = s_id.none = 0;
}

/* ---- Encoding a primitive into a recorded display list ---- */

static int s_measure; /* encode_vertex only advances the reader (slot count check) */

static void put_u8(u32 v) {
    if (s_measure) {
        return;
    }
    u8 b = (u8)v;
    gx_dl_put(&b, 1);
}
static void put_u16(u32 v) {
    if (s_measure) {
        return;
    }
    u8 b[2] = {(u8)(v >> 8), (u8)v};
    gx_dl_put(b, 2);
}
static void put_u32(u32 v) {
    if (s_measure) {
        return;
    }
    u8 b[4] = {(u8)(v >> 24), (u8)(v >> 16), (u8)(v >> 8), (u8)v};
    gx_dl_put(b, 4);
}

static void copy_comp(Reader* r, u8 type) {
    switch (type) {
    case GX_U8:
    case GX_S8: put_u8(rd_u8(r)); break;
    case GX_U16:
    case GX_S16: put_u16(rd_u16(r)); break;
    default: {
        union {
            f32 f;
            u32 u;
        } c;
        c.f = rd_f32(r);
        put_u32(c.u);
        break;
    }
    }
}

static void copy_index(Reader* r, u8 d) {
    if (d == GX_INDEX8) {
        put_u8(rd_u8(r));
    } else {
        put_u16(rd_u16(r));
    }
}

/* Re-encodes one vertex from pipe slots into GameCube bytes. */
static void encode_vertex(Reader* r, u8 fmt) {
    const GxState* g = &gx;
    const GxAttrFmt* vat = g->vat[fmt];
    for (int a = GX_VA_PNMTXIDX; a <= GX_VA_TEX7MTXIDX; a++) {
        if (g->vtx_desc[a] != GX_NONE) {
            put_u8(rd_u8(r));
        }
    }
    for (int a = GX_VA_POS; a <= GX_VA_TEX7; a++) {
        u8 d = g->vtx_desc[a];
        if (a == GX_VA_NRM && d == GX_NONE) {
            d = g->vtx_desc[GX_VA_NBT];
        }
        if (d == GX_NONE) {
            continue;
        }
        const GxAttrFmt* f = &vat[a];
        if (d != GX_DIRECT) {
            int reps = a == GX_VA_NRM && f->cnt == GX_NRM_NBT3 ? 3 : 1;
            for (int k = 0; k < reps; k++) {
                copy_index(r, d);
            }
            continue;
        }
        int n;
        switch (a) {
        case GX_VA_POS: n = f->cnt == GX_POS_XY ? 2 : 3; break;
        case GX_VA_NRM: n = f->cnt == GX_NRM_XYZ ? 3 : 9; break;
        case GX_VA_CLR0:
        case GX_VA_CLR1: {
            switch (f->type) {
            case GX_RGB565:
            case GX_RGBA4: put_u16(rd_u16(r)); break;
            case GX_RGB8:
            case GX_RGBA6:
                put_u8(rd_u8(r));
                put_u8(rd_u8(r));
                put_u8(rd_u8(r));
                break;
            default:
                put_u8(rd_u8(r));
                put_u8(rd_u8(r));
                put_u8(rd_u8(r));
                put_u8(rd_u8(r));
                break;
            }
            continue;
        }
        default: n = f->cnt == GX_TEX_S ? 1 : 2; break;
        }
        for (int i = 0; i < n; i++) {
            copy_comp(r, f->type);
        }
    }
}

/* ---- Primitives ---- */

static void run_pending_raw(void);

/* A primitive the game never closed with GXEnd. On the GameCube GXEnd
 * writes nothing (it is only a debug check), so retail code that leaves it
 * out still draws: the GPU takes the vertex count from GXBegin. Here the
 * vertices are decoded at GXEnd, so the next GX call closes the primitive
 * first. The decomp has no GXEnd calls where MWCC inlined the empty
 * function away, so this is the normal case. Logged once per caller
 * (debug level). */
int gx_prim_open;

static void nspr_flush(int why);
static NsprRun s_run; /* switch nspr: the sprites not drawn yet (gx_nspr_run.h); gx_prim_open is 1 while q > 0 */

/* A primitive left open (no GXEnd) is closed by the next GX call; a pending sprite run is drawn by it too. */
static void close_unended(const void* caller) {
    static const void* s_seen[16];
    int known = 0;
    for (int i = 0; i < 16 && s_seen[i] != NULL; i++) {
        known |= s_seen[i] == caller;
    }
    if (!known) {
        for (int i = 0; i < 16; i++) {
            if (s_seen[i] == NULL) {
                s_seen[i] = caller;
                break;
            }
        }
        PLOG_D("GX: a primitive closed without GXEnd (next GX call from %p)", caller);
    }
    GXEnd();
}

void gx_end_open_primitive(const void* caller) {
    if (s_in_begin) {
        close_unended(caller);
    }
    if (s_run.q != 0) {
        nspr_flush(NSPR_E_STATE); /* the call that closes it may change what the run's sprites draw with */
    }
}

__thread void* gx_begin_caller; /* the code that began the primitive being drawn, for diagnostics (per thread: gxsplit=1's decode thread sets its own from the events) */
static void* s_begin_ra; /* the game thread's: the code that began the open primitive */

void GXBegin(GXPrimitive type, GXVtxFmt vtxfmt, u16 nverts) {
    if (s_in_begin) {
        close_unended(__builtin_return_address(0)); /* a sprite joins the pending run here (GXEnd) */
    }
    if (s_run.q != 0 && (type != GX_QUADS || nverts != 4 || port_gx_wg_ptr != s_pipe)) {
        nspr_flush(port_gx_wg_ptr != s_pipe ? NSPR_E_RAW : NSPR_E_PRIM); /* before its raw commands and its draw */
    }
    run_pending_raw();
    s_begin_ra = __builtin_return_address(0);
    s_in_begin = 1;
    gx_prim_open = 1;
    gx_set_mode_update();
    s_prim = (u8)type;
    s_fmt = (u8)vtxfmt;
    s_nverts = nverts;
    port_gx_wg_ptr = s_pipe;
}

static int s_in_list; /* a GXCallDisplayList is running (for the counters) */
/* the words side (gxsplit: an event decodes) reads the context the event carried */
int gx_pipe_in_list(void) { return __builtin_expect(gx_split_dec, 0) ? gx_split_w_inlist : s_in_list; }
static u32 s_list_kind; /* what the running list held: 1 primitives, 2 port opcodes, 4 raw primitives */

/* ---- gxsplitref: decoded vertices of a display list's primitives kept for the ring (gx_split.c) ----
 * A list of port opcodes or raw primitives (the shadow volume lists, for one) is not in the display-list cache, so every
 * call decoded its primitives into GxVertex again and the ring carried a copy of each array. Here the decoded array of a
 * primitive is kept, keyed by the place of its bytes in the list. What the decode reads is the list's bytes it consumed,
 * the vertex description, the formats of its vertex format, the current matrix indices, and the elements of the arrays
 * its indexed attributes name (read_vertex_g). A hit needs all of them equal to when the array was made: the state words
 * are compared, the list's bytes and the array elements the vertices read (the span from the lowest to the highest index
 * read, per array) by a hash (the game may rewrite a list or an array). The ring then carries a pointer. The kept array is
 * never written while it lives; replacing it waits for the words side first (gx_split_fence), so a pending event can
 * still read it. Game thread only. */
#define VM_N 256u
#define VM_MAX_VERTS 1024u
#define VM_RANGES 4u
#define VM_BUDGET (1536u * 1024u)
#define VM_REPL_MAX 4096u /* replacements before the memo stops (a list set too big for the table) */
typedef struct {
    const u8* base; /* the array and the span of elements the vertices read */
    u16 imin, imax;
    u8 attr, stride;
} VMRange;
typedef struct {
    const u8* key; /* the primitive's first byte in the list */
    GxVertex* v;
    u32 nb, hash, ahash, vs_ok;
    u16 n;
    u8 prim, fmt, cur_pnmtx, nr;
    VMRange rg[VM_RANGES];
    u8 vtx_desc[GX_VA_MAX_ATTR];
    u8 cur_texmtx[8];
    GxAttrFmt vat[GX_VA_MAX_ATTR];
} VMemo;
static VMemo s_vm[VM_N];
static u32 s_vm_bytes, s_vm_repl;
static u64 s_vm_dver = ~0ull;
static u32 s_vm_indexed;

static u32 vm_indexed(void) {
    if (s_vm_dver != gx_vdesc_ver) {
        const u8* d = gx.vtx_desc;
        u32 any = 0;
        for (int a = GX_VA_POS; a <= GX_VA_TEX7; a++) {
            any |= d[a] >= GX_INDEX8;
        }
        s_vm_indexed = any;
        s_vm_dver = gx_vdesc_ver;
    }
    return s_vm_indexed;
}

static inline VMemo* vm_slot(const u8* key, u8 fmt) {
    return &s_vm[((u32)key >> 2 ^ (u32)key >> 10 ^ (u32)fmt * 7u) & (VM_N - 1u)];
}

/* the hash of the array elements the entry's vertices read */
static u32 vm_array_hash(const VMemo* m) {
    u32 h = 0x41525Au;
    for (u32 i = 0; i < m->nr; i++) {
        const VMRange* g = &m->rg[i];
        h = gx_hash32(g->base + (u32)g->imin * g->stride, (u32)(g->imax - g->imin) * g->stride + g->stride, h);
    }
    return h;
}

static int vm_state_same(VMemo* m) {
    if (m->vs_ok == gx_vtx_version) {
        return 1;
    }
    if (memcmp(m->vtx_desc, gx.vtx_desc, sizeof(m->vtx_desc)) != 0 || m->cur_pnmtx != (u8)gx.cur_pnmtx ||
        memcmp(m->cur_texmtx, gx.cur_texmtx, sizeof(m->cur_texmtx)) != 0 ||
        memcmp(m->vat, gx.vat[m->fmt], sizeof(m->vat)) != 0) {
        return 0;
    }
    for (u32 i = 0; i < m->nr; i++) {
        if (gx.array_base[m->rg[i].attr] != m->rg[i].base || gx.array_stride[m->rg[i].attr] != m->rg[i].stride) {
            return 0;
        }
    }
    m->vs_ok = gx_vtx_version;
    return 1;
}

static int vm_vert_same(const GxVertex* a, const GxVertex* b, u32 n) {
    for (u32 i = 0; i < n; i++) {
        if (memcmp(a[i].pos, b[i].pos, sizeof(a[i].pos)) != 0 || memcmp(a[i].nrm, b[i].nrm, sizeof(a[i].nrm)) != 0 ||
            a[i].has_nrm != b[i].has_nrm || a[i].pnmtx != b[i].pnmtx || memcmp(a[i].texmtx, b[i].texmtx, 8) != 0 ||
            memcmp(a[i].clr, b[i].clr, sizeof(a[i].clr)) != 0 || memcmp(a[i].tex, b[i].tex, sizeof(a[i].tex)) != 0) {
            return 0;
        }
    }
    return 1;
}

/* The kept array for the primitive whose bytes are at key (nb of them), or NULL (a miss, or the memo is off). */
static const GxVertex* vm_find(const u8* key, u32 nb, u8 prim, u8 fmt, u32 n) {
    if (s_vm_repl >= VM_REPL_MAX || n > VM_MAX_VERTS) {
        return NULL;
    }
    VMemo* m = vm_slot(key, fmt);
    if (m->v != NULL && m->key == key && m->prim == prim && m->fmt == fmt && m->n == n && m->nb == nb && vm_state_same(m) &&
        gx_hash32(key, nb, 0x564Du) == m->hash && (m->nr == 0 || vm_array_hash(m) == m->ahash)) {
        return m->v;
    }
    return NULL;
}

/* Decodes n vertices from r into s_verts. 1: the decode can be kept (the indices read are tracked, `rg` holds the array
 * spans, *nr of them); 0: not (too many arrays, or no index buffer). */
static int vm_decode(Reader* r, u8 fmt, u32 n, VMRange* rg, u8* nr_out) {
    const u32 idx = vm_indexed();
    if (idx && gx_dlc_idx != NULL) {
        gx_dlc_nidx = 0;
        gx_dlc_capturing = 1; /* read_vertex_g then reports every index it reads */
    }
    for (u32 i = 0; i < n; i++) {
        read_vertex(r, fmt, &s_verts[i]);
    }
    *nr_out = 0;
    if (!idx) {
        return 1;
    }
    const int tracked = gx_dlc_capturing;
    gx_dlc_capturing = 0;
    if (!tracked) {
        return 0;
    }
    u8 attr[VM_RANGES];
    u32 nr = 0;
    for (int a = GX_VA_POS; a <= GX_VA_TEX7; a++) {
        u8 d = gx.vtx_desc[a];
        if (a == GX_VA_NRM && d == GX_NONE) {
            d = gx.vtx_desc[GX_VA_NBT];
        }
        if (d != GX_INDEX8 && d != GX_INDEX16) {
            continue;
        }
        if (nr == VM_RANGES || gx.array_stride[a] == 0 || gx.array_stride[a] > 32u) {
            return 0;
        }
        attr[nr++] = (u8)a;
    }
    if (gx_dlc_nidx > GX_DLC_IDX_CAP || gx_dlc_nidx != n * nr) {
        return 0; /* (an index per vertex and indexed attribute, in attribute order) */
    }
    for (u32 a = 0; a < nr; a++) {
        rg[a] = (VMRange){gx.array_base[attr[a]], 0xFFFFu, 0, attr[a], (u8)gx.array_stride[attr[a]]};
    }
    for (u32 v = 0; v < n; v++) {
        for (u32 a = 0; a < nr; a++) {
            const u16 i = gx_dlc_idx[v * nr + a];
            rg[a].imin = i < rg[a].imin ? i : rg[a].imin;
            rg[a].imax = i > rg[a].imax ? i : rg[a].imax;
        }
    }
    *nr_out = (u8)nr;
    return 1;
}

/* Keeps the n vertices just decoded (from the nb bytes at key); the kept copy, or NULL when there is no room. */
static const GxVertex* vm_keep(const u8* key, u32 nb, u8 prim, u8 fmt, u32 n, const VMRange* rg, u32 nr) {
    if (s_vm_repl >= VM_REPL_MAX || n > VM_MAX_VERTS || nb == 0) {
        return NULL;
    }
    VMemo* m = vm_slot(key, fmt);
    const u32 bytes = n * (u32)sizeof(GxVertex);
    gx_split_fence(GXF_RELEASE); /* events pending may read the array this one replaces */
    if (m->v != NULL) {
        free(m->v);
        s_vm_bytes -= m->n * (u32)sizeof(GxVertex);
        m->v = NULL;
        s_vm_repl++;
    }
    if (s_vm_bytes + bytes > VM_BUDGET) {
        return NULL;
    }
    GxVertex* nv = (GxVertex*)malloc(bytes);
    if (nv == NULL) {
        return NULL;
    }
    memcpy(nv, s_verts, bytes);
    s_vm_bytes += bytes;
    m->key = key;
    m->v = nv;
    m->nb = nb;
    m->hash = gx_hash32(key, nb, 0x564Du);
    m->n = (u16)n;
    m->prim = prim;
    m->fmt = fmt;
    m->nr = (u8)nr;
    for (u32 i = 0; i < nr; i++) {
        m->rg[i] = rg[i];
    }
    m->ahash = nr != 0 ? vm_array_hash(m) : 0u;
    m->cur_pnmtx = (u8)gx.cur_pnmtx;
    memcpy(m->vtx_desc, gx.vtx_desc, sizeof(m->vtx_desc));
    memcpy(m->cur_texmtx, gx.cur_texmtx, sizeof(m->cur_texmtx));
    memcpy(m->vat, gx.vat[fmt], sizeof(m->vat));
    m->vs_ok = gx_vtx_version;
    return nv;
}

static void vm_draw(u8 prim, const GxVertex* v, u32 n) {
    gx_verts_stable = 1;
    gx_draw_vertices(prim, v, n);
    gx_verts_stable = 0;
}

/* gxsplitref=2: a fresh decode of the same bytes must equal the kept array (s_verts is the scratch). */
static void vm_verify(Reader c, u8 fmt, const GxVertex* kept, u32 n) {
    VMRange rg[VM_RANGES];
    u8 nr;
    vm_decode(&c, fmt, n, rg, &nr);
    if (!vm_vert_same(kept, s_verts, n)) {
        gx_split_ref_bad();
    }
}

/* A list primitive in byte mode: n vertices at r->p. Always drawn (r advanced). */
static void vmemo_draw(Reader* r, u8 prim, u8 fmt, u32 n) {
    const u8* key = r->p;
    const VMemo* m = vm_slot(key, fmt);
    if (m->v != NULL && m->key == key && (u32)(r->end - key) >= m->nb) {
        const GxVertex* kv = vm_find(key, m->nb, prim, fmt, n);
        if (kv != NULL) {
            if (gx_split_ref_check()) {
                vm_verify(*r, fmt, kv, n);
            }
            r->p += m->nb;
            vm_draw(prim, kv, n);
            return;
        }
    }
    VMRange rg[VM_RANGES];
    u8 nr;
    const int keep = vm_decode(r, fmt, n, rg, &nr) && r->p <= r->end;
    const GxVertex* kv = keep ? vm_keep(key, (u32)(r->p - key), prim, fmt, n, rg, nr) : NULL;
    if (kv != NULL) {
        vm_draw(prim, kv, n);
    } else {
        gx_draw_vertices(prim, s_verts, n);
    }
}

static PPCWGPipe* s_tr_slots; /* (defined with the raw primitive's slots, below) */

/* A raw primitive (the list holds its pipe slots: count words at r->p): as vmemo_draw, the slots in the list's bytes.
 * r ends past the slots. The caller has checked count and the list's end. */
static void vmemo_raw(Reader* r, u8 pf, u32 n, u32 count) {
    const u8 prim = (u8)(pf & 0xF8), fmt = (u8)(pf & 7);
    const u8* key = r->p;
    const u32 nb = count * 4u;
    const GxVertex* kv = vm_find(key, nb, prim, fmt, n);
    PPCWGPipe* slots = s_tr_slots;
    if (kv == NULL || gx_split_ref_check()) {
        for (u32 i = 0; i < count; i++) {
            slots[i].u32 = rd_u32(r);
        }
        Reader sr = {slots, NULL, NULL};
        if (kv != NULL) {
            vm_verify(sr, fmt, kv, n);
        } else {
            VMRange rg[VM_RANGES];
            u8 nr;
            if (vm_decode(&sr, fmt, n, rg, &nr)) {
                kv = vm_keep(key, nb, prim, fmt, n, rg, nr);
            }
        }
    } else {
        r->p += nb;
    }
    if (kv != NULL) {
        vm_draw(prim, kv, n);
    } else {
        gx_draw_vertices(prim, s_verts, n);
    }
}

static void draw_from_reader(Reader* r, u8 prim, u8 fmt, u32 n) {
    u32 done = 0;
    if (__builtin_expect(gx_own_on, 0) && s_in_list) {
        gx_own_lprim(n); /* switch gxown */
    }
    if (gx_perf_on > 0) {
        if (s_in_list) {
            gx_perf.dl_verts += n;
        } else {
            gx_perf.imm_verts += n;
        }
    }
    if (__builtin_expect(gx_split_ref != 0, 0) && s_in_list && r->slot == NULL && !gx_dlc_capturing && gx_split_game() &&
        n <= VM_MAX_VERTS) {
        vmemo_draw(r, prim, fmt, n);
        return;
    }
    if (!s_in_list && r->slot != NULL && n <= VERTS_MAX && !gx_dlc_capturing &&
        imm_direct(r->slot, prim, fmt, n)) {
        return; /* immediate mode written straight into the ring (or routed to the CPU first) */
    }
    while (done < n) {
        u32 chunk = n - done;
        if (chunk > VERTS_MAX) {
            /* split on a primitive boundary */
            u32 max = VERTS_MAX;
            switch (prim) {
            case GX_QUADS: chunk = max & ~3u; break;
            case GX_TRIANGLES: chunk = max - max % 3; break;
            case GX_LINES: chunk = max & ~1u; break;
            case GX_POINTS: chunk = max; break;
            default: plat_fatal("GX: strip or fan of %lu vertices", (unsigned long)n);
            }
        }
        /* a display list being cached decodes straight into the capture */
        GxVertex* dst = s_verts;
        if (gx_dlc_capturing) {
            GxVertex* c = gx_dlc_cap_reserve(fmt, chunk);
            if (c != NULL) {
                dst = c;
            }
        }
        u64 t0 = GX_PERF_T();
        for (u32 i = 0; i < chunk; i++) {
            read_vertex(r, fmt, &dst[i]);
        }
        if (gx_perf_on > 0) {
            u64 dt = plat_ticks() - t0;
            if (s_in_list) {
                gx_perf.t_dl_decode += dt;
            } else {
                gx_perf.t_imm_decode += dt;
            }
        }
        gx_draw_vertices(prim, dst, chunk);
        if (gx_dlc_capturing) {
            gx_dlc_cap_draw(prim, dst, chunk);
        }
        done += chunk;
    }
}

/* ---- Sprite runs (switch nspr; gx_nspr_run.h has the rule, gx_nspr.c the switch, counters, verify and log) ----
 * A sprite (GX_QUADS, 4 vertices, game thread) is not drawn at its GXEnd: its pipe writes are copied to
 * the run and gx_prim_open stays 1, so the next GX call that is not the next sprite's GXBegin draws the run first
 * (gx_end_open_primitive, as for a primitive the game never closed). The run is drawn as one GX_QUADS primitive of
 * 4 x q vertices through the immediate path: the same route, conversion and triangle order as q separate draws. */
int gx_nspr_mode;
static PPCWGPipe* s_run_sl; /* NSPR_RUN_SLOTS, heap, on first use */

/* -1: the sprite just ended (w writes) may start a run; else NSPR_X_* (it is drawn alone). Asked only for a sprite
 * that does not join the pending run: the vertex description and formats cannot change inside a run (a setter ends
 * it), so a sprite that joins passes as the run's first did. */
static int nspr_sprite_starts(u32 w) {
    if (gx_dl_recording() || gx_dlc_capturing) {
        return NSPR_X_DLREC;
    }
    if (w > NSPR_MAX_QUAD_SLOTS) {
        return NSPR_X_BIG;
    }
    const u8* d = gx.vtx_desc;
    for (u32 a = 0; a < GX_VA_MAX_ATTR; a++) {
        if (d[a] == GX_INDEX8 || d[a] == GX_INDEX16) {
            return NSPR_X_INDEX;
        }
    }
    u32 vw;
    return nspr_run_starts(w, ((const ImmPlan*)gx_imm_plan(s_fmt, &vw))->vs);
}

/* The sprite in s_pipe (w writes) joins the run: 1; 0: draw it alone (the run, if any, is drawn first by the caller). */
static int nspr_add(u32 w) {
    int e = s_run.q != 0 ? nspr_run_join(&s_run, s_fmt, w, s_begin_ra) : -1;
    if (s_run.q == 0 || e >= 0) {
        int x = nspr_sprite_starts(w);
        if (x >= 0) {
            gx_nspr_note_alone(x);
            return 0;
        }
        if (s_run_sl == NULL) {
            s_run_sl = malloc(NSPR_RUN_SLOTS * sizeof(PPCWGPipe));
            if (s_run_sl == NULL) {
                gx_nspr_mode = 0;
                return 0;
            }
        }
        if (e >= 0) {
            nspr_flush(e);
        }
        gx_nspr_run_start(); /* nspr=2: the state the run draws with */
    }
    memcpy(s_run_sl + s_run.slots, s_pipe, w * sizeof(PPCWGPipe));
    nspr_run_add(&s_run, s_fmt, w, s_begin_ra);
    gx_prim_open = 1;
    gx_set_mode_update();
    return 1;
}

static void nspr_flush(int why) {
    const NsprRun run = s_run;
    s_run.q = 0;
    s_run.slots = 0;
    if (!s_in_begin) {
        gx_prim_open = 0;
        gx_set_mode_update();
    }
    gx_begin_caller = (void*)run.ra;
    u64 t0 = GX_PERF_T();
    gx_nspr_note_run(why, run.q, run.ra);
    if (gx_nspr_mode == 2) {
        u32 vw;
        /* compares; the sprites' own draws below draw the picture */
        gx_nspr_verify(gx_imm_plan(run.fmt, &vw), s_run_sl, run.q, run.w);
    }
    if (gx_nspr_mode == 1) {
        Reader r = {s_run_sl, NULL, NULL}; /* 4 q whole vertices (nspr_sprite_starts) */
        draw_from_reader(&r, GX_QUADS, run.fmt, 4u * run.q);
        if (gx_perf_on > 0) {
            gx_perf.imm_prims++;
        }
    } else {
        for (u32 i = 0; i < run.q; i++) {
            Reader r = {s_run_sl + i * run.w, NULL, NULL};
            draw_from_reader(&r, GX_QUADS, run.fmt, 4u);
        }
        if (gx_perf_on > 0) {
            gx_perf.imm_prims += run.q;
        }
    }
    if (gx_perf_on > 0) {
        gx_perf.t_imm += plat_ticks() - t0;
    }
}

/* A pending run drawn now (nmap's bake, gxown's callback boundaries, a frame's end). */
void gx_nspr_flush(void) {
    if (s_run.q != 0) {
        nspr_flush(NSPR_E_STATE);
    }
}

void GXEnd(void) {
    if (!s_in_begin) {
        plat_fatal("GXEnd without GXBegin");
    }
    s_in_begin = 0;
    gx_prim_open = 0;
    gx_set_mode_update();
    if (__builtin_expect(gx_own_on, 0)) {
        gx_own_prim(s_begin_ra, s_nverts, (u32)((const PPCWGPipe*)port_gx_wg_ptr - s_pipe)); /* switch gxown */
    }
    if (gx_nspr_mode != 0 && s_prim == GX_QUADS && s_nverts == 4 &&
        nspr_add((u32)((const PPCWGPipe*)port_gx_wg_ptr - s_pipe))) {
        port_gx_wg_ptr = s_pipe;
        return; /* drawn with its run */
    }
    if (s_run.q != 0) {
        nspr_flush(NSPR_E_PRIM); /* the run's sprites come before this primitive */
    }
    Reader r = {s_pipe, NULL, NULL};
    if (gx_dl_recording()) {
        /* The GameCube records the written bytes and decodes them with the
         * vertex description in force when the list is called. The port
         * re-encodes the vertices with the description in force now, which
         * gives the same bytes when the writes fill it exactly; otherwise
         * (the game set the description up later) it keeps the raw writes
         * for the call to decode. */
        u32 written = (u32)((const PPCWGPipe*)port_gx_wg_ptr - s_pipe);
        Reader m = {s_pipe, NULL, NULL};
        s_measure = 1;
        for (u32 i = 0; i < s_nverts; i++) {
            encode_vertex(&m, s_fmt);
        }
        s_measure = 0;
        if ((u32)(m.slot - s_pipe) == written) {
            put_u8((u32)s_prim | s_fmt);
            put_u16(s_nverts);
            for (u32 i = 0; i < s_nverts; i++) {
                encode_vertex(&r, s_fmt);
            }
        } else {
            put_u8(GXDL_OP_RAW_PRIM);
            put_u8((u32)s_prim | s_fmt);
            put_u16(s_nverts);
            put_u32(written);
            for (u32 i = 0; i < written; i++) {
                put_u32(s_pipe[i].u32); /* each write's value; u8 and u16 writes use the low bytes */
            }
        }
    } else if (s_nverts > 0) {
        gx_begin_caller = s_begin_ra;
        u64 t0 = GX_PERF_T();
        draw_from_reader(&r, s_prim, s_fmt, s_nverts);
        if (gx_perf_on > 0) {
            gx_perf.imm_prims++;
            gx_perf.t_imm += plat_ticks() - t0;
        }
    }
    port_gx_wg_ptr = s_pipe;
}

/* Retained objects (gx_nobj.c): the pipe made ready for a native draw as GXBegin makes it (an open primitive closed,
 * pending raw writes run). 0: the draw must go through GXBegin (no gximmfl, a display list recording or caching). */
int gx_pipe_native_begin(const void* ident) {
    if (s_in_begin || s_run.q != 0) {
        gx_end_open_primitive(ident);
    }
    if (!gx_opt_immfl || gx_dl_recording() || gx_dlc_capturing) {
        return 0;
    }
    run_pending_raw();
    gx_begin_caller = (void*)ident;
    return 1;
}

/* The slots a raw primitive of a display list is decoded from (run_commands): PIPE_SLOTS, heap. */
static PPCWGPipe* s_tr_slots;

volatile PPCWGPipe* port_gx_wg_overflow(void) {
    plat_fatal("GX: write-gather pipe overflow (%s)", s_in_begin ? "in a primitive" : "raw commands");
}

void GXResetWriteGatherPipe(void) {}

/* ---- Command streams (display lists, raw pipe commands) ---- */

/* the display list being run, for the unknown-command report */
static void* s_list_caller;
static const u8* s_list_start;
static u32 s_list_bytes;

void gx_pipe_cur_list(const void** list, u32* nbytes) {
    if (__builtin_expect(gx_split_dec, 0)) {
        *list = gx_split_w_list;
        *nbytes = gx_split_w_nbytes;
        return;
    }
    *list = s_list_start;
    *nbytes = s_list_bytes;
}

void gx_pipe_ctx_g(u32* out) {
    out[0] = (u32)s_in_list;
    out[1] = s_in_list ? (u32)s_list_start : 0u;
    out[2] = s_in_list ? s_list_bytes : 0u;
}

static const PPCWGPipe* s_slots_end; /* the end of the slots a pipe-mode run_commands reads */

static int s_state_only, s_state_prim; /* gx_pipe_state_list: refuse primitives / one was found */
static void run_commands(Reader* r, int from_list) {
    for (;;) {
        if (r->slot == NULL && r->p >= r->end) {
            return;
        }
        if (r->slot != NULL && r->slot >= s_slots_end) {
            return;
        }
        u32 op = rd_u8(r);
        if (op == 0x00 || op == 0x48 || op == 0x44) {
            continue; /* NOP, invalidate vertex cache */
        }
        if (op >= 0x80 && op < 0xC0) {
            if (__builtin_expect(s_state_only, 0)) {
                s_state_prim = 1;
                return;
            }
            u32 n = rd_u16(r);
            if (gx_dl_recording() && !from_list) {
                put_u8(op);
                put_u16(n);
                for (u32 i = 0; i < n; i++) {
                    encode_vertex(r, (u8)(op & 7));
                }
            } else {
                s_list_kind |= 1;
                draw_from_reader(r, (u8)(op & 0xF8), (u8)(op & 7), n);
            }
            continue;
        }
        if (op == GXDL_OP_RAW_PRIM && r->slot == NULL) {
            if (__builtin_expect(s_state_only, 0)) {
                s_state_prim = 1;
                return;
            }
            u32 pf = rd_u8(r);
            u32 n = rd_u16(r);
            u32 count = rd_u32(r);
            if (count > PIPE_SLOTS || (u32)(r->end - r->p) < count * 4) {
                PLOG_W("GX: raw primitive of %lu writes runs past its display list", (unsigned long)count);
                return;
            }
            if (__builtin_expect(gx_split_ref != 0, 0) && s_in_list && !gx_dlc_capturing && gx_split_game() &&
                n <= VM_MAX_VERTS && s_tr_slots != NULL) {
                s_list_kind |= 4;
                if (gx_perf_on > 0) {
                    gx_perf.dl_verts += n; /* as draw_from_reader counts */
                }
                if (__builtin_expect(gx_own_on, 0)) {
                    gx_own_lprim(n);
                }
                vmemo_raw(r, (u8)pf, n, count); /* (count and the list's end are checked above) */
                continue;
            }
            PPCWGPipe* slots = s_tr_slots; /* never in use here: raw primitives are in lists, not pipe commands */
            for (u32 i = 0; i < count; i++) {
                slots[i].u32 = rd_u32(r);
            }
            Reader sr = {slots, NULL, NULL};
            s_list_kind |= 4;
            draw_from_reader(&sr, (u8)(pf & 0xF8), (u8)(pf & 7), n);
            continue;
        }
        if (op >= GXDL_OP_PORT) {
            if (r->slot != NULL) {
                plat_fatal("GX: port opcode in the pipe");
            }
            r->p--;
            s_list_kind |= 2;
            gx_dl_replay_port_op(&r->p, r->end);
            continue;
        }
        switch (op) {
        case 0x08: /* CP register load: reg u8, value u32 */
            rd_u8(r);
            rd_u32(r);
            break;
        case 0x10: { /* XF load: (count-1)<<16 | address, then count words */
            u32 hdr = rd_u32(r);
            u32 count = (hdr >> 16) + 1;
            for (u32 i = 0; i < count; i++) {
                rd_u32(r);
            }
            break;
        }
        case 0x20:
        case 0x28:
        case 0x30:
        case 0x38: /* indexed XF loads */
            rd_u32(r);
            break;
        case 0x61: /* BP register: the performance counters DEMOInit sets */
            rd_u32(r);
            break;
        default:
            if (from_list) {
                plat_fatal("GX: unknown command %02lx at byte %ld of a %lu-byte display list %p called from %p",
                           (unsigned long)op, (long)(r->p - 1 - s_list_start), (unsigned long)s_list_bytes,
                           s_list_start, s_list_caller);
            }
            plat_fatal("GX: unknown command %02lx in the pipe", (unsigned long)op);
        }
    }
}

/* nmap (gx_ret.c): a display list's state calls replayed by run_commands itself (one replay path, so its inlining
 * is unchanged), with primitives refused: 0 when the list holds one (nothing drawn, the bake is refused). */
int gx_pipe_state_list(const void* list, u32 nbytes) {
    Reader r = {NULL, (const u8*)list, (const u8*)list + nbytes};
    s_state_only = 1;
    s_state_prim = 0;
    run_commands(&r, 1);
    s_state_only = 0;
    return !s_state_prim;
}

static void run_pending_raw(void) {
    if (s_in_begin || port_gx_wg_ptr == s_pipe) {
        return;
    }
    if (s_run.q != 0) {
        nspr_flush(NSPR_E_RAW); /* the raw commands come after the run's sprites */
    }
    Reader r = {s_pipe, NULL, NULL};
    s_slots_end = (const PPCWGPipe*)port_gx_wg_ptr;
    run_commands(&r, 0);
    port_gx_wg_ptr = s_pipe;
}

void gx_pipe_alloc(void) {
    if (s_pipe == NULL) {
        s_pipe = gx_big_alloc("gx pipe", sizeof(PPCWGPipe) * PIPE_SLOTS);
        s_tr_slots = gx_big_alloc("gx pipe (raw primitives)", sizeof(PPCWGPipe) * PIPE_SLOTS);
        s_verts = gx_big_alloc("gx pipe vertices", sizeof(GxVertex) * VERTS_MAX);
        port_gx_wg_ptr = s_pipe;
        port_gx_wg_end = s_pipe + PIPE_SLOTS;
    }
}

void gx_pipe_reset(void) {
    run_pending_raw();
}

void GXCallDisplayList(void* list, u32 nbytes) {
    if (gx_prim_is_open()) {
        gx_end_open_primitive(__builtin_return_address(0));
    }
    run_pending_raw();
    if (gx_dl_recording()) {
        plat_fatal("GXCallDisplayList inside a display list being recorded");
    }
    gx_call_list(list, nbytes, __builtin_return_address(0));
}

void gx_call_list(const void* list, u32 nbytes, const void* caller) {
    Reader r = {NULL, (const u8*)list, (const u8*)list + nbytes};
    u32 own_fused = 0;
    if (__builtin_expect(gx_own_on, 0)) {
        gx_own_ev(GOE_LIST, caller); /* switch gxown */
    }
    s_list_caller = (void*)caller;
    s_list_start = (const u8*)list;
    s_list_bytes = nbytes;
    if (gx_perf_on > 0) {
        gx_perf_dl(list, nbytes);
    }
    u64 t0 = GX_PERF_T();
    s_in_list = 1;
    s_list_kind = 0;
    if (gx_dlcache_enabled() && gx_dlcache_call(&gx, list, nbytes)) {
        s_list_kind = 1; /* drawn from the cache: only lists of primitives are cached */
    } else {
        u32 done = gx_sdl_run((const u8*)list, nbytes, gx_sdl_hint);
        if (done != 0) {
            s_list_kind |= 2;
            own_fused = 1;
            r.p += done;
        }
        run_commands(&r, 1);
        gx_dlc_cap_finish(&gx, s_list_kind);
    }
    s_in_list = 0;
    s_list_caller = NULL;
    if (__builtin_expect(gx_own_on, 0)) {
        gx_own_list_end(s_list_kind, own_fused);
    }
    if (gx_perf_on > 0) {
        gx_perf.t_dl += plat_ticks() - t0;
        gx_perf.dl_calls++;
        gx_perf.dl_bytes += nbytes;
        if (s_list_kind & 4) {
            gx_perf.dl_raw++;
        } else if (s_list_kind == 1) {
            gx_perf.dl_vtx_only++;
        } else if (s_list_kind == 2) {
            gx_perf.dl_state_only++;
        } else if (s_list_kind == 3) {
            gx_perf.dl_mixed++;
        }
    }
}

void GXBeginDisplayList(void* list, u32 size) {
    gx_nspr_flush();
    run_pending_raw();
    if (gx_dl_recording()) {
        plat_fatal("GXBeginDisplayList twice");
    }
    plat_memstable_release(list, size); /* the CPU builds a list here: no longer disc content */
    s_dl_buf = list;
    gx_set_mode_update();
    s_dl_size = size;
    s_dl_used = 0;
    s_dl_overflow = 0;
}

u32 GXEndDisplayList(void) {
    run_pending_raw();
    /* pad to 32 bytes with NOPs, as the SDK's flush does */
    while (s_dl_used & 31) {
        if (s_dl_used >= s_dl_size) {
            s_dl_overflow = 1;
            break;
        }
        s_dl_buf[s_dl_used++] = 0;
    }
    u32 used = s_dl_overflow ? 0 : s_dl_used;
    if (s_dl_overflow) {
        PLOG_W("GX: display list overflowed its %lu-byte buffer", (unsigned long)s_dl_size);
    }
    s_dl_buf = NULL;
    gx_set_mode_update();
    return used;
}
