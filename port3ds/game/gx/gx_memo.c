/* Switch npcmemo (default 0): identity-safe memos of GX setter runs; the contract is in port3ds/gxmemo.h.
 *
 * Why a state compare and not a version number: between two material calls the game sets the vertex layout, the
 * matrices and the textures, so gx.version moves at every draw; but the material's own words (TEV stages, channel
 * controls, texture maps) stay where the last call left them. A call whose key (inputs) equals an earlier one writes
 * the same words again; when the region it writes already holds them, every setter of the run returns at its own
 * equal-compare (no version bump, no dirty class), so skipping the run changes nothing.
 *
 * Four ways per kind, replaced round robin; a snapshot is the region after a real call. A hit needs the key and the
 * snapshot, so the entry stays valid whatever else changed in between (a changed region is a miss, never a stale hit).
 *
 * 0: off. 1: skip. 2: verify (never skips; compares the whole state after the real calls). */
#include <string.h>

#include "gx_internal.h"
#include "plat/plat.h"
#include "port3ds/gxmemo.h"

#define WAYS 4

/* the fog words are consecutive in GxState: type, start, end, near, far, colour */
#define FOG_OFF offsetof(GxState, fog_type)
#define FOG_LEN (offsetof(GxState, fog_color) + sizeof(GXColor) - FOG_OFF)

typedef struct {
    u8 num_tev, num_texgens, num_ind;
    u8 tev[sizeof(((GxState*)0)->tev)];
} SnapTev;

typedef struct {
    u8 num_chans;
    u8 chan[sizeof(((GxState*)0)->chan)];
    GXColor amb[2], mat[2];
    u8 fog[FOG_LEN];
} SnapChan;

typedef struct {
    u8 n;
    GxTexObj map[GX_MAX_TEXMAP];
    u8 valid[GX_MAX_TEXMAP];
    u8 texgen[sizeof(((GxState*)0)->texgen)];
    u8 cur_texmtx[GX_MAX_TEXGEN];
    f32 mtx[GX_MAX_TEXMAP][3][4];
    u8 is3x4[GX_MAX_TEXMAP];
    GxTlutObj tlut0;
} SnapTex;

typedef struct {
    u32 n;
    u32 key[GXMEMO_KEY_MAX];
    union {
        SnapTev tev;
        SnapChan chan;
        SnapTex tex;
    } s;
} Entry;

static int s_mode = -1; /* npcmemo */
static Entry s_ent[GXMEMO_KINDS][WAYS];
static u8 s_used[GXMEMO_KINDS]; /* entries in use */
static u8 s_next[GXMEMO_KINDS]; /* the way to replace next */
static u32 s_enters[GXMEMO_KINDS], s_hits[GXMEMO_KINDS], s_misses[GXMEMO_KINDS];
static u32 s_checks[GXMEMO_KINDS], s_bad[GXMEMO_KINDS], s_bad_logged;

/* verify: the state when a call would have been skipped */
static struct {
    int pending[GXMEMO_KINDS];
    GxState st;
    u32 dirty, xfv;
} s_ver;

static u8 s_want_desc[9][GX_VA_MAX_ATTR]; /* GXMEMO_LAYOUT: the vertex description after the calls, by texture count */

static void memo_init(void) {
    s_mode = plat_switch_int("npcmemo", plat_path_sp());
    if (s_mode < 0 || s_mode > 2) {
        s_mode = 0;
    }
    for (u32 n = 0; n <= 8; n++) {
        memset(s_want_desc[n], GX_NONE, sizeof(s_want_desc[n]));
        s_want_desc[n][GX_VA_POS] = GX_INDEX16;
        s_want_desc[n][GX_VA_NRM] = GX_INDEX16;
        s_want_desc[n][GX_VA_CLR0] = GX_INDEX16;
        for (u32 j = 0; j < n; j++) {
            s_want_desc[n][GX_VA_TEX0 + j] = GX_INDEX16;
        }
    }
    if (s_mode != 0) {
        PLOG_I("npcmemo=%d: material and vertex layout memos%s", s_mode, s_mode == 2 ? " (verify: never skips)" : "");
    }
}

/* ---- the regions ---- */

/* memcmp's result (0: equal) by word loads: newlib's memcmp goes byte by byte unless both pointers are word-aligned. */
static inline int memdiff(const void* a, const void* b, u32 n) { return !gx_mem_equal(a, b, n); }

static void snap_tev(SnapTev* s) {
    s->num_tev = gx.num_tev;
    s->num_texgens = gx.num_texgens;
    s->num_ind = gx.num_ind;
    memcpy(s->tev, gx.tev, (u32)(gx.num_tev < GX_MAX_TEV ? gx.num_tev : GX_MAX_TEV) * sizeof(gx.tev[0]));
}
static int same_tev(const SnapTev* s) {
    return gx.num_tev == s->num_tev && gx.num_texgens == s->num_texgens && gx.num_ind == s->num_ind &&
           memdiff(gx.tev, s->tev, (u32)(s->num_tev < GX_MAX_TEV ? s->num_tev : GX_MAX_TEV) * sizeof(gx.tev[0])) == 0;
}

static void snap_chan(SnapChan* s) {
    s->num_chans = gx.num_chans;
    memcpy(s->chan, gx.chan, sizeof(gx.chan));
    memcpy(s->amb, gx.amb, sizeof(gx.amb));
    memcpy(s->mat, gx.mat, sizeof(gx.mat));
    memcpy(s->fog, (const u8*)&gx + FOG_OFF, FOG_LEN);
}
static int same_chan(const SnapChan* s, int mat) {
    return gx.num_chans == s->num_chans && memdiff(gx.chan, s->chan, sizeof(gx.chan)) == 0 &&
           memdiff(gx.amb, s->amb, sizeof(gx.amb)) == 0 && (!mat || memcmp(gx.mat, s->mat, sizeof(gx.mat)) == 0) &&
           memdiff((const u8*)&gx + FOG_OFF, s->fog, FOG_LEN) == 0;
}

static void snap_tex(SnapTex* s, u32 n) {
    s->n = (u8)n;
    memcpy(s->map, gx.tex_map, n * sizeof(gx.tex_map[0]));
    memcpy(s->valid, gx.tex_map_valid, n);
    memcpy(s->texgen, gx.texgen, n * sizeof(gx.texgen[0]));
    memcpy(s->cur_texmtx, gx.cur_texmtx, n);
    memcpy(s->mtx, gx.tex_mtx, n * sizeof(gx.tex_mtx[0]));
    memcpy(s->is3x4, gx.tex_mtx_is_3x4, n);
    s->tlut0 = gx.tlut[0];
}
static int same_tex(const SnapTex* s) {
    const u32 n = s->n;
    return memdiff(gx.tex_map, s->map, n * sizeof(gx.tex_map[0])) == 0 && memcmp(gx.tex_map_valid, s->valid, n) == 0 &&
           memdiff(gx.texgen, s->texgen, n * sizeof(gx.texgen[0])) == 0 && memcmp(gx.cur_texmtx, s->cur_texmtx, n) == 0 &&
           memdiff(gx.tex_mtx, s->mtx, n * sizeof(gx.tex_mtx[0])) == 0 && memcmp(gx.tex_mtx_is_3x4, s->is3x4, n) == 0 &&
           memdiff(&gx.tlut[0], &s->tlut0, sizeof(s->tlut0)) == 0;
}

/* GXMEMO_LAYOUT: key = {pos, nrm, clr, tex...}. Writes into `gx` what the game's GXClearVtxDesc, GXSetVtxDesc
 * (INDEX16), GXSetVtxAttrFmt (vtxfmt 0) and GXSetArray calls end in (animdrv.c renderProc: position, normal, colour 0
 * and n texture attributes; strides 12, 12, 4, 8), comparing as it goes. The calls pass through a cleared
 * description that nothing observes, so the end state is the same. The vertex versions are bumped once, and only when
 * a word changed (the calls bump them at every call: a cache keyed by them only sees fewer false changes). Returns 1
 * when nothing changed. */
static int apply_layout(const u32* key, u32 n) {
    const u32 nt = n - 3;
    int fmt_changed = 0, changed = 0;
    if (memdiff(gx.vtx_desc, s_want_desc[nt], GX_VA_MAX_ATTR) != 0) {
        memcpy(gx.vtx_desc, s_want_desc[nt], GX_VA_MAX_ATTR);
        gx_cmark(gx.vtx_desc, sizeof(gx.vtx_desc));
        fmt_changed = 1;
    }
    GxAttrFmt* f = gx.vat[0];
    for (u32 j = 0; j < 3 + nt; j++) {
        /* position, normal, colour 0 (attributes 9, 10, 11), then texture 0.. (13..) */
        const u32 a = j < 3 ? (u32)GX_VA_POS + j : (u32)GX_VA_TEX0 + (j - 3);
        const u8 cnt = j == 0 ? GX_POS_XYZ : j == 1 ? GX_NRM_XYZ : j == 2 ? GX_CLR_RGBA : GX_TEX_ST;
        const u8 type = j == 2 ? GX_RGBA8 : GX_F32;
        const u8 stride = j < 2 ? 12 : j == 2 ? 4 : 8;
        if (f[a].cnt != cnt || f[a].type != type || f[a].frac != 0) {
            f[a] = (GxAttrFmt){cnt, type, 0};
            gx_cmark(&f[a], sizeof(f[a]));
            fmt_changed = 1;
        }
        if ((u32)(uintptr_t)gx.array_base[a] != key[j] || gx.array_stride[a] != stride) {
            gx.array_base[a] = (const u8*)(uintptr_t)key[j];
            gx.array_stride[a] = stride;
            gx_cmark(&gx.array_base[a], sizeof(gx.array_base[0]));
            gx_cmark(&gx.array_stride[a], 1);
            changed = 1;
        }
    }
    if (fmt_changed) {
        gx_vdesc_ver++;
    }
    if (fmt_changed || changed) {
        gx_vtx_version++;
    }
    return !(fmt_changed || changed);
}

/* ---- entries ---- */

static Entry* find(int kind, const u32* key, u32 n) {
    for (u32 w = 0; w < s_used[kind]; w++) {
        Entry* e = &s_ent[kind][w];
        if (e->n == n && memdiff(e->key, key, n * sizeof(u32)) == 0) {
            return e;
        }
    }
    return NULL;
}

static int entry_same(int kind, const Entry* e) {
    switch (kind) {
    case GXMEMO_TEV: return same_tev(&e->s.tev);
    case GXMEMO_CHAN: return same_chan(&e->s.chan, 0);
    case GXMEMO_CHAN_MAT: return same_chan(&e->s.chan, 1);
    default: return same_tex(&e->s.tex);
    }
}

static void entry_snap(int kind, Entry* e) {
    switch (kind) {
    case GXMEMO_TEV: snap_tev(&e->s.tev); break;
    case GXMEMO_CHAN:
    case GXMEMO_CHAN_MAT: snap_chan(&e->s.chan); break;
    default: snap_tex(&e->s.tex, e->key[0]); break;
    }
}

/* Live change (port3ds/game/test_live.c, game thread, frame boundary): mode 0 or 1. The memo table is emptied, so no
 * entry written before the change is used after it. */
void gx_memo_live_set(int mode) {
    if (s_mode < 0) {
        memo_init();
    }
    s_mode = mode != 0;
    memset(s_used, 0, sizeof(s_used));
    memset(s_next, 0, sizeof(s_next));
    PLOG_I("npcmemo=%d (live)", s_mode);
}

/* Switch nanimmat (Debug, TEMPORARY; gx_ret.c slot bakes): the mode in force for the bake's two scratch runs. The bake
 * sets 0 (the memo must not compare against or snapshot the scratch states) and puts the old mode back after. */
int gx_memo_swap(int mode) {
    if (s_mode < 0) {
        memo_init();
    }
    const int old = s_mode;
    s_mode = mode;
    return old;
}

/* Nothing records and no primitive is open: a setter applies to `gx` at once. gxown's bit only adds its hook. */
static inline int quiet(void) { return (gx_set_mode.w & ~(uintptr_t)GX_SET_MODE_OWN) == 0; }

int gx_memo_enter(int kind, const u32* key, u32 n) {
    if (__builtin_expect(s_mode < 0, 0)) {
        memo_init();
    }
    if (s_mode == 0 || !quiet() || n == 0 || n > GXMEMO_KEY_MAX) {
        return GXMEMO_OFF;
    }
    s_enters[kind]++;
    if (kind == GXMEMO_LAYOUT) {
        /* the vertex setters' dedup table (gxstatededup) would not see the words written here */
        if (n < 3 || n > 3 + 8 || gx_opt_statededup) {
            return GXMEMO_OFF;
        }
        if (s_mode == 1) {
            if (apply_layout(key, n)) {
                s_hits[kind]++;
            } else {
                s_misses[kind]++;
            }
            return GXMEMO_SKIP;
        }
        /* verify: the state the memo makes, then the state back for the game's calls (their end state is compared) */
        static GxState pre;
        memcpy(&pre, &gx, sizeof(GxState));
        const u32 vv = gx_vtx_version;
        const u64 dv = gx_vdesc_ver;
        if (apply_layout(key, n)) {
            s_hits[kind]++;
        } else {
            s_misses[kind]++;
        }
        memcpy(&s_ver.st, &gx, sizeof(GxState));
        s_ver.dirty = gx_dirty;
        s_ver.xfv = gx_xf_version;
        memcpy(&gx, &pre, sizeof(GxState));
        gx_vtx_version = vv;
        gx_vdesc_ver = dv;
        s_ver.pending[kind] = 1;
        return GXMEMO_RUN;
    }
    if (kind == GXMEMO_TEX && (key[0] == 0 || key[0] > GX_MAX_TEXMAP)) {
        return GXMEMO_OFF;
    }
    const Entry* e = find(kind, key, n);
    if (e != NULL && entry_same(kind, e)) {
        s_hits[kind]++;
        if (s_mode == 1) {
            return GXMEMO_SKIP;
        }
        memcpy(&s_ver.st, &gx, sizeof(GxState));
        s_ver.dirty = gx_dirty;
        s_ver.xfv = gx_xf_version;
        s_ver.pending[kind] = 1;
        return GXMEMO_RUN;
    }
    s_misses[kind]++;
    return GXMEMO_RUN;
}

void gx_memo_leave(int kind, const u32* key, u32 n) {
    if (s_mode <= 0 || !quiet()) {
        s_ver.pending[kind] = 0;
        return;
    }
    if (s_ver.pending[kind]) {
        s_ver.pending[kind] = 0;
        s_checks[kind]++;
        if (memcmp(&gx, &s_ver.st, sizeof(GxState)) != 0 || gx_dirty != s_ver.dirty || gx_xf_version != s_ver.xfv) {
            s_bad[kind]++;
            if (s_bad_logged < 8) {
                s_bad_logged++;
                u32 at = 0;
                while (at < sizeof(GxState) && ((const u8*)&gx)[at] == ((const u8*)&s_ver.st)[at]) {
                    at++;
                }
                PLOG_W("npcmemo verify: kind %d the game's calls end in another state than the memo: state byte %lu of %lu, dirty %lx -> %lx, xf %lu -> %lu",
                       kind, (unsigned long)at, (unsigned long)sizeof(GxState), (unsigned long)s_ver.dirty,
                       (unsigned long)gx_dirty, (unsigned long)s_ver.xfv, (unsigned long)gx_xf_version);
            }
        }
        return;
    }
    if (kind == GXMEMO_LAYOUT) {
        return;
    }
    Entry* e = find(kind, key, n);
    if (e == NULL) {
        u32 w;
        if (s_used[kind] < WAYS) {
            w = s_used[kind]++;
        } else {
            w = s_next[kind];
            s_next[kind] = (u8)((w + 1) % WAYS);
        }
        e = &s_ent[kind][w];
        e->n = n;
        memcpy(e->key, key, n * sizeof(u32));
    }
    entry_snap(kind, e);
}

void gx_memo_log(u32 frames) {
    if (s_mode <= 0 || frames == 0) {
        return;
    }
    static const char* const names[GXMEMO_KINDS] = {"tev", "chan", "chanmat", "tex", "layout"};
    /* One line for all kinds: calls/unchanged per frame, the verify totals summed. */
    char line[200];
    int n = snprintf(line, sizeof(line), "npcmemo frame %lu: calls/unchanged%s per frame", (unsigned long)gx_perf_frame_no(),
                     s_mode == 1 ? " (skipped)" : " (not skipped)");
    unsigned long checks = 0, bad = 0;
    for (int k = 0; k < GXMEMO_KINDS; k++) {
        checks += s_checks[k];
        bad += s_bad[k];
        if (s_enters[k] != 0 && n > 0 && n < (int)sizeof(line)) {
            n += snprintf(line + n, sizeof(line) - (size_t)n, " %s %lu/%lu", names[k], (unsigned long)(s_enters[k] / frames),
                          (unsigned long)(s_hits[k] / frames));
        }
        s_enters[k] = s_hits[k] = s_misses[k] = 0;
    }
    PLOG_I("%s; verify %lu checks, %lu differ (total)", line, checks, bad);
}
