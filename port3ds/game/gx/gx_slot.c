/* GX state slots: see port3ds/gx_slot.h. Switch posephase (TEMPORARY, docs/PORT_3DS_ICACHE_CORE0.md section 13). */
#include <string.h>

#include "gx_internal.h"
#include "plat/plat.h"
#include "port3ds/gx_slot.h"

#define ARENA_ENTRIES 4096u /* u32 words: per run a header (index << 8 | length) and the words */

typedef struct {
    u32 off, n;                     /* entries in the arena */
    u32 d_ver, d_xf, d_vtx, d_vdl;  /* counter increments (vdesc: low 32 bits; the high part follows from a carry) */
    u32 d_vdh;
    u32 dirty;
    u32 gen; /* the batch that filled it, 0 when it changed nothing */
} Slot;

typedef struct {
    u32 ver, xf, vtx;
    u64 vdesc;
    u32 dirty;
    u32 wm[GX_WM_WORDS];
    u32 wsum[2];
} Ctx;

static Slot s_slot[GX_SLOT_MAX];
static u32 s_arena[ARENA_ENTRIES];
static u32 s_used, s_gen;
static GxState s_base;       /* `gx` before the batch */
static Ctx s_pre;            /* counters and marks before the batch */
static u32 s_union[GX_WM_WORDS]; /* words some slot wrote */
static Ctx s_open_c;         /* counters at gx_slot_open */
static int s_open = -1;
static int s_fail;
static u32 s_max_slot, s_max_arena, s_batches;

/* verify */
static GxState s_vgx;
static Ctx s_vc;
static Ctx s_vlast; /* counters at the last sample (deltas) */
static u32 s_vpair[256][2]; /* the marked words of the last sample (index, value) */
static u32 s_vn;

static void ctx_take(Ctx* c) {
    c->ver = gx.version;
    c->xf = gx_xf_version;
    c->vtx = gx_vtx_version;
    c->vdesc = gx_vdesc_ver;
    c->dirty = gx_dirty;
    memcpy(c->wm, gx_wm, sizeof(gx_wm));
    memcpy(c->wsum, gx_wsum, sizeof(gx_wsum));
}

static void ctx_put(const Ctx* c) {
    gx.version = c->ver;
    gx_xf_version = c->xf;
    gx_vtx_version = c->vtx;
    gx_vdesc_ver = c->vdesc;
    gx_dirty = c->dirty;
    memcpy(gx_wm, c->wm, sizeof(gx_wm));
    memcpy(gx_wsum, c->wsum, sizeof(gx_wsum));
}

/* only the mark words a summary bit names (a mark word is never non-zero without its summary bit) */
static inline void marks_clear(void) {
    for (u32 h = 0; h < 2u; h++) {
        for (u32 t = gx_wsum[h]; t != 0; t &= t - 1u) {
            gx_wm[h * 32u + (u32)__builtin_ctz(t)] = 0;
        }
        gx_wsum[h] = 0;
    }
}

int gx_slot_usable(void) { return gx_set_mode.w == 0 && !gx_opt_statededup && !gx_dl_recording() && !gx_prim_is_open(); }

void gx_slot_begin(void) {
    ctx_take(&s_pre);
    memcpy(&s_base, &gx, sizeof(GxState));
    memset(s_union, 0, sizeof(s_union));
    s_gen++;
    s_used = 0;
    s_open = -1;
    s_fail = 0;
    marks_clear();
    gx_dirty = 0;
    s_batches++;
}

void gx_slot_open(u32 id) {
    if (id >= GX_SLOT_MAX) {
        s_fail = 1;
        return;
    }
    s_open = (int)id;
    s_open_c.ver = gx.version;
    s_open_c.xf = gx_xf_version;
    s_open_c.vtx = gx_vtx_version;
    s_open_c.vdesc = gx_vdesc_ver;
    marks_clear();
    gx_dirty = 0;
}

void gx_slot_close(void) {
    if (s_open < 0) {
        return;
    }
    Slot* s = &s_slot[s_open];
    s->gen = s_gen;
    const u32* g = (const u32*)(const void*)&gx;
    s->off = s_used;
    u32 n = 0;
    for (u32 h = 0; h < 2u; h++) {
        for (u32 t = gx_wsum[h]; t != 0; t &= t - 1u) {
            const u32 i = h * 32u + (u32)__builtin_ctz(t);
            u32 m = gx_wm[i];
            s_union[i] |= m;
            while (m != 0) {
                const u32 b = (u32)__builtin_ctz(m);
                const u32 inv = ~(m >> b);
                u32 run = inv != 0 ? (u32)__builtin_ctz(inv) : 32u - b;
                m &= run >= 32u ? 0u : ~(((1u << run) - 1u) << b);
                const u32 idx = i * 32u + b;
                if (idx >= GX_NWORDS) {
                    continue;
                }
                if (idx + run > GX_NWORDS) {
                    run = GX_NWORDS - idx;
                }
                if (s_used + n + 1u + run > ARENA_ENTRIES) {
                    s_fail = 1;
                    continue;
                }
                u32* a = &s_arena[s_used + n];
                a[0] = idx << 8 | run;
                for (u32 r = 0; r < run; r++) {
                    a[1 + r] = g[idx + r];
                }
                n += 1u + run;
            }
        }
    }
    s->n = n;
    s_used += n;
    s->d_ver = gx.version - s_open_c.ver;
    s->d_xf = gx_xf_version - s_open_c.xf;
    s->d_vtx = gx_vtx_version - s_open_c.vtx;
    {
        const u64 dv = gx_vdesc_ver - s_open_c.vdesc;
        s->d_vdl = (u32)dv;
        s->d_vdh = (u32)(dv >> 32);
    }
    s->dirty = gx_dirty;
    if ((n | s->d_ver | s->d_xf | s->d_vtx | s->d_vdl | s->d_vdh | s->dirty) == 0) {
        s->gen = 0; /* the step found the state as it wanted it (a memo hit, equal compares): nothing to apply */
    }
    if (n > s_max_slot) {
        s_max_slot = n;
    }
    if (s_used > s_max_arena) {
        s_max_arena = s_used;
    }
    s_open = -1;
}

int gx_slot_failed(void) { return s_fail; }

void gx_slot_replay(void) {
    u32* g = (u32*)(void*)&gx;
    const u32* b = (const u32*)(const void*)&s_base;
    for (u32 i = 0; i < GX_WM_WORDS; i++) {
        u32 m = s_union[i];
        while (m != 0) {
            const u32 bit = (u32)__builtin_ctz(m);
            m &= m - 1u;
            const u32 idx = i * 32u + bit;
            if (idx < GX_NWORDS) {
                g[idx] = b[idx];
            }
        }
    }
    ctx_put(&s_pre);
}

void gx_slot_apply(u32 id) {
    const Slot* s = &s_slot[id];
    if (s->gen != s_gen) {
        return; /* not captured in this batch: nothing to apply */
    }
    if (s->n != 0) {
        u32* g = (u32*)(void*)&gx;
        const u32* a = &s_arena[s->off];
        for (const u32* e = a + s->n; a < e;) {
            const u32 idx = a[0] >> 8, run = a[0] & 255u;
            for (u32 r = 0; r < run; r++) {
                g[idx + r] = a[1 + r];
            }
            gx_wmark_range(idx, idx + run - 1u);
            a += 1u + run;
        }
    }
    gx.version += s->d_ver;
    gx_xf_version += s->d_xf;
    gx_vtx_version += s->d_vtx;
    gx_vdesc_ver += (u64)s->d_vdl | (u64)s->d_vdh << 32;
    gx_dirty |= s->dirty;
}

void gx_slot_end(void) { s_open = -1; }

void gx_slot_stats(u32* max_slot_words, u32* max_arena_words, u32* batches) {
    *max_slot_words = s_max_slot;
    *max_arena_words = s_max_arena;
    *batches = s_batches;
}

/* ---- verify ---- */

void gx_slot_vsave(void) {
    memcpy(&s_vgx, &gx, sizeof(GxState));
    ctx_take(&s_vc);
    s_vlast = s_vc;
}

/* The state goes back; the version counters do not (a version must never be reused with other content). */
void gx_slot_vrestore(void) {
    Ctx now;
    ctx_take(&now);
    memcpy(&gx, &s_vgx, sizeof(GxState));
    ctx_put(&s_vc);
    gx.version = now.ver;
    gx_xf_version = now.xf;
    gx_vtx_version = now.vtx;
    gx_vdesc_ver = now.vdesc;
    s_vlast = now;
}

static inline u32 mix(u32 h, u32 v) { return (h ^ v) * 0x01000193u + (h >> 15); }

u32 gx_slot_vsample(int clear, u32* ctr) {
    u32 h = 0x811C9DC5u;
    const u32* g = (const u32*)(const void*)&gx;
    s_vn = 0;
    for (u32 i = 0; i < GX_WM_WORDS; i++) {
        if (!((gx_wsum[i >> 5] >> (i & 31u)) & 1u)) {
            continue;
        }
        u32 m = gx_wm[i];
        while (m != 0) {
            const u32 b = (u32)__builtin_ctz(m);
            m &= m - 1u;
            const u32 idx = i * 32u + b;
            h = mix(h, idx);
            h = mix(h, idx < GX_NWORDS ? g[idx] : 0u);
            if (s_vn < 256u) {
                s_vpair[s_vn][0] = idx;
                s_vpair[s_vn][1] = idx < GX_NWORDS ? g[idx] : 0u;
                s_vn++;
            }
        }
    }
    u32 c = 0x811C9DC5u;
    c = mix(c, gx_dirty);
    c = mix(c, gx.version - s_vlast.ver);
    c = mix(c, gx_xf_version - s_vlast.xf);
    c = mix(c, gx_vtx_version - s_vlast.vtx);
    c = mix(c, (u32)(gx_vdesc_ver - s_vlast.vdesc));
    *ctr = c;
    if (clear) {
        marks_clear();
        gx_dirty = 0;
    }
    s_vlast.ver = gx.version;
    s_vlast.xf = gx_xf_version;
    s_vlast.vtx = gx_vtx_version;
    s_vlast.vdesc = gx_vdesc_ver;
    return h;
}

/* The hash of the whole GxState (words nothing marked included): the pose's end state, A against B. */
u32 gx_slot_vfull(void) {
    const u32* g = (const u32*)(const void*)&gx;
    u32 h = 0x811C9DC5u;
    for (u32 i = 0; i + 1u < GX_NWORDS; i++) { /* not the last word: the state version (kept monotonic across the verify's restore) */
        h = mix(h, g[i]);
    }
    return h;
}

/* the marked words of the last sample (up to 256 pairs: index, value); returns the count */
u32 gx_slot_vlast(u32* pairs, u32 max) {
    const u32 n = s_vn < max ? s_vn : max;
    memcpy(pairs, s_vpair, n * 8u);
    return n;
}
