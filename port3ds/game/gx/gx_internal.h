/* GX front end for the 3DS port: internal state.
 *
 * The front end keeps the GameCube's GX state in C structs (the register
 * state the SDK would have written to the FIFO), assembles vertices from the
 * write-gather pipe and display lists, transforms, lights and texture-maps
 * them on the CPU exactly as the GX hardware does, compiles the TEV setup
 * into PICA200 combiner stages, and records draws for the back end
 * (include/plat/gpu.h).
 */
#ifndef PORT3DS_GX_INTERNAL_H
#define PORT3DS_GX_INTERNAL_H

#include <stdint.h>

#include <dolphin/gx.h>
#include <dolphin/mtx.h>

#include "plat/gpu.h"
#include "port3ds/gxown.h"

/* ---- gx_own.c: switch gxown=N (the attribution census, docs/PORT_3DS_NATIVE_RENDER.md step 0; default 0) ----
 * Every hook is one load and a not-taken branch while off; on, a cold noinline call. The setters' hook rides on
 * their mode word: gxown sets bit GX_SET_MODE_OWN in gx_set_mode.w, so the REC macros leave their w == 0 fast
 * case for the full test (the same result: nothing records, no list, no primitive) and call gx_own_set there. */
enum { GOE_LIST, GOE_COPY, GOE_GET, GOE_BBOX, GOE_FENCE, GOE_COUNT };
#define GX_SET_MODE_OWN 4u
void gx_own_init(void);
void gx_own_set(unsigned id, const void* ra, const u32* w, unsigned n); /* a setter (REC_* id) called by the game, with its words */
void gx_own_ev(unsigned ev, const void* ra);   /* a GOE_* event */
void gx_own_prim(const void* ra, unsigned nverts, unsigned slots); /* GXEnd (or an open primitive closed) */
void gx_own_list_end(unsigned kind, unsigned fused); /* gx_call_list returned: s_list_kind, gxsdl took a run */
void gx_own_lprim(unsigned nverts);                  /* a primitive decoded inside a list */
void gx_own_frame(void);                             /* GXCopyDisp */
extern unsigned gx_stat_cpu_draws;                   /* CPU-path draws (gx_draw.c), part of gx_stat_draws */
/* a setter hook with the call's words (the census reads them: redundancy, material signatures) */
#define GX_OWN_SET_W(id, ...)                                                                \
    do {                                                                                     \
        const u32 ow_[] = {__VA_ARGS__};                                                     \
        gx_own_set(REC_##id, __builtin_return_address(0), ow_, sizeof(ow_) / sizeof(ow_[0])); \
    } while (0)
#define GX_OWN_SET_0(id) gx_own_set(REC_##id, __builtin_return_address(0), NULL, 0)
#define GX_OWN_EV(ev)                                                  \
    do {                                                               \
        if (__builtin_expect(gx_own_on, 0)) {                          \
            gx_own_ev((ev), __builtin_return_address(0));              \
        }                                                              \
    } while (0)

#define GX_MAX_TEV 16
#define GX_MAX_TEXGEN 8
#define GX_MAX_TEXMAP 8
#define GX_MAX_LIGHT 8
#define GX_POS_MTX_COUNT 10   /* GX_PNMTX0..9 */
#define GX_TEX_MTX_COUNT 10   /* GX_TEXMTX0..9 */
#define GX_PTTEX_MTX_COUNT 20 /* GX_PTTEXMTX0..19 */

/* Our layout inside the SDK's opaque objects (sizes fixed by the SDK). */
typedef struct {
    void* image;
    u16 width, height;
    u8 format;        /* GXTexFmt, or GXCITexFmt with is_ci */
    u8 is_ci;
    u8 wrap_s, wrap_t;
    u8 mipmap;
    u8 min_filter, mag_filter;
    u8 bias_clamp, edge_lod, max_aniso;
    s8 lod_bias_q;    /* LOD bias in 1/32 units */
    u8 min_lod_q, max_lod_q; /* in 1/16 units */
    u32 tlut_name;
    u32 copy_handle;  /* texture is the result of a GXCopyTex (render target) */
} GxTexObj;

typedef struct {
    void* data;
    u16 n_entries;
    u8 format;
    u8 pad;
} GxTlutObj;

typedef struct {
    f32 pos[3];
    f32 dir[3];
    f32 a[3]; /* angle attenuation a0, a1, a2 */
    f32 k[3]; /* distance attenuation k0, k1, k2 */
    GXColor color;
} GxLightObj;

/* Vertex format of one attribute (GXSetVtxAttrFmt). */
typedef struct {
    u8 cnt;   /* GXCompCnt */
    u8 type;  /* GXCompType */
    u8 frac;
} GxAttrFmt;

/* One assembled vertex in GX's terms, before transform. */
typedef struct {
    f32 pos[3];
    f32 nrm[3];
    u8 has_nrm;
    u8 pnmtx;          /* position/normal matrix row index (0..9) */
    u8 texmtx[8];      /* per-coordinate texture matrix index */
    GXColor clr[2];
    f32 tex[8][2];
} GxVertex;

typedef struct {
    /* vertex description */
    u8 vtx_desc[GX_VA_MAX_ATTR];          /* GXAttrType per GXAttr */
    GxAttrFmt vat[GX_MAX_VTXFMT][GX_VA_MAX_ATTR];
    const u8* array_base[GX_VA_MAX_ATTR];
    u8 array_stride[GX_VA_MAX_ATTR];

    /* transform */
    f32 pos_mtx[GX_POS_MTX_COUNT][3][4];
    f32 nrm_mtx[GX_POS_MTX_COUNT][3][3];
    f32 tex_mtx[GX_TEX_MTX_COUNT][3][4];
    u8 tex_mtx_is_3x4[GX_TEX_MTX_COUNT];
    f32 pttex_mtx[GX_PTTEX_MTX_COUNT][3][4];
    u32 cur_pnmtx;          /* GXSetCurrentMtx: index 0..9 */
    u8 cur_texmtx[8];       /* default texture matrix per coordinate */
    f32 proj[7];            /* GXSetProjectionv layout: type, p0..p5 */
    f32 vp[6];              /* left, top, width, height, near, far */
    f32 zscale, zoffset;

    /* texgen */
    u8 num_texgens;
    struct {
        u8 func, src, normalize;
        u32 mtx;
        u32 pt_mtx;
    } texgen[GX_MAX_TEXGEN];

    /* lighting */
    u8 num_chans;
    struct {
        u8 enable, amb_src, mat_src;
        u8 diff_fn, attn_fn;
        u32 light_mask;
    } chan[4]; /* COLOR0, COLOR1, ALPHA0, ALPHA1 */
    GXColor amb[2], mat[2];
    GxLightObj light[GX_MAX_LIGHT];

    /* TEV */
    u8 num_tev;
    struct {
        u8 coord, map, color;          /* order */
        u8 c_in[4], a_in[4];
        u8 c_op, c_bias, c_scale, c_clamp, c_out;
        u8 a_op, a_bias, a_scale, a_clamp, a_out;
        u8 ras_swap, tex_swap;
        u8 kc_sel, ka_sel;
        u8 ind_stage, ind_fmt, ind_bias, ind_mtx, ind_wrap_s, ind_wrap_t, ind_add_prev, ind_utc_lod, ind_alpha;
        u8 ind_enabled;
    } tev[GX_MAX_TEV];
    GXColorS10 tev_reg[4];   /* PREV, REG0, REG1, REG2 */
    GXColor tev_kcolor[4];
    u8 swap_table[4][4];

    /* indirect */
    u8 num_ind;
    struct {
        u8 coord, map, scale_s, scale_t;
    } ind[4];
    f32 ind_mtx[3][2][3];
    s8 ind_mtx_scale[3];

    /* textures */
    GxTexObj tex_map[GX_MAX_TEXMAP];
    u8 tex_map_valid[GX_MAX_TEXMAP];
    GxTlutObj tlut[20];

    /* pixel engine */
    u8 alpha_comp0, alpha_ref0, alpha_op, alpha_comp1, alpha_ref1;
    u8 blend_type, blend_src, blend_dst, blend_logic;
    u8 z_enable, z_func, z_update, z_before_tex;
    u8 color_update, alpha_update;
    u8 dst_alpha_enable, dst_alpha;
    u8 cull;
    u8 pixel_fmt, z_fmt;
    u8 fog_type;
    f32 fog_start, fog_end, fog_near, fog_far;
    GXColor fog_color;
    u8 ztex_op, ztex_fmt;
    u32 ztex_bias;
    u32 scissor[4];        /* left, top, width, height */
    s32 scissor_off[2];
    u8 line_width, point_size;

    /* copies */
    u16 copy_src[4];       /* left, top, w, h */
    u16 copy_tex_dst[2];
    u8 copy_tex_fmt, copy_tex_mip;
    u16 copy_disp_dst[2];
    GXColor copy_clear_color;
    u32 copy_clear_z;
    f32 disp_yscale;

    /* sync */
    u16 draw_sync_token;
    u16 efb_w, efb_h;

    /* bounding box (GXReadBoundingBox) */
    u16 bbox[4]; /* left, top, right, bottom */

    /* Wide resolution modes (plat_gpu_wide_pad, gx_state.c gx_wide_update): proj and vp above are what the GPU uses;
     * proj_g and vp_g are what the game set (its getters, the bounding box and the window positions read these).
     * wide: 1 while a full-width perspective viewport is widened (the scissor is widened with it, build_sci). In
     * GC Native and 3DS Native proj == proj_g, vp == vp_g, wide == 0. */
    f32 proj_g[7];
    f32 vp_g[6];
    u32 wide;

    /* state version: bumped by every setter, so the emitter knows when to
     * rebuild the PICA state */
    u32 version;
} GxState;

extern GxState gx;
/* Core split S4 (switch gxsplit, gx_split.c; docs/PORT_3DS_CORESPLIT.md): the GX state the words side reads (PICA
 * state build, uniform rows, route, immediate conversion, texture lookups). &gx, except while gx_split.c decodes an
 * event: then the words side's own copy gx_split_w, filled only from the event ring. gxsplit=1 (the decode thread):
 * gx_split_w for good (only the decode thread reads GXW). */
extern GxState* gx_wp;
#define GXW (*gx_wp)
extern GxState gx_split_w;
/* The versions the words side reads (from the events while one decodes; else the setters' own counters).
 * gx_split_dec: this thread decodes events (per thread: 1 on the gxback thread for good, on the game thread only during
 * an inline decode). gx_split_thr: gxsplit=1 runs (the decode thread exists). */
extern __thread int gx_split_dec;
extern int gx_split_thr;
int gx_split_live_pub(int pb); /* the live change of gxsplitpub; 0 if the decode thread is not running */
/* gxsplit: the pipe context of the event being decoded (gx_pipe_in_list / gx_pipe_cur_list answer these on the words
 * side) */
extern int gx_split_w_inlist;
extern const void* gx_split_w_list;
extern u32 gx_split_w_nbytes;
extern u32 gx_split_w_xfv;
extern u64 gx_split_w_vdv;
#define GXW_XFV (__builtin_expect(gx_split_dec, 0) ? gx_split_w_xfv : gx_xf_version)
/* gxsplit (S5b): the 32-bit words of GxState written since the last state event, one bit per word (gx_wm), and a
 * summary bit per mark word (gx_wsum), so the event reads only the mark words that are set. Every setter that writes
 * GxState says which bytes it wrote (gx_cmark / gx_xf_mark / gx_tex_mark / gx_pix_mark are all this one mark); the
 * event copies the marked words (runs, gx_split.c) and nothing else. A setter that compares first and marks only the
 * words that differ (the matrix and texture loads) sends less. The copy fields are sent with copy events only. */
#define GX_NWORDS ((u32)(sizeof(GxState) / 4u))
#define GX_WM_WORDS ((GX_NWORDS + 31u) / 32u)
_Static_assert(sizeof(GxState) % 4u == 0, "gxsplit: GxState in words");
_Static_assert(GX_WM_WORDS <= 64u, "gxsplit: the mark summary is two 32-bit words");
extern u32 gx_wm[GX_WM_WORDS];
extern u32 gx_wsum[2]; /* bit i of gx_wsum[i >> 5]: gx_wm[i] has a bit set */
static inline void gx_wsum_set(u32 i) { gx_wsum[i >> 5] |= 1u << (i & 31u); }
/* words [a, b] of GxState */
static inline void gx_wmark_range(u32 a, u32 b) {
    const u32 i = a >> 5, j = b >> 5;
    if (__builtin_expect(i == j, 1)) {
        gx_wm[i] |= (~0u >> (31u - (b & 31u))) & (~0u << (a & 31u));
        gx_wsum_set(i);
    } else {
        gx_wm[i] |= ~0u << (a & 31u);
        gx_wsum_set(i);
        for (u32 k = i + 1u; k < j; k++) {
            gx_wm[k] = ~0u;
            gx_wsum_set(k);
        }
        gx_wm[j] |= ~0u >> (31u - (b & 31u));
        gx_wsum_set(j);
    }
}
static inline void gx_wmark(const void* p, u32 n) {
    const u32 off = (u32)((const u8*)p - (const u8*)&gx);
    gx_wmark_range(off >> 2, (off + n - 1u) >> 2);
}
/* the words of `mask` (bit k: word k) from word w0 of GxState, a mask of up to 32 words */
static inline void gx_wmark_mask(u32 w0, u32 mask) {
    const u32 i = w0 >> 5, s = w0 & 31u;
    gx_wm[i] |= mask << s;
    gx_wsum_set(i);
    if (s != 0 && (mask >> (32u - s)) != 0) {
        gx_wm[i + 1u] |= mask >> (32u - s);
        gx_wsum_set(i + 1u);
    }
}
#define gx_cmark gx_wmark
#define gx_xf_mark gx_wmark
#define gx_tex_mark gx_wmark
#define gx_pix_mark gx_wmark
/* A word of GxState written by an nmap delta. */
static inline void gx_mark_word(u32 w) {
    gx_wm[w >> 5] |= 1u << (w & 31u);
    gx_wsum_set(w >> 5);
}
extern u32 gx_vtx_version; /* gx_state.c: the vertex state same_state compares changed */
/* Bumped by every write to the vertex description or attribute formats of `gx`. 64 bits: never wraps. Caches
 * (the vertex plans, the nspr snapshot, nmap) compare it to see that the vertex state stood still. */
extern u64 gx_vdesc_ver;

/* Dirty classes (gxdirty, PORT_3DS_GX_PERF.md, "Core-2 round 2", stage 2; no switch since R1, PORT_3DS_SWITCHES.md):
 * a setter compares its arguments with the state it holds and returns at once when they are equal (no version
 * change); a setter that changes something sets the dirty bit of its class. ensure_state rebuilds only the dirty
 * classes into the kept PICA state and gives the back end the regions they fill (plat_gpu_set_state_dirty); the
 * uniform block rebuilds its clip rows only after a matrix or projection change and its texture rows only after a
 * texgen or texture matrix change.
 * gx_opt_dirty: 1; 2 (gxone=2 raises it) also makes every rebuild in full and compares (the kept PICA state, the
 * transform's flags, the uniform block): `gxdirty verify` lines. */
extern int gx_opt_dirty;
extern int gx_nmapfast; /* switch nmapfast (gx_ret.c): the native map parts' shortcuts */
/* switch c2cut (TEMPORARY; docs/PORT_3DS_60FPS_PATH.md, "Core 2 non-map cut"): 1 = all cuts, or the bits. */
extern int gx_c2cut;
enum {
    C2_ROWS = 1,    /* the uniform block of an immediate, indexed or list draw goes by its changed parts (nmapfast's) */
    C2_CONV = 2,    /* a nanim mesh is converted from its u16 tuples, with no widen pass */
    C2_ALL = C2_ROWS | C2_CONV,
    C2_VERIFY = 16, /* with the bits: compare the cut's result with the old path's (Debug) */
};
extern u32 gx_dirty;
/* gxsplit: the setters set gx_dirty (game side); the words side reads and clears GXWD. Off: GXWD is gx_dirty. On:
 * GXWD is the words side's own word; outside an event's decode it first takes the bits gx_dirty holds (a draw the
 * ring does not carry yet, gx_split.c notes them for the next event's state), so the two words together are the one
 * word of the run without the split. */
extern int gx_split_mode;
extern int gx_split_ref; /* gxsplitref is on (threaded split): 1, or 2 with the Debug hash and decode checks */
int gx_split_ref_check(void);
void gx_split_ref_bad(void);
extern int gx_verts_stable; /* gxsplitref: the vertices the draw now passes live in a display-list cache entry (stable until it is freed) */
u32* gx_split_wd_slow(void);
static inline u32* gx_wdp(void) { return __builtin_expect(gx_split_mode == 0, 1) ? &gx_dirty : gx_split_wd_slow(); }
#define GXWD (*gx_wdp())
/* Switch gxone (GX native step 2, docs/PORT_3DS_GX_NATIVE.md): 1 the dirty classes are interned by their GX bytes at
 * the draw boundary and the back end gets their ids (plat_gpu_set_state_one); 2 as 1 plus the back end's and
 * gx_opt_dirty 2's checks. Implies gxonehop=1. */
extern int gx_opt_one;
enum {
    GXD_TEV = 1u << 0,    /* TEV stages, order, registers, konst colours, swap tables, indirect */
    GXD_TEX = 1u << 1,    /* texture maps, TLUTs (and texture copies, conversions dropped) */
    GXD_PIX = 1u << 2,    /* alpha test, blend, depth, colour and alpha update, pixel format, fog, cull, ... */
    GXD_SCI = 1u << 3,    /* scissor, scissor offset, viewport */
    GXD_CHAN = 1u << 4,   /* colour channels, material and ambient colours, lights, texgens */
    GXD_STATE = 0x1Fu,    /* the classes build_dirty reads */
    GXD_CLIP = 1u << 5,   /* position or normal matrix, projection: the uniform block's clip rows (and light) */
    GXD_TEXROW = 1u << 6, /* texture matrix: the uniform block's texture rows */
    GXD_ALL = 0x7Fu
};
void gx_dirty_log(u32 frames); /* the gxthreadstats gxdirty line */
void gx_memo_log(u32 frames);  /* the gxthreadstats npcmemo lines (gx_memo.c) */
extern u32 gx_build_serial; /* bumped by every build of the PICA state (a build clears the dirty bits it used) */

/* ---- gx_draw.c: class records (switch nmap, stage 1b; gx_ret.c is the only user) ----
 * A record holds everything a build of the PICA state leaves behind (kept state, class ids, units, flags); putting
 * one in force needs no look at the GX state. gx_cls_epoch ends all records (a class table or the pool cleared). */
typedef struct GxClsRec GxClsRec;
extern u32 gx_cls_epoch;
typedef struct {
    u32 captured, shared, installed, same, texchecks, texbad, lutgone, pool_resets;
} GxClsStats;
extern GxClsStats gx_cls_st;
int gx_cls_on(void);
GxClsRec* gx_cls_capture(void); /* after gx_cls_build: the record of the state in force */
int gx_cls_install(GxClsRec* r);
void gx_cls_build(void); /* builds the PICA state of the GX state in force (ensure_state) */
u32 gx_cls_verify(u32* ncmp, u32* where);

/* ---- GX calls by value ----
 * One id per state call. Display lists the game records hold them as port
 * opcodes (gx_state.c, LEB128 words). gx_apply_call runs one through the
 * public GX function. Ids up to REC_SetTevIndirect are the ones display
 * lists can hold; the rest only name a call for the dedup table and gxown. */
enum {
    REC_SetVtxDesc = 1,
    REC_ClearVtxDesc,
    REC_SetVtxAttrFmt,
    REC_SetArray,
    REC_LoadPosMtx,
    REC_LoadNrmMtx,
    REC_LoadTexMtx,
    REC_SetCurrentMtx,
    REC_SetTexCoordGen2,
    REC_SetNumTexGens,
    REC_SetNumChans,
    REC_SetChanCtrl,
    REC_SetChanAmbColor,
    REC_SetChanMatColor,
    REC_LoadLightObj,
    REC_SetNumTevStages,
    REC_SetTevOrder,
    REC_SetTevColorIn,
    REC_SetTevAlphaIn,
    REC_SetTevColorOp,
    REC_SetTevAlphaOp,
    REC_SetTevColor,
    REC_SetTevColorS10,
    REC_SetTevKColor,
    REC_SetTevKColorSel,
    REC_SetTevKAlphaSel,
    REC_SetTevSwapMode,
    REC_SetTevSwapModeTable,
    REC_SetTevDirect,
    REC_LoadTexObj,
    REC_LoadTlut,
    REC_SetAlphaCompare,
    REC_SetBlendMode,
    REC_SetZMode,
    REC_SetZCompLoc,
    REC_SetColorUpdate,
    REC_SetAlphaUpdate,
    REC_SetCullMode,
    REC_SetFog,
    REC_SetScissor,
    REC_SetViewport,
    REC_SetProjection,
    REC_SetLineWidth,
    REC_SetNumIndStages,
    REC_SetTevIndirect,
    /* not held by display lists */
    REC_SetZScaleOffset,
    REC_SetScissorBoxOffset,
    REC_SetIndTexOrder,
    REC_SetIndTexCoordScale,
    REC_SetIndTexMtx,
    REC_SetDstAlpha,
    REC_SetPixelFmt,
    REC_SetZTexture,
    REC_SetCopyClear,
    REC_SetDispCopySrc,
    REC_SetDispCopyDst,
    REC_SetDispCopyYScale,
    REC_SetTexCopySrc,
    REC_SetTexCopyDst,
    REC_CopyTex,
    REC_CopyDisp,
    REC_DrawDone,
    REC_SetDrawSync,
    REC_ClearBoundingBox,
    REC_COUNT
};
/* Runs call `id` with its words through the public GX function (the caller translates). */
void gx_apply_call(u32 id, const u32* w);
/* ---- The setters' mode word (gx_state.c's REC macros, gx_frame.c) ----
 * `w`: 0 when no display list is being recorded, no primitive is open and gxown is off: every setter applies its call
 * at once (DD_APPLY). 2 (| GX_SET_MODE_OWN with gxown) otherwise: the full test (the gxown hook, the open primitive
 * is drawn first, a display list being recorded takes the call as a port opcode). One load decides the common case.
 * gx_set_mode_update() sets `w` again after every change of the display list being recorded, gx_prim_open, gxown and
 * the switches the `fifo` word reads. `fifo` (switch gxfifo, gx_state.c's FIFO_PUB): `w` when `w` is not 0; else -1
 * (as intptr_t): the fast body (gxfifo=1, no gxstatededup); 3: gxfifo=2's check (same conditions); 0: the old body
 * applies the call. */
extern struct GxSetMode {
    uintptr_t w;
    uintptr_t fifo;
} gx_set_mode;
void gx_set_mode_update(void);
/* Switch gxfifo (default 0; docs/PORT_3DS_GX_NATIVE.md, revised plan step 2): 1 FIFO-cheap setters, 2 verify. */
extern int gx_opt_fifo;
void gx_fifo_log(u32 frames);
void gx_frame_init(void); /* GXInit, game thread (the first call): the memory hooks, the switches of the stats */
/* Compiled TEV setups are kept and reused (gxstatecache, PORT_3DS_GX_PERF.md, "Core-2 round 2", stage 2; no switch
 * since R1). gx_opt_statecache: 1; 2 (gxstatecache=2, a verify kept for the gxlobj and nmap gates, Debug mode only)
 * compiles every reused TEV result again and compares.
 * Switch gxstatededup: a state call whose words equal the last ones applied for the same piece of state returns
 * before it touches anything (no version change, so no rebuild).
 * gx_dd_apply_same: 1 when `gx` already holds call `id` with these words (the caller returns); else the words are
 * noted and the caller applies them. Every setter that writes a piece of state the table covers asks first. */
extern int gx_opt_statecache;
extern int gx_opt_statededup; /* switch gxstatededup (default 0): the early return of unchanged state calls */
int gx_dd_apply_same(u32 id, const u32* w, u32 n);
int gx_dd_probe(u32 id, const u32* w, u32 n); /* gxown census: same / changed / no slot (1 / 0 / -1) */
void gx_dd_apply_forget(void); /* `gx` was changed behind the setters (gx_state_init) */
void gx_tev_memo_log(u32 frames, u32 dda_skipped, u32 dda_calls);

/* Fence points (the places where the GameCube game waits for the GPU or needs its result). gx_split_fence(why)
 * (gx_split.c) is the call: with gxsplit=1 the game thread waits there until the words side has decoded every event
 * written before; otherwise it returns at once. */
enum { GXF_SYNC, GXF_DRAWDONE, GXF_READBACK, GXF_RELEASE, GXF_FULL, GXF_VERIFY, GXF_COUNT };
void gx_frame_fence_add(int why, u64 ticks); /* gxsplit=1: a fence wait, in the gxthread line's fences */
void gx_frame_copydisp(void);                /* game thread, GXCopyDisp: per-frame counters */
void gx_frame_start(void);     /* game thread, GXInvalidateVtxCache: the retrace wait ended */
void gx_frame_sync_mark(void); /* game thread, GXReadDrawSync: the frame's draw sync */
/* gx_misc.c: GXCopyDisp's body */
void gx_copy_disp(void* dest, GXBool clear, const void* caller);

/* ---- gx_pipe.c ---- */
/* Write-gather pipe: 8-byte slots (GXVert.h on ports). */
extern volatile PPCWGPipe* port_gx_wg_ptr;
void gx_pipe_alloc(void); /* the pipe tables (heap, not .bss); once, from gx_opts_init */
extern volatile PPCWGPipe* port_gx_wg_end;
void gx_pipe_reset(void);
/* Display list recording (GXBeginDisplayList .. GXEndDisplayList). */
int gx_dl_recording(void);
void gx_dl_put(const void* bytes, u32 n);
void gx_call_list(const void* list, u32 nbytes, const void* caller);
/* Port opcodes for state calls inside a display list (0xC0..0xFF). */
enum {
    GXDL_OP_PORT = 0xC0,
    /* a primitive kept as its raw writes: prim|fmt u8, count u16, writes u32, then each write as u32 */
    GXDL_OP_RAW_PRIM = 0xC1,
};

/* ---- gx_draw.c ---- */
/* Transforms, lights and texture-maps n assembled vertices of primitive
 * `prim` and records them as triangles. */
void gx_draw_vertices(u8 prim, const GxVertex* v, u32 n);
void gx_draw_frame_begin(void);
void gx_draw_frame_end(void);
/* Something build_state reads changed outside GxState (a texture copy): the next draw rebuilds. */
void gx_draw_state_lost(void);
extern u32 gx_stat_draws, gx_stat_vertices, gx_stat_copies;
extern u32 gx_stat_draws_done;
#define gx_draws_total() (gx_stat_draws_done + gx_stat_draws) /* monotonic; gx_stat_draws restarts every frame */
/* A/B switches of the state work (read once by gx_opts_init; default 1 unless noted):
 *   gxstatever (default 0): skip rebuilds whose state is unchanged;
 *   gxfogcache: the fog LUT is recomputed only when the fog parameters change;
 *   gxunlit:    unlit colour channels skip channel_color. */
extern int gx_opt_statever, gx_opt_fogcache, gx_opt_unlit;
void gx_opts_init(void);

/* ---- gx_tex.c ---- */
/* Converted texture for texture map slot `map` (handle 0 if none). */
u32 gx_tex_handle_for(int map, u16* out_w, u16* out_h);
/* Fills the filter fields of a texture unit for the texture gx_tex_handle_for just returned for `map`. */
void gx_tex_unit_sampler(PlatGpuTexUnit* tu, const GxTexObj* t, int map);
void gx_tex_invalidate_all(void);
void gx_tex_frame_end(void);
/* texfmtlog (Debug mode): note the texture a state build looked up for a unit (see gx_tex.c) */
extern int gx_texfmtlog_on;
void gx_tex_fmtlog_note(const GxTexObj* t, u32 handle);
u32 gx_tex_uploads_this_frame(void);
/* changes whenever a handle a lookup gave may be gone or shadowed (an entry freed, the copy registry changed) */
u32 gx_tex_lookup_gen(void);
u32 gx_tex_frame_no(void); /* the tier's frame: each entry is checked against its memory once per frame */
u32 gx_tex_copy_target(const void* addr, u16 w, u16 h, u8 fmt);
/* A memory report (plat/memstable.h kinds, or GX_MEM_MOVE with `src`) for the copy registry; any thread. */
enum { GX_MEM_MOVE = 4 };
void gx_tex_mem_event(int kind, const void* p, u32 n, const void* src);
int gx_quiesce(void);
void gx_tex_init(void);
void gx_state_init(u16 efb_w, u16 efb_h);
extern int gx_bbox_active;
extern int gx_opt_vshbbox; /* switch gxvshbbox */
extern int gx_opt_vshlit;  /* switch gxvshlit */
extern int gx_opt_vshtg;   /* switch gxvshtg */
extern int gx_opt_vshlit2, gx_opt_vshpost, gx_opt_vshpal; /* switches gxvshlit2, gxvshpost, gxvshpal (gx_draw.c) */
void gx_bbox_clear(void);
void gx_bbox_read(u16* out);
void gx_bbox_counts(u32* reads, u32* mism);
extern void** gx_bbx_hint;     /* set before gx_draw_vsh: the cache entry's box record (switch gxbbox) */
void gx_bbx_free(void* p);
void gx_bbox_stats_log(u32 frames); /* the gxthreadstats bbox line */
extern u32 gx_stat_fog_sets;          /* GXSetFog calls with a fog type, since the last fog line */
void gx_fog_stats_log(u32 frames);  /* the gxthreadstats fog line (Debug mode) */
/* Decodes a GameCube-format texture to RGBA8 (row-major). */
void gx_tex_decode_rgba8(const u8* src, u32 w, u32 h, u32 fmt, const u16* tlut, u32 tlut_fmt, u8* out);

/* ---- gx_tev.c ---- */
/* Fills the combiner part of `st` from the TEV state. */
void gx_tev_compile(PlatGpuState* st);
/* One more stage after the compiled ones: PREV lerped toward the fog colour (r | g << 8 | b << 16) by the red of
 * the texture on `unit` (the fog ramp). Returns 0, and changes nothing, when six stages are in use already. */
int gx_tev_add_fog(PlatGpuState* st, int unit, u32 rgb);
/* The same through a table of compiled setups (gxstatecache): the key is every byte the compile reads. */
void gx_tev_compile_memo(PlatGpuState* st);

/* ---- dl encoding helpers (gx_state.c) ---- */
void gx_dl_replay_port_op(const u8** p, const u8* end);
/* ---- nmap (gx_ret.c, port3ds/gx_ret.h) ---- */
int gx_pipe_state_list(const void* list, u32 nbytes); /* gx_pipe.c: state calls only; 0 at a primitive */
/* gx_dlcache.c: the open batch when it holds exactly these n lists, all called (index + 1; 0: none) */
u32 gx_dlcache_open_tok(const void* const* lists, const u32* sizes, u32 n);
/* gx_dlcache.c: draws batch `tok` as the n list calls would (open, every member, close); 0: not drawn */
int gx_dlcache_run_lists(u32 tok, const void* const* lists, const u32* sizes, u32 n);
int gx_dlcache_batches_on(void); /* gxbatch on and the cache enabled */
/* plmap (plist.h, gx_dlcache.c): a batch drawn from an item's event. begin/done: game side; pl_w: words side */
int gx_dlcache_pl_begin(u32 tok, const void* const* lists, const u32* sizes, u32 n, u32* tg);
void gx_dlcache_pl_done(u32 tok);
int gx_dlcache_pl_w(u32 tok, u32 tg, u32 vtxv);
int gx_dlcache_tok_valid(u32 tok, const void* const* lists, const u32* sizes, u32 n); /* nmap=2: tok still names the lists' live batch */
/* gxsdl (gx_state.c): applies the pre-decoded state calls at the start of a list, returns the bytes covered */
/* `hint` (or NULL): a u16 that keeps the entry's slot, so the next call of the same list skips the hash and the probe */
u32 gx_sdl_run(const u8* list, u32 nbytes, u16* hint);
/* Decodes the leading NOPs and port opcodes of a list into calls (id | count << 8, then the words; at most cap
 * words, *nw gets the number written); returns the bytes they cover. */
u32 gx_sdl_scan(const u8* list, u32 nbytes, u32* out, u32 cap, u32* nw);
/* gx_dlcache.c: set by the call that found an uncacheable (state-only) list's entry; the slot hint of gx_sdl_run for it.
 * NULL when the last call found no such entry. */
extern u16* gx_sdl_hint;

/* gx_pipe.c: a GXBegin not yet closed by GXEnd (see gx_end_open_primitive). */
extern int gx_prim_open;
void gx_end_open_primitive(const void* caller);
static inline int gx_prim_is_open(void) { return gx_prim_open; }
/* gx_set_mode.w first: 0 holds only with no primitive open. */
#define GX_CLOSE_PRIMITIVE()                                     \
    do {                                                         \
        if (gx_set_mode.w != 0 && gx_prim_is_open()) {           \
            gx_end_open_primitive(__builtin_return_address(0)); \
        }                                                        \
    } while (0)

extern __thread void* gx_begin_caller; /* per thread: gxsplit=1's decode thread sets its own from the events */
int gx_draw_dumping(void); /* switch gxdump: this frame is logged */

/* ---- gx_perf.c: per-frame counters (switch gxstats=N logs them every N frames) ---- */
typedef struct {
    /* u32 counters (summed word by word up to t_frame) */
    u32 dl_calls, dl_bytes, dl_verts;
    u32 dl_new, dl_repeat, dl_again, dl_changed, dl_repeat_bytes;
    u32 dl_vtx_only, dl_state_only, dl_mixed, dl_raw;
    u32 imm_prims, imm_verts;
    u32 xf_draws, xf_verts, tris_out, tris_culled, lines;
    u32 builds;
    u32 v_pnmtxidx, v_texmtxidx, v_nrm, v_behind;
    u32 v_prim[7]; /* quads, tris, strips, fans, lines, line strips, points */
    u32 v_unlit, v_lit, v_light_evals, v_spot, v_spec, v_distattn, v_second_chan, v_vtx_src;
    u32 v_tg_2x4, v_tg_3x4, v_tg_other, v_tg_pos, v_tg_nrm, v_tg_tex, v_tg_color, v_tg_post, v_tg_normalize;
    u32 max_pnmtx_in_draw;
    u32 builds_same; /* version changes with the state build_state reads unchanged (no rebuild) */
    u32 bbox_draws, bbox_verts; /* shader-path draws while the bounding box is armed (positions on the CPU) */
    /* u64 times in system ticks */
    u64 t_frame, t_dl, t_dl_decode, t_imm, t_imm_decode, t_state, t_xform, t_emit, t_cache;
    /* game thread: waits in GXDrawDone and at the frame's submit, and the gap from the end of GXCopyDisp to the
     * next frame's first GXInvalidateVtxCache (DEMOBeforeRender), which is the draw-sync check and the retrace wait */
    u64 t_sync, t_present, t_idle;
    u64 t_bbox; /* the CPU bounding box of shader-path draws */
} GxPerf;
extern GxPerf gx_perf;
extern int gx_perf_on; /* -1 until the first frame reads the switch */
#ifdef TTYD_RETAIL
#define gx_perf_on 0 /* the TTYD_RETAIL build: every gxstats hook compiles out (gx_perf.c #undefs it) */
#endif
void gx_perf_dl(const void* list, u32 nbytes);
void gx_perf_frame(void);
u32 gx_perf_frame_no(void);
/* Fast content hash (word at a time). */
u32 gx_hash32(const void* data, u32 n, u32 seed);
#define GX_PERF_T() (gx_perf_on > 0 ? plat_ticks() : 0)
extern u64 gx_perf_drawdone_end; /* tick GXCopyDisp returned (0: counted) */

/* Equality of n bytes a word at a time (ARMv6 loads unaligned words), for the
 * small compares on hot paths: newlib's memcmp goes byte by byte unless both
 * pointers are word-aligned. */
static inline int gx_mem_equal(const void* a, const void* b, u32 n) {
    const u8* p = (const u8*)a;
    const u8* q = (const u8*)b;
    for (; n >= 4; n -= 4, p += 4, q += 4) {
        u32 x, y;
        __builtin_memcpy(&x, p, 4);
        __builtin_memcpy(&y, q, 4);
        if (x != y) {
            return 0;
        }
    }
    while (n-- != 0) {
        if (*p++ != *q++) {
            return 0;
        }
    }
    return 1;
}

/* ---- gx_dlcache.c: decoded display-list cache (switch gxcache) ----
 * State is owned by the thread that translates GX (today the game thread);
 * the decode inputs come in through `st`. */
int gx_dlcache_enabled(void);
/* 1: the list was drawn from the cache. 0: run it (with capture, if set up). */
int gx_dlcache_call(const GxState* st, const void* list, u32 nbytes);
void gx_dlc_cap_finish(const GxState* st, u32 kind);
GxVertex* gx_dlc_cap_reserve(u8 fmt, u32 n);
void gx_dlc_cap_draw(u8 prim, const GxVertex* v, u32 n);
extern int gx_dlc_capturing;
/* the array indices the list's vertices read, in decode order (a list
 * that reads more than the capture holds is not cached) */
#define GX_DLC_IDX_CAP (8192 * 12)
extern u16* gx_dlc_idx; /* GX_DLC_IDX_CAP entries */
extern u32 gx_dlc_nidx;
static inline void gx_dlc_track(int attr, u32 idx) {
    (void)attr;
    if (gx_dlc_nidx < GX_DLC_IDX_CAP) {
        gx_dlc_idx[gx_dlc_nidx] = (u16)idx;
    }
    gx_dlc_nidx++;
}
void gx_dlcache_frame(void);
void gx_dlcache_form_finalize(void); /* gxsplit: the frame's batch runs formed (game thread, the words side idle) */
void gx_dlcache_log(u32 frames);

/* One draw of a cached list (a captured primitive): vertices [first, first + count). */
typedef struct {
    u8 prim;
    u8 pad;
    u16 count_hi; /* unused: counts fit 16 bits (chunks of at most 4096) */
    u32 first;
    u32 count;
} GxDlcDraw;

/* ---- gx_vsh.c: the vertex-shader path (switch gxvsh, default 1) ----
 * A cached list's vertices as a PICA stream (linear memory, built once), and
 * the pass-group table that decides, per group of draws sharing a matrix,
 * projection and viewport, whether the GPU or the CPU transforms them. */
extern u32 gx_xf_version; /* bumped by matrix, projection and current-matrix changes (gx_state.c) */
extern int gx_vsh_on;
extern int gx_vsh_imm_on; /* switch gxvshimm */
extern int gx_vsh_noted; /* the draws being made were routed already (a cached list replayed on the CPU) */

/* Why a draw cannot take the shader path (a bit each; the census counts them). */
enum {
    GXV_R_IMM = 1u << 0,       /* immediate mode (GXBegin) */
    GXV_R_MISS = 1u << 1,      /* a list decoded, not drawn from the cache */
    GXV_R_PNMTXIDX = 1u << 2,  /* per-vertex matrix index */
    GXV_R_TEXMTXIDX = 1u << 3, /* per-vertex texture matrix index */
    GXV_R_PRIM = 1u << 4,      /* lines or points */
    GXV_R_SLOTS = 1u << 5,     /* more than 3 texture coordinate attributes */
    GXV_R_POOL = 1u << 6,      /* no stream memory */
    GXV_R_BBOX = 1u << 7,      /* bounding box armed */
    GXV_R_LIT = 1u << 8,       /* GX lighting on the colour used */
    GXV_R_TWOCHAN = 1u << 9,   /* a texgen reads a colour (or SRTG) */
    GXV_R_CLR1 = 1u << 10,     /* colour channel 1 from the vertex */
    GXV_R_TGFUNC = 1u << 11,   /* texgen not MTX2x4 */
    GXV_R_TGSRC = 1u << 12,    /* texgen source not a texture coordinate */
    GXV_R_TGPOST = 1u << 13,   /* post-transform texture matrix */
    GXV_R_GROUPFULL = 1u << 14,/* the pass-group table is full */
    GXV_R_COUNT = 15
};

typedef struct {
    u32 seg;           /* pool segment */
    u32 first, nverts; /* vertices in the segment */
    u32 layout;        /* PLAT_VSH_* layout word */
    u8 posk;           /* position = s16 x 2^-posk (0 for floats) */
    u8 attr_slot[8];   /* stream slot of GX_VA_TEX0 + n, 0xFF when absent */
    u8 slot_k[3];
    u32 nidx;
    u32 bytes;         /* memory it takes (vertex bytes and this struct), for the cache budget */
    const u16* lidx;   /* the triangle list in linear memory beside the segments (drawn in place), or NULL */
    u32 iseg, ifirst;  /* its index segment and first index there (lidx != NULL) */
    u16 idx[];         /* triangle list, indices from the segment's base; filled only when lidx is NULL */
} GxVshStream;
#define GXV_STREAM_BYTES 36u /* what the struct counted towards `bytes` before lidx: keeps the cache budget unchanged */

void gx_vsh_init(void);
/* The stream of a cache entry, or NULL with *reason set. */
GxVshStream* gx_vsh_stream_build(const GxVertex* v, u32 nv, const GxDlcDraw* d, u32 nd, const u8* vtx_desc,
                                 const GxAttrFmt (*vat)[GX_VA_MAX_ATTR], u8 fmt_mask, u32* reason);
/* dlcjob (gx_dlcache.c): the build split in a pure part (any thread) and the placement (game thread). */
typedef struct {
    u32 why; /* GXV_R_* (0: buildable; the fields below are set only then) */
    int posk;
    int sk[3];
    u32 nslots, nrm, stride, layout, nidx;
    int32_t off[6];
    u8 slot_attr[3];
    u8 attr_slot[8];
} GxVshPrep;
u32 gx_vsh_stream_prep(const GxVertex* v, u32 nv, const GxDlcDraw* d, u32 nd, const u8* vtx_desc,
                       const GxAttrFmt (*vat)[GX_VA_MAX_ATTR], u8 fmt_mask, GxVshPrep* p);
void gx_vsh_stream_fill(const GxVshPrep* p, const GxVertex* v, u32 nv, const GxDlcDraw* d, u32 nd, u8* out, u16* ix,
                        u32 first);
GxVshStream* gx_vsh_stream_place(const GxVshPrep* p, u32 why, u32 nv, const u8* bytes, const u16* ix, u32* reason);
void gx_vsh_stream_free(GxVshStream* s); /* the vertices are reused only after the frames in flight */
const void* gx_vsh_stream_base(const GxVshStream* s);
/* Routes one draw under position matrix `pnmtx`: `reasons` 0 for a shader-eligible
 * cached list (`list`, `nbytes`), else why not. Returns 1 for the shader path. */
int gx_vsh_route(u32 pnmtx, u32 reasons, const void* list, u32 nbytes, u32 nverts, int imm);
extern u32* gx_vsh_rec_hint; /* set before gx_draw_vsh: where the list's pass-group record index is remembered */
/* Immediate mode: a draw's vertices in this frame's ring (gx_vsh.c). */
typedef struct {
    const void* base; /* stream base (a ring chunk) */
    u32 layout;
    u8 attr_slot[8];  /* stream slot of GX_VA_TEX0 + n, 0xFF when absent */
    const u16* idx;   /* triangle list from the chunk base */
    u32 nidx;
} GxVshImm;
u32 gx_vsh_imm_reasons(u8 prim, u32 n);
int gx_vsh_imm_room(u32 n);
const GxVshImm* gx_vsh_imm_build(u8 prim, const GxVertex* v, u32 n);
/* gxvshpal: the same, with 3 x the vertex's position matrix index in the normal slot's x (y, z 0) */
const GxVshImm* gx_vsh_imm_build_pal(u8 prim, const GxVertex* v, u32 n);
/* The ring's vertex layout: byte offsets of position, colour, slots 0..2, normal; returns the stride. */
u32 gx_vsh_imm_layout(int32_t off[6]);
void gx_vsh_imm_write(const GxVertex* v, u32 n, const u8* vtx_desc, u8* out, u8 attr_slot[8]);
u8* gx_vsh_imm_dst(void); /* where the next draw's vertices go (gx_vsh_imm_room checked) */
const GxVshImm* gx_vsh_imm_done(u8 prim, u32 n, const u8 attr_slot[8]);

/* ---- Immediate primitives straight into the ring (gximmdirect, PORT_3DS_GX_PERF.md, "Core-2 round 2", stage 4;
 * no switch since R1) ----
 * GXEnd writes an immediate primitive's vertices straight from the pipe writes (indexed attributes read from their
 * arrays then) into the ring in its PICA layout, with no GxVertex, when the draw takes the shader path.
 * gx_draw_imm_route (gx_draw.c) routes the draw before it is decoded. */
enum { GXI_OLD, GXI_SHADER, GXI_CPU, GXI_NONE, GXI_DONE /* gxsplit: drawn by the words side (any path) */ };
int gx_draw_imm_route(u8 prim, u32 n, const void* caller);
void gx_draw_imm_shader(const GxVshImm* im, u32 n);
void gx_draw_vertices_cpu(u8 prim, const GxVertex* v, u32 n); /* routed already: the CPU path */
/* gx_pipe.c: the converter (vertex state g) */
int gx_imm_convert(const GxState* g, u8 fmt, const PPCWGPipe* sl, u32 n, u8* out, u8 attr_slot[8]);
/* ---- Switch gximmfl (GX native step 4, docs/PORT_3DS_GX_NATIVE.md; default 0; needs gxchunk) ----
 *   1: GXEnd routes an immediate primitive with the eligibility bits its classes carry (the vertex class's plan, the
 *      uniform block's parts), converts it into the ring chunk and writes the draw into the frame list in one pass
 *      (plat_gpu_imm_begin/end: uniform rows, class blocks whose ids changed, the packet; the triangle indices
 *      straight into the record's index arena). The pass-group route and its K-frame hysteresis are kept: the same
 *      words as gximmfl=0.
 *   2: as 1, and each draw's old-path route bits and indices are compared on the game thread, its words through the
 *      register-file model by the back end (`gximmfl frame` lines). */
extern int gx_opt_immfl;
int gx_draw_imm_fl(u8 prim, u8 fmt, const PPCWGPipe* sl, u32 n); /* GXI_*; GXI_SHADER: drawn */
void* gx_imm_plan(u8 fmt, u32* vwhy);
void gx_imm_convert_plan(void* plan, const PPCWGPipe* sl, u32 n, u8* out, u8 attr_slot[8]);
/* Retained objects (switch nanim, gx_nobj.c): a baked mesh drawn as one gximmfl draw (GXI_*), the pipe readied */
/* sl NULL (c2cut conv bit): the tuples t16 (u16, n vertices of the plan's slots) are converted as they are */
int gx_draw_indexed_fl(u8 fmt, const PPCWGPipe* sl, const u16* t16, u32 n, const u16* idx, u32 nidx, const void* ident,
                       u32* why);
/* c2cut conv bit: a plan with index steps only reads u16 tuples; the same bytes as gx_imm_convert_plan of the widened slots */
int gx_imm_plan_idx16(void* plan);
void gx_imm_convert_plan16(void* plan, const u16* t, u32 n, u8* out, u8 attr_slot[8]);

/* c2par (switch, docs/PORT_3DS_60FPS_PATH.md "Core 2 split"): the vertex conversion of a baked mesh as a job for a worker. */
enum { IS_SKIP, IS_COMP, IS_COMP_IDX, IS_CLR, IS_CLR_IDX };
typedef struct {
    u8 op;
    u8 type;  /* GXCompType, or the colour format */
    u8 n;     /* components (IS_COMP*), slots skipped (IS_SKIP) */
    u8 idx16; /* the index is u16 */
    s16 dst;  /* byte offset in the vertex */
    u8 rgb;   /* colour: alpha forced to 255 */
    u8 so;    /* the step's first slot in a vertex */
    f32 sc;
    const u8* base;
    u32 stride;
} ImmStep;
#define C2P_MAXSTEPS 12
typedef struct GxConvJob {
    u8 ns, vs, nf;
    u32 stride, n;
    const u16* t;
    u8* out;
    u8 fw[16];
    u32 fv[16];
    ImmStep st[C2P_MAXSTEPS];
} GxConvJob;
int gx_imm_conv16_job(void* plan, const u16* t, u32 n, u8* out, u8 attr_slot[8], GxConvJob* j);
void gx_conv16_job_run(const GxConvJob* j); /* pure; any thread */
void gx_imm_conv16_check(void* plan, const u16* t, u32 n, const u8* got); /* c2cut verify */
void gx_c2_log(void);
int gx_pipe_native_begin(const void* ident);
/* Core-split S1 (docs/PORT_3DS_CORESPLIT.md; Debug mode only, port3ds/game/gx/gx_draw.c): gx_split_dbg bit 0 is
 * ablate=gxwords (the words side returns early at the draw boundary), bit 1 is gxsplitcnt=1 (the counters). */
extern int gx_split_dbg;
extern int port_abl_gxw;
extern int port_abl_nmapw;
extern int gx_abl_warm; /* S9 ablation: the open being decoded is a warm native part's: ens/vsh/rows are skipped */
extern int gx_abl_native; /* S9 ablation: the next batch open belongs to a native part (its class mark came before) */
extern int port_abl_on;
int port_abl_probe(void);
typedef struct {
    u32 ens, ens_dirty, cls_calls;                /* ensure_state calls, those with a dirty class, gx_ret_classes calls */
    u32 d_n[7], d_bytes[7];                       /* dirty classes (TEV TEX PIX SCI CHAN CLIP TEXROW): events, est. bytes */
    u32 b_list, b_batch, b_imm, b_idx, b_verts;   /* draw boundaries by kind */
    u32 list_calls;                               /* GXCallDisplayList calls (a batch's members count each) */
    u32 imm_prims, imm_verts, imm_bytes;          /* immediate primitives, vertices, raw pipe bytes */
    u32 idx_draws, idx_verts, idx_bytes, idx_idx; /* nanim draws, unique vertices, their pipe bytes, indices */
} GxSplitCnt;
extern GxSplitCnt gx_sc;
void gx_split_init(void);
void gx_splitcnt_log(u32 frames);
void gx_split_note_dirty(u32 d); /* counters: the dirty classes d (GXD_* bits) */
/* gxsplit (gx_split.c): the event ring. Game side: gx_split_imm in place of gx_draw_imm_fl (same answer), the copy
 * events after GXCopyTex's and GXCopyDisp's game-side parts. Words side: gx_copy_tex_w, gx_copy_disp_w (gx_misc.c). */
void gx_split_ring_init(void);
int gx_split_imm(u8 prim, u8 fmt, const PPCWGPipe* sl, u32 n, u32 nslots);
void gx_split_copy_tex(void* dest, GXBool clear);
void gx_split_copy_disp(GXBool clear, const void* caller);
void gx_split_log(u32 frames);
/* gxsplit S5: any other words-side step as an event. The game side opens a call event (a state event first unless
 * `nostate`: a step that reads no GX state, such as a batch's close), writes `nw` argument and payload words at the
 * pointer it gets, and closes it: inline, the event is decoded at once and fn's answer comes back. NULL from the
 * open: the event does not fit (the caller takes the direct route). fn runs on the words side with the words. */
typedef u32 (*GxSplitFn)(const u32* a);
/* flags: GXS_NOSTATE (no state event first), GXS_SYNC (the caller reads the answer: gxsplit=1 waits for the decode;
 * without it the call is asynchronous and close's value means nothing) */
enum { GXS_NOSTATE = 1, GXS_SYNC = 2 };
u32* gx_split_call_open(GxSplitFn fn, u32 nw, int flags);
u32 gx_split_call_close(u32 nw); /* nw: the words written (at most the open's) */
/* A sync call (open, copy the n words, close): its answer; gxsplit=1: the game thread waits for it, so fn may read game
 * memory in place (the oversize draws). */
u32 gx_split_sync(GxSplitFn fn, const u32* a, u32 n, int nostate);
/* gxsplit=1: the game thread waits until the decode thread decoded everything written (GXF_* why, for the counters).
 * Inline: the pending nmap steps decoded. No-op on the decode thread and with gxsplit off. */
void gx_split_fence(int why);
int gx_split_idle(void); /* no events pending (always 1 unless gxsplit=1) */
void gx_split_frame_stats(u32 frames, char* out, u32 cap); /* the `gxthread   split frame` line's fields */
/* game side, gxsplit=1: true on the game thread (the words side runs elsewhere) */
static inline int gx_split_thr_game(void) { return __builtin_expect(gx_split_thr, 0) && !gx_split_dec; }
/* gx_pipe.c, game side: in list, list, bytes of the display list being run (out[3]) */
void gx_pipe_ctx_g(u32* out);
void gx_imm_layout_init(void);
u32 gx_imm_plan_slots_g(u8 fmt); /* pipe slots per vertex of format fmt under gx (game side) */
int gx_draw_imm_old_g(void);      /* gx_draw_imm_old from the game side's state (gx) */
int gx_draw_indexed_old_g(void);  /* gx_draw_indexed_fl's GXI_OLD test from the game side's state */
/* gxsplit, words side: a nanim mesh (n unique vertices in pipe slots sl, triangle list idx) on the CPU path */
void gx_imm_cpu_indexed_w(u8 fmt, const PPCWGPipe* sl, u32 n, const u16* idx, u32 nidx);
void gx_split_call_abort(void); /* the open call event dropped (the caller goes direct, the ring drained) */
/* nmap steps as marks (gx_split.c) and their words-side parts (gx_ret.c) */
void gx_split_nmap_ctx(void);
void gx_split_nmap_cls(void* cls);
void gx_split_nmap_after(int touched);
typedef struct GxRetState GxRetState; /* port3ds/gx_ret.h */
void gx_split_pl(const void* it, const GxRetState* st, u32 tok, u32 tg); /* plmap: an item's event (plist.h) */
void gx_split_pl_stats(u32* items, u32* vsbad); /* words-side totals, then cleared (any thread; plain loads) */
void gx_ret_w_ctx(void);
void gx_ret_w_cls(void* cls);
void gx_ret_w_after(int touched);
/* span records (gx_imm_spans) in force for the decoding draw: the words side's array bases point into them */
void gx_split_span_apply(const u32* sp, u32 nw);
void gx_split_span_restore(void);
#define GX_SPLIT_SPAN_MAX_W 8192u /* span words of one event; more: the direct route */
static inline int gx_split_game(void) { return __builtin_expect(gx_split_mode != 0, 0) && !gx_split_dec; }
/* Debug tool gxbprof=N (core split S8; Debug mode only, with gxsplit=1; no lifecycle): a profile of the gxback thread.
 * Every stage below is a push/pop pair; time is exclusive (an inner stage stops its outer's clock), and so are the
 * frame-list words (plat_gpu_words_now) written while a stage is on top. One `gxbprof` line set every N frames, logged
 * by gxback itself. The cost of one charge (one tick read, calibrated at start) is taken off ("net"). Off: one load and
 * branch per site. The outer stages are the event kinds (calls by their function); the inner ones the words side's
 * steps. */
enum {
    GBP_IDLE,   /* gxback between events: the decode loop, its spins (busy, not decoding) */
    GBP_STATE,  /* EV_STATE: the state words into gx_split_w */
    GBP_NCTX,   /* nmap context (gx_ret_w_ctx) */
    GBP_NAFTER, /* nmap after step (gx_ret_w_after) */
    GBP_NCLS,   /* nmap classes (gx_ret_w_cls, after a state event) */
    GBP_IMM,    /* EV_IMM: slots back, spans, gx_draw_imm_fl's rest */
    GBP_VERTS,  /* EV_VERTS: gx_draw_vertices */
    GBP_COPY,   /* EV_COPYTEX */
    GBP_DISP,   /* EV_COPYDISP: frame end, texture frame end, frame begin */
    GBP_ENS,    /* ensure_state: the dirty classes to PICA state (build_dirty) */
    GBP_VSH,    /* vsh_state: the uniform block and reasons (vsh_prepare) */
    GBP_ROUTE,  /* gx_vsh_route / gx_vsh_batch_route */
    GBP_ROWS,   /* plat_gpu_vsh_light, plat_gpu_vsh_const(_d): the uniform rows into the frame list */
    GBP_EMIT,   /* the draw packet: plat_gpu_vsh_draw(l), plat_gpu_imm_begin/end, the chunk draw, per-draw batch draws */
    GBP_CHUNKB, /* the chunk build after a batch's full use */
    GBP_REPLAY, /* a list hit or a refused batch member replayed on the CPU path */
    GBP_CONV,   /* gx_imm_convert_plan (immediate and nanim conversion) */
    GBP_CPU,    /* gx_imm_cpu_w / gx_imm_cpu_indexed_w: the CPU path of immediate and nanim draws */
    GBP_CHUNK,  /* plat_gpu_chunk_draw (a batch's prebuilt chunk; inside GBP_EMIT) */
    GBP_BEND,   /* gx_draw_batch_end (route counts, fog counts) */
    GBP_ENS0,   /* ensure_state with no dirty class (GBP_ENS: with one) */
    GBP_VSH0,   /* vsh_state with nothing to rebuild (GBP_VSH: with a part rebuilt) */
    GBP_IBEG,   /* plat_gpu_imm_begin (with the c2cut rows bit: the light and uniform block before it; inside GBP_EMIT) */
    GBP_IIDX,   /* the nanim index rebase (inside GBP_EMIT) */
    GBP_IEND,   /* plat_gpu_imm_end (inside GBP_EMIT) */
    GBP_WIDEN,  /* w_nanim: the tuples widened to pipe slots (a switch off c2cut conv) */
    GBP_FN0,    /* EV_CALL / EV_CALLNS: one bucket per function (the first GBP_NFN seen), the rest in the last */
    GBP_NFN = 12,
    GBP_CAL = GBP_FN0 + GBP_NFN, /* calibration */
    GBP_N
};
extern int gx_bp_on;
int gx_bp_push_slow(int st);
void gx_bp_pop_slow(void);
static inline int gx_bp_push(int st) { return __builtin_expect(gx_bp_on, 0) && gx_split_dec ? gx_bp_push_slow(st) : 0; }
static inline void gx_bp_pop(int p) {
    if (__builtin_expect(p, 0)) {
        gx_bp_pop_slow();
    }
}
GxSplitFn gx_nobj_w_nanim_fn(void); /* gxbprof: the owner of a call event */
/* Debug tool gxbprof2=N (Debug mode only; implies gxbprof=N): a second level under the stages above. A sub-bucket is a
 * call timed from its begin to its end (svcGetSystemTick, wall time with nothing taken off for inner stages: wrap calls
 * that hold no stage push), filed under the stage on top of the stack at its end. Off: one load and branch per site. */
#define GX_B2_LIST(X)                                                                                                  \
    X(E_ASSIGN, "assign") X(E_TEV, "tev") X(E_TEX, "tex") X(E_CHAN, "chan") X(E_PIX, "pix") X(E_TEVB, "tevb")           \
    X(E_SET, "set_state") X(V_COLOR, "color") X(V_TEX, "tex") X(V_CLIP, "clip") X(V_SYNC, "sync") X(V_NEW, "new")      \
    X(V_CMP, "cmp") X(R_GROUP, "group") X(R_REC, "rec") X(R_TOUCH, "touch") X(R_DECAL, "decal") X(W_LIGHT, "light")     \
    X(W_CONST, "const") X(W_CONSTD, "const_d") X(M_DRAW, "vsh_draw") X(M_DRAWL, "vsh_drawl") X(M_COMMIT, "commit")      \
    X(M_IEMIT, "imm_emit") X(M_DRAWP, "drawp") X(C_FILL, "fill") X(C_COMP, "comp") X(C_CLR, "colour")                   \
    X(S_APPLY, "apply") X(N_FIND, "find") X(N_INST, "install") X(N_BUILD, "build") X(N_CAP, "capture") X(N_PUT, "put")  \
    X(N_CTXID, "ctx_id") X(N_CTXF, "ctx_fields") X(P_FLUSH, "flush_seg") X(P_ROOM, "oh_room")                          \
    X(P_IDXCPY, "idx_copy") X(P_OHDRAW, "oh_draw") X(P_OHCONST, "oh_const") X(P_OHLIGHT, "oh_light")                   \
    X(P_OHSTATE, "oh_state") X(P_OHUNIF, "oh_unif") X(P_OHLAY, "oh_lay") X(P_OHROWS, "oh_rows")                        \
    X(P_OHSTEREO, "oh_stereo") X(P_VIRT, "virt2phys") X(P_SCAN, "finite_scan") X(P_RECPUT, "rec_put")
enum {
#define X(id, nm) B2_##id,
    GX_B2_LIST(X)
#undef X
    B2_N
};
extern int gx_bp2_on;
u32 gx_bp2_begin_slow(void);
void gx_bp2_end_slow(int id, u32 t0);
static inline u32 gx_bp2_begin(void) { return __builtin_expect(gx_bp2_on, 0) ? gx_bp2_begin_slow() : 0u; }
static inline void gx_bp2_end(int id, u32 t0) {
    if (__builtin_expect(gx_bp2_on, 0)) {
        gx_bp2_end_slow(id, t0);
    }
}
#define GX_B2(id, ...)                                                                                                \
    do {                                                                                                               \
        const u32 b2t_ = gx_bp2_begin();                                                                               \
        __VA_ARGS__;                                                                                                   \
        gx_bp2_end(B2_##id, b2t_);                                                                                     \
    } while (0)

void gx_split_direct_slow(const void* site);
/* a words-side draw boundary outside an event (counted, first sites logged) */
static inline void gx_split_direct(const void* site) {
    if (__builtin_expect(gx_split_mode != 0, 0) && !gx_split_dec) {
        gx_split_direct_slow(site);
    }
}
int gx_split_verts(u8 prim, const GxVertex* v, u32 n); /* gx_draw_vertices as an event (1: written) */
/* gx_pipe.c: the array spans the indexed steps of format fmt's plan (from gx) read for n vertices whose slots are at
 * sl (esz bytes per slot, the index in the low 16 bits), as span records at out (at most max words): attr, byte offset of
 * the first element, bytes, then the bytes. Returns the words written, 0: none indexed, ~0u: over max. */
u32 gx_imm_spans(u8 fmt, const void* sl, u32 esz, u32 n, u32* out, u32 max);
u32 gx_imm_spans_any(void); /* the vertex description has an indexed position, normal, colour 0 or coordinate */
/* gxsplit: the words side's CPU path of an immediate primitive the shader path refused (GXI_CPU), from its slots */
void gx_imm_cpu_w(u8 prim, u8 fmt, const PPCWGPipe* sl, u32 n, int old);
void gx_batch_close_open(void); /* an open batch closed (a run being collected stays) */
int gx_draw_imm_old(void); /* gx_draw_imm_fl's GXI_OLD test (the game side's flags) */
void gx_copy_tex_w(void* dest, GXBool clear);
void gx_copy_disp_w(GXBool clear, const void* caller);
u32 gx_imm_plan_slots(void* plan); /* pipe slots per vertex of a plan gx_imm_plan gave */
void gx_nobj_log(u32 frames);          /* the gxthreadstats nobj line */
/* Sprite runs (switch nspr, gx_nspr.c; the run itself in gx_pipe.c, the rule in gx_nspr_run.h): 0 off, 1 consecutive
 * GX_QUADS sprites drawn as one primitive, 2 verify (each run compared with its sprites' separate draws, which draw
 * the picture). Needs gxthread=0. */
extern int gx_nspr_mode;
void gx_nspr_init(void);
void gx_nspr_flush(void);              /* a pending run drawn now */
void gx_nspr_note_alone(int why);      /* a sprite drawn alone (NSPR_X_*) */
void gx_nspr_note_run(int why, u32 q, const void* ra); /* a run drawn (NSPR_E_* ended it) */
void gx_nspr_run_start(void);          /* nspr=2: a run starts (the state it must draw with) */
void gx_nspr_verify(void* plan, const PPCWGPipe* sl, u32 q, u32 w);
void gx_nspr_log(u32 frames);          /* the gxthreadstats nspr line */
u32 gx_vsh_imm_vtx_reasons(const u8* vtx_desc); /* GXV_R_* of a vertex description (part of gx_vsh_imm_reasons) */
u32 gx_vsh_imm_nidx(u8 prim, u32 n);            /* triangle indices of a primitive (0: none), no divide */
/* gximmfl: the n vertices at gx_vsh_imm_dst are a draw (gx_vsh_imm_done without its index list): the chunk base,
 * the first vertex and the layout */
const void* gx_vsh_imm_commit(u32 n, u32* first, u32* layout);
u32 gx_vsh_imm_emit(u8 prim, u32 first, u32 n, u16* ix); /* the triangle indices gx_vsh_imm_done writes; count */
void gx_immdirect_log(u32 frames);
void gx_vsh_count_shader(u32 nverts, u32 nidx);
void gx_vsh_frame(void); /* frame boundary: hysteresis, decal links, counters */
void gx_vsh_log(u32 frames);
void gx_vsh_emu_log(void); /* gx_draw.c: the gxvshlit2/post/pal=2 check's totals */
/* gx_draw.c: draws a cached entry through the shader when its group takes that path; 0: draw it on the CPU. */
int gx_draw_vsh(const GxVshStream* s, u32 entry_reason, const void* list, u32 nbytes, u32 nverts, const GxVertex* v,
                const GxDlcDraw* d, u32 nd);
int gx_pipe_in_list(void);
void gx_pipe_cur_list(const void** list, u32* nbytes); /* the display list being run */

/* ---- gxbatch (gx_dlcache.c; no switch since R1, gxbatch=2 verifies): prebuilt batches of cached lists ----
 * A run of consecutive cache hits under one GX state is built once into a batch: its members, the vertex state
 * they were validated under, the GPU draws they merge into and their indices in linear memory. A list call that
 * continues the open batch is a compare; the batch's draws are recorded when it ends, so every other thing that
 * records into the back end calls gx_batch_flush first. */
extern int gx_batch_pending; /* a batch is open or a run is being collected */
void gx_batch_flush_slow(void);
static inline void gx_batch_flush(void) {
    /* gxsplit: batches are the game side's; the game side flushes before it writes an event, so the words side never
     * does (with gxsplit=1 it would race with the game thread's forming) */
    if (gx_batch_pending && !gx_split_dec) {
        gx_batch_flush_slow();
    }
}
int gx_batch_recent(u32 bat);  /* batch `bat` (index + 1) was drawn this frame or in the last two */
/* Member k of batch `bat`: its list and where its pass-group record index is kept; 0 past the end. */
int gx_batch_member(u32 bat, u32 k, const void** list, u32* nbytes, u32** hint);
/* gx_vsh.c */
extern u32 gx_vsh_dec_epoch;
int gx_vsh_rec_decided(u32* hint, const void* list, u32 nbytes, u32 bat);
void* gx_vsh_batch_route(u32 pnmtx, u32 bat, const void* list0, u32 nbytes0, u32* hint0);
void gx_vsh_batch_count(void* group, u32 n, u32 verts, u32 idx);
/* gx_draw.c: what the last gx_draw_vsh recorded (ok 0: it drew nothing through the shader path) */
typedef struct {
    u8 ok;
    u8 unit_attr[3];
    const void* stream;
    u32 layout, scales, cull;
} GxVshLast;
extern GxVshLast gx_vsh_last;
/* The state part of gx_draw_vsh for a whole batch: PICA state, uniforms, the group's route. 1: the batch may
 * draw (its uniform block is recorded, *group and *cull are set); 0: draw the members one by one. */
int gx_draw_batch_begin(const u8 unit_attr[3], u32 bat, const void* list0, u32 nbytes0, u32* hint0, void** group,
                        u32* cull);
void gx_draw_batch_end(void* group, u32 n, u32 verts, u32 idx);

#endif

/* c2par (gx_c2par.c): the conversion worker. gx_split.c side: the decode thread's ring position, the republish after a job. */
#ifndef GX_C2PAR_DECL
#define GX_C2PAR_DECL
extern int gx_c2par; /* switch c2par: 0 off, 1 worker, 2 verify (Debug) */
void gx_c2par_init(void);
int gx_c2par_conv16(void* plan, const u16* t, u32 n, u8* out, u8 attr_slot[8]); /* 1: queued, out is written later */
void gx_c2par_barrier(void);
u32 gx_c2par_floor(u32 dec);
void gx_c2par_stats(u32 frames, char* out, u32 cap);
u32 gx_split_dec_pos(void);
void gx_split_rd_changed(void);
#endif
