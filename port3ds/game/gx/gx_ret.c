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
 * Game thread only; gxthread=0 (gxone implies it), so `gx` is the only GX state. */
#include <stdlib.h>
#include <string.h>

#include "gx_internal.h"
#include "gx_ret_delta.h"
#include "plat/gpu.h"
#include "plat/plat.h"
#include "port3ds/gx_ret.h"

int gx_ret_mode = -1;

#define GXS_BYTES ((u32)sizeof(GxState))
_Static_assert(sizeof(GxState) % 4 == 0, "GxState in words");
_Static_assert(sizeof(GxState) / 4 < 65536, "delta word index in 16 bits");

enum { FX_VTX = 1, FX_XF = 2, FX_VDESC = 4 };
struct GxRetState {
    u32 nw;    /* delta words */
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
    u32 vchecks, vdiff, vtok, vtokdiff;
    u32 frames;
} s_st;
static u32 s_vlogged, s_deplogged;

int gx_ret_init(void) {
    int m = plat_switch_int("nmap", 0);
    if (m < 0 || m > 2) {
        m = 0;
    }
    if (m != 0) {
        const char* why = NULL;
        if (gx_opt_one != 1) {
            why = "needs gxone=1";
        } else if (plat_gpu_chunk_active() == 0) {
            why = "needs gxchunk";
        } else if (gx_rec_mode != 0) {
            why = "needs gxthread=0";
        } else if (gx_opt_statededup) {
            why = "not with gxstatededup";
        } else if (!gx_dlcache_batches_on()) {
            why = "needs gxcache and gxbatch";
        }
        if (why == NULL && s_save == NULL) {
            s_save = malloc(GXS_BYTES);
            s_post_a = malloc(GXS_BYTES);
            s_skip = calloc(GXS_BYTES, 1);
            s_skip_l = calloc(GXS_BYTES, 1);
            s_dtmp = malloc(DTMP_WORDS * 4);
            if (s_save == NULL || s_post_a == NULL || s_skip == NULL || s_skip_l == NULL || s_dtmp == NULL) {
                why = "no memory";
            } else {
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
            PLOG_I("nmap=%d: retained map parts%s, arena budget %lu KB", m, m == 2 ? " (verify)" : "",
                   (unsigned long)(s_budget >> 10));
        }
    }
    gx_ret_mode = m;
    return m;
}

/* ---- Arena ---- */

GxRetArena* gx_ret_arena_new(void) { return calloc(1, sizeof(GxRetArena)); }

void gx_ret_arena_free(GxRetArena* a) {
    if (a == NULL) {
        return;
    }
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
    u64 dv = gx_vdesc_ver[0];
    memset(&gx, pat, GXS_BYTES);
    gx_dirty = 0;
    fn(arg);
    *dirty |= gx_dirty;
    *fx |= (gx_vtx_version != vv ? FX_VTX : 0) | (gx_xf_version != xv ? FX_XF : 0) | (gx_vdesc_ver[0] != dv ? FX_VDESC : 0);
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

void gx_ret_apply(const GxRetState* s) {
    if (gx_prim_is_open()) {
        gx_end_open_primitive(__builtin_return_address(0)); /* as the first setter would */
    }
    if (gxrd_apply((u32*)&gx, s->d, s->nw)) {
        gx.version++;
        gx_dirty |= s->dirty;
        if (s->fx & FX_VTX) {
            gx_vtx_version++;
        }
        if (s->fx & FX_XF) {
            gx_xf_version++;
        }
        if (s->fx & FX_VDESC) {
            gx_vdesc_ver[0]++;
        }
        s_st.applied++;
    } else {
        s_st.unchanged++;
    }
}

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
        s_st.vtokdiff += t != m->tok;
    }
    m->tok = t;
}

/* ---- Log (gxthreadstats=N) ---- */

void gx_ret_log(u32 frames) {
    if (gx_ret_mode <= 0) {
        return;
    }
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
    if (gx_ret_mode == 2) {
        PLOG_I("nmap verify: state checks %lu differ %lu | batch checks %lu differ %lu", (unsigned long)s_st.vchecks,
               (unsigned long)s_st.vdiff, (unsigned long)s_st.vtok, (unsigned long)s_st.vtokdiff);
    }
    memset(&s_st, 0, sizeof(s_st));
}
