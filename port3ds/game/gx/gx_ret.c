/* Retained GX objects (switch nmap; port3ds/gx_ret.h, docs/PORT_3DS_NATIVE_RENDER.md).
 *
 * State: a function of GX calls runs twice on scratch states (gx_ret_delta.h); the bytes it writes become a delta
 * kept with the side effects the setters made (dirty classes, vertex/transform/description versions). Applying the
 * delta compares and stores words in `gx` and, when a word changed, makes those side effects once: a superset of
 * what the calls make, so every consumer that keys on a version or a dirty bit looks at the state again (they key on
 * content from there: gxone's intern tables, the batch's vertex-state compare).
 *
 * Mesh: the packed lists' batch (gx_dlcache.c) is learned from a GX-path draw and then opened, filled and closed in
 * one call, which draws its gxchunk chunk (COPY mode) as the list calls would.
 *
 * Classes (stage 1b): the PICA state build_one makes for an item depends on its own state (the deltas, konst colour
 * 0) and the state around it (gx_ret_cls.h: the context). Per (context id, konst colour 0) the item keeps the record
 * of that build (gx_draw.c's class records) and puts it in force from then on: no interning by content, no look at
 * the GX state while the context id stands.
 *
 * Game thread only; gxthread=0 (gxone implies it), so `gx` is the only GX state. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gx_internal.h"
#include "gx_ret_cls.h"
#include "gx_ret_delta.h"
#include "plat/gpu.h"
#include "plat/plat.h"
#include "port3ds/gx_ret.h"
#include "port3ds/gxmemo.h"
#include "port3ds/plist.h"

int gx_ret_mode = -1;
int gx_ret_cov; /* switch nmapcov=1: meshes of 65..1024 lists are native parts too; 2: also TEV-callback parts (callback run each frame) and parts rebuilt when a script changes the object's flags */
int gx_nmapfast;

#define GXS_BYTES ((u32)sizeof(GxState))
_Static_assert(sizeof(GxState) % 4 == 0, "GxState in words");
_Static_assert(sizeof(GxState) / 4 < 65536, "delta word index in 16 bits");

enum { FX_VTX = GX_RET_FX_VTX, FX_XF = GX_RET_FX_XF, FX_VDESC = GX_RET_FX_VDESC };
struct GxRetState {
    u32 nw;    /* delta words */
    u32 ctx;   /* 1: it writes a word of the class context (gx_ret_ctx) */
    u32 dirty; /* gx_dirty bits the calls set */
    u32 fx;    /* FX_*: versions the calls bumped */
    u32 d[];
};

/* Arena: blocks of 64 KB from the heap, never freed one by one; the budget (nmapkb, default 1024) covers all arenas. */
#define ARENA_BLOCK (64u * 1024u)
typedef struct ArenaBlock {
    struct ArenaBlock* next;
    u32 used, cap;
    u32 pad;
    u8 mem[];
} ArenaBlock;
struct GxRetArena {
    ArenaBlock* head;
    u32 bytes;
};
static u32 s_budget, s_in_use;

static u8* s_save;   /* GxState: the state around a bake / the verify's state before the item */
static u8* s_post_a; /* GxState: run A's result / the verify's native result */
static u8* s_skip;   /* GXS_BYTES: version bytes */
static u8* s_skip_l; /* GXS_BYTES: version bytes and the light objects */
static u32* s_dtmp;  /* delta build buffer */
#define DTMP_WORDS (GXS_BYTES / 4 * 2 + 64)
static int s_bake_fail; /* a bake function hit something it may not do (gx_ret_state_list) */

static struct {
    u32 native, why[GX_RET_R_N];
    u32 bakes, bake_dep, bake_room, bake_draw, bake_empty;
    u32 mesh_hit, mesh_learn, mesh_miss;
    u32 applied, unchanged;
    u32 vchecks, vdiff, vtok, vtokdiff, vtokre;
    u32 frames;
} s_st;
static u32 s_vlogged, s_deplogged;

/* ---- class context (stage 1b) ---- */
_Static_assert(sizeof(GxrcSlots) <= sizeof(GxRetCls), "GxRetCls holds the slots");
static GxrcCtxTab* s_ctx;
static u8* s_ctxsel;   /* GXS_BYTES: the context's bytes */
static int s_cls_ok;   /* records usable (gx_cls_on) */
static int s_ctx_ok;   /* s_ctx_id names the context in force while no build ran since s_ctx_bs and no class is dirty */
static u32 s_ctx_id, s_ctx_bs, s_after_bs;
static struct {
    u32 kept, interned, resets, hit, miss, after_kept, after_touch;
    u32 vchecks, vblocks, vdiff;
} s_cs;
static u32 s_cvlogged;

/* the context's fields: copied into key (k != NULL) or marked in sel */
static void ctx_fields(u8* k, u8* sel) {
    u32 p = 0;
#define CF(f, n)                                                                                                       \
    do {                                                                                                               \
        if (k != NULL) { /* the words side's state (gxsplit: the events' copy) */                                    \
            memcpy(k + p, (const u8*)&GXW + ((const u8*)&(f) - (const u8*)&gx), (n));                                 \
        } else {                                                                                                       \
            memset(sel + ((const u8*)&(f) - (const u8*)&gx), 1, (n));                                                  \
        }                                                                                                              \
        p += (n);                                                                                                      \
    } while (0)
    CF(gx.alpha_comp0, 5); /* alpha_comp0 alpha_ref0 alpha_op alpha_comp1 alpha_ref1 */
    CF(gx.blend_type, 4);  /* blend_type blend_src blend_dst blend_logic */
    CF(gx.z_enable, 3);    /* z_enable z_func z_update */
    CF(gx.color_update, 2);
    CF(gx.pixel_fmt, 3);  /* pixel_fmt z_fmt fog_type */
    CF(gx.fog_start, 16); /* fog_start fog_end fog_near fog_far */
    CF(gx.fog_color, 4);
    CF(gx.ztex_op, 2);
    CF(gx.ztex_bias, 4);
    CF(gx.scissor, 16);
    CF(gx.scissor_off, 8);
    CF(gx.efb_w, 2);
    CF(gx.efb_h, 2);
    CF(gx.vp, 24);
    CF(gx.tev_reg, 32);
    CF(gx.tev_kcolor[1], 12); /* konst colour 0 is the item's own (its slot key) */
    CF(gx.swap_table, 16);
    CF(gx.chan[1].enable, 5); /* enable amb_src mat_src diff_fn attn_fn: the channel the items do not set */
    CF(gx.chan[1].light_mask, 4);
    CF(gx.chan[3].enable, 5);
    CF(gx.chan[3].light_mask, 4);
#undef CF
    (void)p;
}
_Static_assert(173 <= GXRC_CTX_W * 4, "context key");

int gx_ret_init(void) {
    int m = plat_switch_int("nmap", plat_path_sp());
    if (m < 0 || m > 2) {
        m = 0;
    }
    if (m != 0) {
        const char* why = NULL;
        if (gx_opt_one != 1) {
            why = "needs gxone=1";
        } else if (plat_gpu_chunk_active() == 0) {
            why = "needs gxchunk";
        } else if (gx_opt_statededup) {
            why = "not with gxstatededup";
        } else if (!gx_dlcache_batches_on()) {
            why = "needs gxcache and gxbatch";
        }
        if (why == NULL && s_save == NULL) {
            s_ctx = calloc(1, sizeof(GxrcCtxTab));
            s_ctxsel = calloc(GXS_BYTES, 1);
            s_save = malloc(GXS_BYTES);
            s_post_a = malloc(GXS_BYTES);
            s_skip = calloc(GXS_BYTES, 1);
            s_skip_l = calloc(GXS_BYTES, 1);
            s_dtmp = malloc(DTMP_WORDS * 4);
            if (s_save == NULL || s_post_a == NULL || s_skip == NULL || s_skip_l == NULL || s_dtmp == NULL ||
                s_ctx == NULL || s_ctxsel == NULL) {
                why = "no memory";
            } else {
                ctx_fields(NULL, s_ctxsel);
                memset(s_skip + offsetof(GxState, version), 1, sizeof(gx.version));
                memcpy(s_skip_l, s_skip, GXS_BYTES);
                memset(s_skip_l + offsetof(GxState, light), 1, sizeof(gx.light));
            }
        }
        if (why != NULL) {
            PLOG_W("nmap=%d: off (%s)", m, why);
            m = 0;
        } else {
            s_budget = (u32)plat_switch_int("nmapkb", 1024) * 1024u;
            gx_ret_cov = 2; /* the coverage level of the winner: big parts and TEV-callback parts are native */
            gx_nmapfast = plat_switch_int("nmapfast", plat_path_sp());
            if (gx_nmapfast < 0 || gx_nmapfast > 2) {
                gx_nmapfast = 0;
            }
            plat_gpu_set_fast(gx_nmapfast != 0);
            gx_mapapply = plat_switch_int("mapapply", 0);
            if (gx_mapapply < 0 || gx_mapapply > 2) {
                gx_mapapply = 0;
            }
            if (gx_mapapply != 0) {
                PLOG_I("mapapply=%d (temporary switch)", gx_mapapply);
            }
            s_cls_ok = gx_cls_on();
            PLOG_I("nmap=%d: retained map parts%s, arena budget %lu KB, class records %s%s", m, m == 2 ? " (verify)" : "",
                   (unsigned long)(s_budget >> 10), s_cls_ok ? "on" : "off (needs gxdirty=1 and gxfogcache)", gx_ret_cov == 2 ? ", nmapcov=2" : gx_ret_cov ? ", nmapcov" : "");
        }
    }
    gx_ret_mode = m;
    return m;
}

/* Live change of nmapfast (port3ds/game/test_live.c, game thread, frame boundary, 0 or 1, nmap=1 running). The kept uniform
 * block is a full copy of the published one in both modes and plat_gpu_vsh_const_d falls back to the full upload when the
 * id chain does not match, so a change between frames cannot leave a stale block. Returns 0 if nmap is not running. */
int gx_ret_live_nmapfast(int v) {
    if (gx_ret_mode != 1) {
        return 0;
    }
    gx_nmapfast = v != 0;
    plat_gpu_set_fast(gx_nmapfast != 0);
    PLOG_I("nmapfast=%d (live)", gx_nmapfast);
    return 1;
}

/* ---- Arena ---- */

GxRetArena* gx_ret_arena_new(void) { return calloc(1, sizeof(GxRetArena)); }

void gx_ret_arena_free(GxRetArena* a) {
    if (a == NULL) {
        return;
    }
    gx_split_fence(GXF_RELEASE); /* gxsplit=1: pending events may still read class records in the arena */
    for (ArenaBlock* b = a->head; b != NULL;) {
        ArenaBlock* n = b->next;
        s_in_use -= b->cap;
        free(b);
        b = n;
    }
    free(a);
}

void* gx_ret_alloc(GxRetArena* a, u32 bytes) {
    bytes = (bytes + 3u) & ~3u;
    ArenaBlock* b = a->head;
    if (b == NULL || b->used + bytes > b->cap) {
        u32 cap = bytes > ARENA_BLOCK ? bytes : ARENA_BLOCK;
        if (s_in_use + cap > s_budget) {
            return NULL;
        }
        b = malloc(sizeof(ArenaBlock) + cap);
        if (b == NULL) {
            return NULL;
        }
        b->next = a->head;
        b->used = 0;
        b->cap = cap;
        a->head = b;
        s_in_use += cap;
    }
    void* p = b->mem + b->used;
    b->used += bytes;
    a->bytes += bytes;
    memset(p, 0, bytes);
    return p;
}

/* ---- State ---- */

void gx_ret_state_list(const void* list, u32 nbytes) {
    if (!gx_pipe_state_list(list, nbytes)) {
        s_bake_fail = 1;
    }
}

/* fn on the state filled with pat; the side effects into *dirty, *fx */
static void bake_run(u8 pat, void (*fn)(void*), void* arg, u32* dirty, u32* fx) {
    u32 vv = gx_vtx_version, xv = gx_xf_version;
    u64 dv = gx_vdesc_ver;
    memset(&gx, pat, GXS_BYTES);
    gx_dirty = 0;
    fn(arg);
    *dirty |= gx_dirty;
    *fx |= (gx_vtx_version != vv ? FX_VTX : 0) | (gx_xf_version != xv ? FX_XF : 0) | (gx_vdesc_ver != dv ? FX_VDESC : 0);
}

__attribute__((noinline, cold)) GxRetState* gx_ret_bake_state(GxRetArena* a, void (*fn)(void*), void* arg,
                                                               u32 exclude) {
    gx_nspr_flush(); /* a pending sprite run (switch nspr) is not an open primitive: drawn before the bake */
    if (gx_ret_on() == 0 || gx_dl_recording() || gx_prim_is_open()) {
        return NULL;
    }
    gx_batch_flush(); /* the open batch draws now, before anything else records: its place is kept */
    s_st.bakes++;
    memcpy(s_save, &gx, GXS_BYTES);
    u32 dirty0 = gx_dirty, dirty = 0, fx = 0;
    s_bake_fail = 0;
    bake_run(GXRD_PAT_A, fn, arg, &dirty, &fx);
    memcpy(s_post_a, &gx, GXS_BYTES);
    bake_run(GXRD_PAT_B, fn, arg, &dirty, &fx);
    int why = 0;
    u32 dep = 0;
    u32 nw = s_bake_fail ? 0
                         : gxrd_build(s_post_a, (const u8*)&gx, GXS_BYTES,
                                      (exclude & GX_RET_EX_LIGHTS) ? s_skip_l : s_skip, s_dtmp, DTMP_WORDS, &why, &dep);
    u32 ver = gx.version;
    memcpy(&gx, s_save, GXS_BYTES);
    gx.version = ver + 1; /* forward only: a version a consumer saw is never seen again */
    gx_dirty = dirty0;
    if (s_bake_fail) {
        s_st.bake_draw++;
        return NULL;
    }
    if (nw == 0) {
        if (why == 1) {
            s_st.bake_dep++;
            if (s_deplogged++ < 8) {
                PLOG_W("nmap: bake refused, byte %lu of the GX state depends on state the calls do not write",
                       (unsigned long)dep);
            }
        } else if (why == 2) {
            s_st.bake_room++;
        } else {
            s_st.bake_empty++;
        }
        if (why != 0) {
            return NULL;
        }
    }
    GxRetState* s = gx_ret_alloc(a, sizeof(GxRetState) + nw * 4);
    if (s == NULL) {
        s_st.bake_room++;
        return NULL;
    }
    s->nw = nw;
    s->ctx = gxrd_touches(s_dtmp, nw, s_ctxsel);
    s->dirty = dirty;
    s->fx = fx;
    memcpy(s->d, s_dtmp, nw * 4);
    return s;
}

int gx_ret_why_not(void) {
    if (gx_dl_recording()) {
        return GX_RET_R_DLREC;
    }
    if (gx_bbox_active) {
        return GX_RET_R_BBOX;
    }
    return GX_RET_R_NONE;
}

static void ret_mark(uint32_t w) { gx_mark_word(w); } /* gxsplit: the words the delta changed */

const uint32_t* gx_ret_state_delta(const GxRetState* s, uint32_t* nw, uint32_t* dirty, uint32_t* fx) {
    *nw = s->nw;
    *dirty = s->dirty;
    *fx = s->fx;
    return s->d;
}

/* ---- Switch mapapply (Debug mode, TEMPORARY; docs/PORT_3DS_ICACHE_CORE0.md section 16) ----
 * 0: the old apply (gxrd_apply_m: one indirect call and one mark RMW per changed word). 1: the same compare and store, the marks of
 * a group of 32 words gathered in a register and written once (gx_wm word, summary bit), and the next part's delta lines
 * requested with PLD (gx_ret_prefetch). 2: verify: the new apply and the old one on the same state; the state, the marks, the
 * dirty bits and the versions are compared (mismatches logged); the old result stays. */
int gx_mapapply; /* 0 off, 1 on, 2 verify (set in gx_ret_init) */
#define s_mapapply gx_mapapply
static u32 s_ma_checks, s_ma_diff, s_ma_words, s_ma_chg, s_ma_calls;
static u8* s_ma_a;
static u8* s_ma_b;

static inline u32 apply_gather(const GxRetState* s) {
    u32* st = (u32*)&gx;
    const u32* d = s->d;
    const u32* e = d + s->nw;
    u32 ch = 0, cur = ~0u, acc = 0;
    while (d < e) {
        u32 h = *d++;
        u32 w = h >> 16;
        for (u32 c = h & 0xFFFFu; c != 0; c--, w++, d += 2) {
            u32 o = st[w], n = (o & ~d[0]) | d[1];
            if (n != o) {
                st[w] = n;
                ch++;
                if ((w >> 5) != cur) {
                    if (acc != 0) {
                        gx_wm[cur] |= acc;
                        gx_wsum_set(cur);
                    }
                    cur = w >> 5;
                    acc = 0;
                }
                acc |= 1u << (w & 31u);
            }
        }
    }
    if (acc != 0) {
        gx_wm[cur] |= acc;
        gx_wsum_set(cur);
    }
    return ch;
}

static inline u32 apply_old(const GxRetState* s) { return gxrd_apply_m((u32*)&gx, s->d, s->nw, ret_mark); }

static void apply_after(const GxRetState* s) {
    gx.version++;
    gx_dirty |= s->dirty;
    if (s->fx & FX_VTX) {
        gx_vtx_version++;
    }
    if (s->fx & FX_XF) {
        gx_xf_version++;
    }
    if (s->fx & FX_VDESC) {
        gx_vdesc_ver++;
    }
    s_st.applied++;
}

typedef struct {
    u32 wm[GX_WM_WORDS], wsum[2], dirty, vtx, xf;
    u64 vdesc;
} MaSave;

static void ma_save(MaSave* m) {
    memset(m, 0, sizeof(*m));
    memcpy(m->wm, gx_wm, sizeof(m->wm));
    memcpy(m->wsum, gx_wsum, sizeof(m->wsum));
    m->dirty = gx_dirty;
    m->vtx = gx_vtx_version;
    m->xf = gx_xf_version;
    m->vdesc = gx_vdesc_ver;
}

static void ma_restore(const MaSave* m) {
    memcpy(gx_wm, m->wm, sizeof(m->wm));
    memcpy(gx_wsum, m->wsum, sizeof(m->wsum));
    gx_dirty = m->dirty;
    gx_vtx_version = m->vtx;
    gx_xf_version = m->xf;
    gx_vdesc_ver = m->vdesc;
}

/* the new way's result, then the state put back and the old way's result; compared; the old one stays */
static u32 ma_verify(const GxRetState* s) {
    MaSave before, after_new, after_old;
    if (s_ma_a == NULL) {
        s_ma_a = malloc(GXS_BYTES * 2u);
        if (s_ma_a == NULL) {
            return apply_old(s);
        }
        s_ma_b = s_ma_a + GXS_BYTES;
    }
    memcpy(s_ma_a, &gx, GXS_BYTES);
    ma_save(&before);
    u32 chn = apply_gather(s) != 0;
    if (chn) {
        apply_after(s);
        s_st.applied--;
    }
    ma_save(&after_new);
    memcpy(s_ma_b, &gx, GXS_BYTES);
    memcpy(&gx, s_ma_a, GXS_BYTES);
    ma_restore(&before);
    u32 cho = apply_old(s) != 0;
    if (cho) {
        apply_after(s);
        s_st.applied--;
    }
    ma_save(&after_old);
    s_ma_checks++;
    const int dst = memcmp(&gx, s_ma_b, GXS_BYTES) != 0;
    const int dmk = memcmp(after_new.wm, after_old.wm, sizeof(after_new.wm)) != 0 || memcmp(after_new.wsum, after_old.wsum, 8) != 0;
    const int dvr = after_new.dirty != after_old.dirty || after_new.vtx != after_old.vtx || after_new.xf != after_old.xf ||
                    after_new.vdesc != after_old.vdesc;
    if (chn != cho || dst || dmk || dvr) {
        if (s_ma_diff++ < 8) {
            PLOG_E("mapapply verify: differ (words %lu, changed new %lu old %lu, state %d, marks %d, dirty/versions %d)",
                   (unsigned long)s->nw, (unsigned long)chn, (unsigned long)cho, dst, dmk, dvr);
        }
    }
    return cho;
}

/* The records the part after the next one reads (part2: its NmPart), and the next part's delta, mesh arrays and batch lines;
 * the current part's batch tables (its Batch lines came in with the last call). PLD does not fault and does not wait. */
void gx_ret_prefetch(const void* part2, const GxRetState* s, const GxRetMesh* mn, const GxRetMesh* mc) {
    if (s_mapapply <= 0) {
        return;
    }
    if (part2 != NULL) {
        __builtin_prefetch(part2);
        __builtin_prefetch((const char*)part2 + 32);
        __builtin_prefetch((const char*)part2 + 64);
    }
    if (s != NULL) {
        const char* p = (const char*)s;
        u32 n = (u32)sizeof(GxRetState) + s->nw * 4u;
        n = n > 192u ? 192u : n; /* the first six lines; the loop's own loads follow */
        for (u32 o = 0; o < n; o += 32u) {
            __builtin_prefetch(p + o);
        }
    }
    if (mn != NULL) {
        __builtin_prefetch(mn->lists);
        __builtin_prefetch(mn->sizes);
        gx_dlcache_prefetch(mn->tok, 0);
    }
    if (mc != NULL) {
        gx_dlcache_prefetch(mc->tok, 1);
    }
}

void gx_ret_mapapply_log(void) {
    if (s_mapapply > 0) {
        PLOG_I("mapapply=%d: %lu applies, %lu delta words, %lu changed; verify checks %lu differ %lu", s_mapapply,
               (unsigned long)s_ma_calls, (unsigned long)s_ma_words, (unsigned long)s_ma_chg, (unsigned long)s_ma_checks,
               (unsigned long)s_ma_diff);
        s_ma_calls = s_ma_words = s_ma_chg = 0;
    }
}

void gx_ret_apply(const GxRetState* s) {
    if (gx_prim_is_open()) {
        gx_end_open_primitive(__builtin_return_address(0)); /* as the first setter would */
    }
    u32 ch;
    if (s_mapapply == 0) {
        ch = apply_old(s);
    } else if (s_mapapply == 2) {
        ch = ma_verify(s);
    } else {
        ch = apply_gather(s);
        s_ma_words += s->nw;
        s_ma_chg += ch;
    }
    s_ma_calls++;
    if (ch) {
        apply_after(s);
    } else {
        s_st.unchanged++;
    }
}

void gx_ret_apply_q(const GxRetState* s) {
    if (gx_prim_is_open()) {
        gx_end_open_primitive(__builtin_return_address(0));
    }
    if (gxrd_apply((u32*)&gx, s->d, s->nw)) {
        gx.version++;
        if (s->fx & FX_VTX) {
            gx_vtx_version++;
        }
        if (s->fx & FX_XF) {
            gx_xf_version++;
        }
        if (s->fx & FX_VDESC) {
            gx_vdesc_ver++;
        }
        s_st.applied++;
    } else {
        s_st.unchanged++;
    }
}

void gx_ret_vstats(u32* checks, u32* diff) {
    *checks = s_st.vchecks;
    *diff = s_st.vdiff;
}

int gx_ret_state_ctx(const GxRetState* s) { return s->ctx != 0; }

/* ---- Mesh ---- */

int gx_ret_bake_mesh(GxRetArena* a, GxRetMesh* m, const void* const* lists, const u32* sizes, u32 n) {
    m->lists = gx_ret_alloc(a, n * (u32)sizeof(void*));
    m->sizes = gx_ret_alloc(a, n * 4u);
    if (m->lists == NULL || m->sizes == NULL) {
        m->n = 0;
        return 0;
    }
    memcpy(m->lists, lists, n * sizeof(void*));
    memcpy(m->sizes, sizes, n * 4u);
    m->n = n;
    m->tok = 0;
    return 1;
}

static void mesh_gx(GxRetMesh* m) {
    for (u32 j = 0; j < m->n; j++) {
        GXCallDisplayList((void*)m->lists[j], m->sizes[j]);
    }
}

void gx_ret_draw_mesh(GxRetMesh* m) {
    if (m->tok != 0) {
        gx_pipe_reset(); /* GXCallDisplayList's raw-command flush */
        if (gx_prim_is_open()) {
            gx_end_open_primitive(__builtin_return_address(0));
        }
        if (gx_dlcache_run_lists(m->tok, (const void* const*)m->lists, m->sizes, m->n)) {
            s_st.mesh_hit++;
            return;
        }
        s_st.mesh_miss++;
    }
    mesh_gx(m);
    m->tok = gx_dlcache_open_tok((const void* const*)m->lists, m->sizes, m->n);
    s_st.mesh_learn += m->tok != 0;
}

/* ---- Classes (stage 1b) ---- */

/* gxsplit (S5): the item's context, classes and after step run on the words side, as marks on the ring's entries
 * (gx_split_nmap_*: no event of their own); the class check (nmap=2) as an event. The context id stays on the words
 * side (s_wctx): the game side gets 0 and the classes take the words side's id. */
static u32 s_wctx;
static u32 ret_ctx(void);
static void ret_classes(GxRetCls* cls, u32 ctx);
static void ret_after(int touched);

void gx_ret_w_ctx(void) { s_wctx = ret_ctx(); }
void gx_ret_w_cls(void* cls) { ret_classes((GxRetCls*)cls, s_wctx); }
void gx_ret_w_after(int touched) { ret_after(touched); }

static int ret_touched(const GxRetState* a, const GxRetState* b) { return (a != NULL && a->ctx) || (b != NULL && b->ctx); }

static u32 w_vcls(const u32* a) {
    gx_ret_vclasses(a[0]);
    return 0;
}

u32 gx_ret_ctx(void) {
    if (gx_split_mode != 0 && !gx_split_dec) {
        gx_split_nmap_ctx();
        return 0;
    }
    return ret_ctx();
}

void gx_ret_classes(GxRetCls* cls, u32 ctx) {
    if (gx_split_mode != 0 && !gx_split_dec) {
        gx_batch_close_open(); /* the install would close it first (a run being collected ends on the words side) */
        gx_split_nmap_cls(cls);
        return;
    }
    ret_classes(cls, ctx);
}

void gx_ret_ctx_after(const GxRetState* a, const GxRetState* b) {
    if (gx_split_mode != 0 && !gx_split_dec) {
        gx_split_nmap_after(ret_touched(a, b)); /* reads the words side's dirty word and build serial only */
        return;
    }
    ret_after(ret_touched(a, b));
}

static u32 ret_ctx(void) {
    if (__builtin_expect(gx_split_dbg & 1, 0)) {
        return 0; /* ablate=gxwords: no class interning */
    }
    if (__builtin_expect(s_ctx_ok && (GXWD & GXD_STATE) == 0 && s_ctx_bs == gx_build_serial, 1)) {
        s_cs.kept++;
        return s_ctx_id;
    }
    u32 key[GXRC_CTX_W];
    memset(key, 0, sizeof(key));
    GX_B2(N_CTXF, ctx_fields((u8*)key, NULL));
    u32 id;
    GX_B2(N_CTXID, id = gxrc_ctx_id(s_ctx, key));
    s_cs.interned++;
    s_ctx_id = id;
    s_ctx_ok = 1;
    s_ctx_bs = gx_build_serial;
    return id;
}

static void ret_classes(GxRetCls* cls, u32 ctx) {
    if (__builtin_expect(gx_split_dbg != 0, 0)) {
        if (gx_split_dbg & 2) {
            gx_sc.cls_calls++;
        }
        if (gx_split_dbg & 1) { /* the dirty bits are read and cleared, no class goes to the back end */
            GXWD &= ~GXD_STATE;
            s_after_bs = gx_build_serial;
            return;
        }
    }
    GxrcSlots* sl = (GxrcSlots*)cls;
    u32 kc;
    memcpy(&kc, &GXW.tev_kcolor[0], 4);
    if (s_cls_ok) {
        GxClsRec* r;
        GX_B2(N_FIND, r = gxrc_find(sl, ctx, kc, gx_cls_epoch));
        u32 d_ = GXWD & GXD_STATE;
        int inst_ = 0;
        if (r != NULL) {
            GX_B2(N_INST, inst_ = gx_cls_install(r));
        }
        if (inst_) {
            if (__builtin_expect(gx_split_dbg & 2, 0)) {
                gx_split_note_dirty(d_); /* a record put in force: the dirty classes the build would have read */
            }
            s_cs.hit++;
            s_after_bs = gx_build_serial;
            return;
        }
    }
    GX_B2(N_BUILD, gx_cls_build()); /* build_one from the GX state, as the batch's open would */
    if (s_cls_ok) {
        GxClsRec* r;
        GX_B2(N_CAP, r = gx_cls_capture());
        if (r != NULL) {
            GX_B2(N_PUT, gxrc_put(sl, ctx, kc, gx_cls_epoch, r));
        }
        s_cs.miss++;
    }
    s_after_bs = gx_build_serial;
}

static void ret_after(int touched) {
    if (touched) {
        s_ctx_ok = 0; /* the item wrote a context word: looked up again at the next item */
        s_cs.after_touch++;
    } else if (gx_build_serial == s_after_bs && (GXWD & GXD_STATE) == 0) {
        s_ctx_bs = gx_build_serial; /* the item's own build changed no GX state: the context id stands */
        s_cs.after_kept++;
    }
}

void gx_ret_vclasses(u32 tag) {
    if (gx_split_mode != 0 && !gx_split_dec) {
        gx_batch_flush(); /* gx_cls_verify's own flush, before its event */
        u32* sa = gx_split_call_open(w_vcls, 1, 0);
        if (sa != NULL) {
            sa[0] = tag;
            gx_split_call_close(1);
            return;
        }
    }
    u32 ncmp, where;
    u32 bad = gx_cls_verify(&ncmp, &where);
    s_cs.vchecks++;
    s_cs.vblocks += ncmp;
    if (bad != 0) {
        s_cs.vdiff++;
        if (s_cvlogged++ < 16) {
            PLOG_E("nmap verify: item %08lx: classes differ 0x%02lx (1 tev, 2 tex, 4 pix block, 8 kept state, 16 units "
                   "and flags); first block word %lu of class %lu",
                   (unsigned long)tag, (unsigned long)bad, (unsigned long)(where & 0xFFFFu), (unsigned long)(where >> 16));
        }
    }
}

void gx_ret_count(int reason) {
    if (reason == GX_RET_R_NONE) {
        s_st.native++;
    } else if ((u32)reason < GX_RET_R_N) {
        s_st.why[reason]++;
    }
}

/* ---- nmap=2 ---- */

void gx_ret_vbegin(void) { memcpy(s_save, &gx, GXS_BYTES); }

void gx_ret_vmid(void) {
    memcpy(s_post_a, &gx, GXS_BYTES);
    u32 ver = gx.version;
    memcpy(&gx, s_save, GXS_BYTES);
    gx.version = ver + 1; /* the GX path's calls go on from the state before the item, with a newer version */
}

void gx_ret_vend(u32 tag) {
    s_st.vchecks++;
    const u8* n = s_post_a;
    const u8* g = (const u8*)&gx;
    u32 vb = offsetof(GxState, version);
    for (u32 i = 0; i < GXS_BYTES; i++) {
        if (n[i] != g[i] && (i < vb || i >= vb + sizeof(gx.version))) {
            s_st.vdiff++;
            if (s_vlogged++ < 16) {
                PLOG_E("nmap verify: item %08lx: GX state byte %lu native %02x GX %02x", (unsigned long)tag,
                       (unsigned long)i, n[i], g[i]);
            }
            return;
        }
    }
}

void gx_ret_vmesh(GxRetMesh* m) {
    mesh_gx(m);
    u32 t = gx_dlcache_open_tok((const void* const*)m->lists, m->sizes, m->n);
    if (m->tok != 0) {
        s_st.vtok++;
        if (t != m->tok) {
            /* A batch the cache killed or re-formed (evicted, a member's entry gone) gets a new slot: the native path
             * finds the old token dead (gx_dlcache_run_lists refuses it) and learns again, which is correct. Only a
             * token the native path would still use, while the GX path opened another batch (or none), is a
             * difference. */
            if (gx_dlcache_tok_valid(m->tok, (const void* const*)m->lists, m->sizes, m->n)) {
                s_st.vtokdiff++;
            } else {
                s_st.vtokre++;
            }
        }
    }
    m->tok = t;
}

/* ---- Slots (switch nanimmat, Debug mode, TEMPORARY; port3ds/gx_ret.h, docs/PORT_3DS_ICACHE_CORE0.md "nanimmat") ----
 * A fixed pool (malloc once, bump allocation, emptied whole when full: the epoch makes every slot's entry stale). An
 * entry is the key, then the delta (GxRetState); a slot points at its newest entry, an older one stays unused until
 * the pool is emptied. */
typedef struct {
    GxRetState* st;
    u32 nk;
    u32 key[];
} SlotEnt;

static u8* s_sp;
static u32 s_sp_cap, s_sp_used, s_sp_epoch = 1;
static u8* s_sv_a; /* verify: the state before the item */
static u8* s_sv_b; /* verify: the delta's result */
static const char* s_sl_name;
static const char* const* s_sl_rn;
static u32 s_sl_nr;
static struct {
    u32 hit, bake, refused, churned, failed, skip_off, skip_rec, resets, vchecks, vmis, rsn[8];
} s_sl;
static u32 s_sl_vlogged, s_sl_deplogged;

int gx_ret_slot_init(const char* name, const char* const* reasons, u32 nreasons, u32 pool_kb) {
    if (s_sp != NULL) {
        return 1;
    }
    if (gx_ret_on() == 0 || s_save == NULL || s_post_a == NULL || s_dtmp == NULL) {
        PLOG_W("%s: off (needs nmap)", name);
        return 0;
    }
    s_sp_cap = (pool_kb < 16u ? 16u : pool_kb) * 1024u;
    s_sp = malloc(s_sp_cap);
    s_sv_a = malloc(GXS_BYTES * 2u);
    if (s_sp == NULL || s_sv_a == NULL) {
        free(s_sp);
        free(s_sv_a);
        s_sp = s_sv_a = NULL;
        PLOG_W("%s: off (no memory for the %lu KB pool)", name, (unsigned long)(s_sp_cap >> 10));
        return 0;
    }
    s_sv_b = s_sv_a + GXS_BYTES;
    s_sl_name = name;
    s_sl_rn = reasons;
    s_sl_nr = nreasons < 8u ? nreasons : 8u;
    return 1;
}

void gx_ret_slot_note(u32 reason) { s_sl.rsn[reason & 7u]++; }

static void* sp_alloc(u32 bytes) {
    bytes = (bytes + 3u) & ~3u;
    if (s_sp_used + bytes > s_sp_cap) {
        return NULL;
    }
    void* p = s_sp + s_sp_used;
    s_sp_used += bytes;
    return p;
}

/* gx_ret_bake_state's two scratch runs without an arena and without nmap's counts; the delta in s_dtmp. Returns its
 * words, or ~0u when refused (the state, the dirty bits and the version restored as there). */
static u32 slot_bake(void (*fn)(void*), void* arg, u32* dirty, u32* fx) {
    gx_nspr_flush();
    if (gx_prim_is_open()) {
        gx_end_open_primitive(__builtin_return_address(0)); /* as the first setter would */
    }
    gx_batch_flush();
    memcpy(s_save, &gx, GXS_BYTES);
    const u32 dirty0 = gx_dirty;
    *dirty = 0;
    *fx = 0;
    s_bake_fail = 0;
    const int mm = gx_memo_swap(0); /* npcmemo must not look at (or keep) the scratch states */
    bake_run(GXRD_PAT_A, fn, arg, dirty, fx);
    memcpy(s_post_a, &gx, GXS_BYTES);
    bake_run(GXRD_PAT_B, fn, arg, dirty, fx);
    gx_memo_swap(mm);
    int why = 0;
    u32 dep = 0;
    const u32 nw = s_bake_fail ? 0 : gxrd_build(s_post_a, (const u8*)&gx, GXS_BYTES, s_skip, s_dtmp, DTMP_WORDS, &why, &dep);
    const u32 ver = gx.version;
    memcpy(&gx, s_save, GXS_BYTES);
    gx.version = ver + 1; /* forward only */
    gx_dirty = dirty0;
    if (s_bake_fail || why != 0) {
        if (why == 1 && s_sl_deplogged++ < 8) {
            PLOG_W("%s: bake refused, byte %lu of the GX state depends on state the calls do not write", s_sl_name,
                   (unsigned long)dep);
        }
        return ~0u;
    }
    return nw;
}

/* verify: the delta's result against the setters' result from the same state; the setters' result stays */
static __attribute__((noinline, cold)) void slot_verify(const GxRetState* st, void (*fn)(void*), void* arg, u32 tag) {
    if (gx_prim_is_open()) {
        gx_end_open_primitive(__builtin_return_address(0));
    }
    MaSave before, dl, gs;
    memcpy(s_sv_a, &gx, GXS_BYTES);
    ma_save(&before);
    const u32 v0 = gx.version;
    gx_ret_apply(st);
    ma_save(&dl);
    memcpy(s_sv_b, &gx, GXS_BYTES);
    const u32 vd = gx.version;
    memcpy(&gx, s_sv_a, GXS_BYTES);
    ma_restore(&before);
    fn(arg);
    ma_save(&gs);
    const u32 vg = gx.version;
    s_sl.vchecks++;
    const u32 vb = (u32)offsetof(GxState, version), ve = vb + (u32)sizeof(gx.version);
    const u8* g = (const u8*)&gx;
    u32 bad = ~0u;
    for (u32 i = 0; i < GXS_BYTES; i++) {
        if (g[i] != s_sv_b[i] && (i < vb || i >= ve)) {
            bad = i;
            break;
        }
    }
    const u32 dmiss = gs.dirty & ~dl.dirty; /* the delta's dirty bits are a superset (the bake's union) */
    const u32 ver = ((vg != v0 && vd == v0) ? 1u : 0u) | ((gs.vtx != before.vtx && dl.vtx == before.vtx) ? 2u : 0u) |
                    ((gs.xf != before.xf && dl.xf == before.xf) ? 4u : 0u) |
                    ((gs.vdesc != before.vdesc && dl.vdesc == before.vdesc) ? 8u : 0u);
    u32 unmarked = ~0u;
    {
        const u32* a = (const u32*)(const void*)s_sv_a;
        const u32* b = (const u32*)(const void*)&gx;
        for (u32 w = 0; w < GXS_BYTES / 4u; w++) {
            if (a[w] != b[w] && (w * 4u + 3u < vb || w * 4u >= ve) && !(dl.wm[w >> 5] & (1u << (w & 31u)))) {
                unmarked = w;
                break;
            }
        }
    }
    if (bad != ~0u || dmiss != 0 || ver != 0 || unmarked != ~0u) {
        s_sl.vmis++;
        if (s_sl_vlogged++ < 16) {
            PLOG_E("%s verify: mismatch item %08lx: state byte %ld (delta %02x setters %02x), dirty missing %lx, versions %lx, "
                   "unmarked word %ld",
                   s_sl_name, (unsigned long)tag, bad == ~0u ? -1L : (long)bad, bad == ~0u ? 0u : (unsigned)s_sv_b[bad],
                   bad == ~0u ? 0u : (unsigned)g[bad], (unsigned long)dmiss, (unsigned long)ver,
                   unmarked == ~0u ? -1L : (long)unmarked);
        }
    }
}

static __attribute__((noinline, cold)) int slot_miss(GxRetSlot* s, const u32* key, u32 nk, u32 soft, void (*fn)(void*),
                                                     void* arg, int verify, u32 tag) {
    if (nk > GX_RET_SLOT_KEYW) {
        s->off = 2;
        s_sl.failed++;
        return 0;
    }
    const SlotEnt* old = s->epoch == s_sp_epoch ? (const SlotEnt*)s->ent : NULL;
    if (old != NULL) {
        u32 hard = old->nk != nk;
        for (u32 i = 0; i < nk && !hard; i++) {
            hard |= ((soft >> i) & 1u) ? 0u : (old->key[i] ^ key[i]);
        }
        /* only the item's own words count (a fade of the shared words changes every item's key for a while) */
        if (hard != 0 && ++s->miss >= GX_RET_SLOT_CHURN) {
            s->off = 1; /* the key changes at every draw: a bake per draw costs more than the setters */
            s->pad = GX_RET_SLOT_BACKOFF;
            s_sl.churned++;
            return 0;
        }
    }
    u32 dirty, fx;
    const u32 nw = slot_bake(fn, arg, &dirty, &fx);
    const u32 eb = ((u32)sizeof(SlotEnt) + nk * 4u + 3u) & ~3u;
    const u32 sb = (u32)sizeof(GxRetState) + (nw == ~0u ? 0u : nw) * 4u;
    if (nw == ~0u || eb + sb > s_sp_cap) {
        s_sl.refused++;
        if (++s->fail >= 2) {
            s->off = 2;
            s_sl.failed++;
        }
        return 0; /* the state is as before the bake: the caller's calls run */
    }
    if (s_sp_used + eb + sb > s_sp_cap) {
        s_sp_used = 0; /* full: emptied whole; every slot's entry is stale from here */
        s_sp_epoch++;
        s_sl.resets++;
    }
    SlotEnt* e = sp_alloc(eb);
    GxRetState* st = sp_alloc(sb);
    st->nw = nw;
    st->ctx = gxrd_touches(s_dtmp, nw, s_ctxsel);
    st->dirty = dirty;
    st->fx = fx;
    memcpy(st->d, s_dtmp, nw * 4u);
    e->st = st;
    e->nk = nk;
    memcpy(e->key, key, nk * 4u);
    s->ent = e;
    s->epoch = s_sp_epoch;
    s_sl.bake++;
    if (verify) {
        slot_verify(st, fn, arg, tag);
    } else {
        gx_ret_apply(st);
    }
    return 1;
}

int gx_ret_slot_run(GxRetSlot* s, const u32* key, u32 nk, u32 soft, void (*fn)(void*), void* arg, int verify, u32 tag) {
    if (__builtin_expect(s->off != 0, 0)) {
        if (s->off == 1 && --s->pad == 0) {
            s->off = 0; /* churn back-off over: tried again */
            s->miss = 0;
        } else {
            s_sl.skip_off++;
            return 0;
        }
    }
    if (__builtin_expect(gx_dl_recording(), 0)) {
        s_sl.skip_rec++;
        return 0;
    }
    const SlotEnt* e = s->epoch == s_sp_epoch ? (const SlotEnt*)s->ent : NULL;
    if (e != NULL && e->nk == nk) {
        u32 d = 0;
        for (u32 i = 0; i < nk; i++) {
            d |= e->key[i] ^ key[i];
        }
        if (d == 0) {
            s->miss = 0;
            s_sl.hit++;
            if (__builtin_expect(verify, 0)) {
                slot_verify(e->st, fn, arg, tag);
            } else {
                gx_ret_apply(e->st);
            }
            return 1;
        }
    }
    return slot_miss(s, key, nk, soft, fn, arg, verify, tag);
}

static void slot_log(u32 frames) {
    if (s_sp == NULL || frames == 0) {
        return;
    }
    char rs[160];
    int n = 0;
    rs[0] = 0;
    for (u32 r = 0; r < s_sl_nr && n >= 0 && n < (int)sizeof(rs); r++) {
        n += snprintf(rs + n, sizeof(rs) - (size_t)n, " %s %lu", s_sl_rn[r], (unsigned long)(s_sl.rsn[r] / frames));
    }
    PLOG_I("%s frame %lu: per frame stored %lu (hit %lu, baked %lu) | own path: off %lu, recording %lu, refused %lu | "
           "fallback%s | new churn-off %lu fail-off %lu | pool %lu/%lu KB, resets %lu | verify checks %lu mismatch %lu (window)",
           s_sl_name, (unsigned long)gx_perf_frame_no(), (unsigned long)((s_sl.hit + s_sl.bake) / frames),
           (unsigned long)(s_sl.hit / frames), (unsigned long)(s_sl.bake / frames), (unsigned long)(s_sl.skip_off / frames),
           (unsigned long)(s_sl.skip_rec / frames), (unsigned long)(s_sl.refused / frames), rs, (unsigned long)s_sl.churned,
           (unsigned long)s_sl.failed, (unsigned long)(s_sp_used >> 10), (unsigned long)(s_sp_cap >> 10),
           (unsigned long)s_sl.resets, (unsigned long)s_sl.vchecks, (unsigned long)s_sl.vmis);
    memset(&s_sl, 0, sizeof(s_sl));
}

/* ---- Log (gxthreadstats=N) ---- */

void gx_ret_log(u32 frames) {
    if (gx_ret_mode <= 0) {
        return;
    }
    gx_ret_mapapply_log();
    slot_log(frames); /* nanimmat (TEMPORARY) */
    PLOG_I("nmap %lu frames: native %lu | gx: dlrec %lu bbox %lu bake %lu kind %lu dyn %lu key %lu churn %lu "
           "format %lu verify %lu | bakes %lu (dependent %lu room %lu draw %lu empty %lu) applied %lu unchanged %lu | "
           "mesh hit %lu learn %lu miss %lu | arena %lu KB",
           (unsigned long)frames, (unsigned long)s_st.native, (unsigned long)s_st.why[GX_RET_R_DLREC],
           (unsigned long)s_st.why[GX_RET_R_BBOX], (unsigned long)s_st.why[GX_RET_R_BAKE],
           (unsigned long)s_st.why[GX_RET_R_KIND], (unsigned long)s_st.why[GX_RET_R_DYN],
           (unsigned long)s_st.why[GX_RET_R_KEY], (unsigned long)s_st.why[GX_RET_R_CHURN],
           (unsigned long)s_st.why[GX_RET_R_FORMAT], (unsigned long)s_st.why[GX_RET_R_VERIFY],
           (unsigned long)s_st.bakes, (unsigned long)s_st.bake_dep, (unsigned long)s_st.bake_room,
           (unsigned long)s_st.bake_draw, (unsigned long)s_st.bake_empty, (unsigned long)s_st.applied,
           (unsigned long)s_st.unchanged, (unsigned long)s_st.mesh_hit, (unsigned long)s_st.mesh_learn,
           (unsigned long)s_st.mesh_miss, (unsigned long)(s_in_use >> 10));
    PLOG_I("nmap classes: hit %lu miss %lu (records new %lu shared %lu) installed %lu same %lu | tex checks %lu refused "
           "%lu, lut gone %lu | context kept %lu looked up %lu (replaced %lu), after kept %lu touched %lu | pool resets "
           "%lu, epoch %lu",
           (unsigned long)s_cs.hit, (unsigned long)s_cs.miss, (unsigned long)gx_cls_st.captured,
           (unsigned long)gx_cls_st.shared, (unsigned long)gx_cls_st.installed, (unsigned long)gx_cls_st.same,
           (unsigned long)gx_cls_st.texchecks, (unsigned long)gx_cls_st.texbad, (unsigned long)gx_cls_st.lutgone,
           (unsigned long)s_cs.kept, (unsigned long)s_cs.interned, (unsigned long)(s_ctx->replaced - s_cs.resets),
           (unsigned long)s_cs.after_kept, (unsigned long)s_cs.after_touch, (unsigned long)gx_cls_st.pool_resets,
           (unsigned long)gx_cls_epoch);
    if (gx_ret_mode == 2) {
        PLOG_I("nmap verify: state checks %lu differ %lu | batch checks %lu differ %lu | batch relearns %lu | class checks %lu differ %lu "
               "(blocks compared %lu)",
               (unsigned long)s_st.vchecks, (unsigned long)s_st.vdiff, (unsigned long)s_st.vtok,
               (unsigned long)s_st.vtokdiff, (unsigned long)s_st.vtokre, (unsigned long)s_cs.vchecks, (unsigned long)s_cs.vdiff,
               (unsigned long)s_cs.vblocks);
    }
    if (gx_nmapfast == 2) {
        u32 vc, vb;
        plat_gpu_vsh_const_verify(&vc, &vb);
        PLOG_I("nmapfast verify (totals): uniform row checks %lu differ %lu", (unsigned long)vc, (unsigned long)vb);
    }
    pl_log(frames);
    memset(&s_st, 0, sizeof(s_st));
    memset(&s_cs, 0, sizeof(s_cs));
    s_cs.resets = s_ctx->replaced; /* the replaced count at the window's start */
    memset(&gx_cls_st, 0, sizeof(gx_cls_st));
}
