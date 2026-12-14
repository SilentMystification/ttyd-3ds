/* VRAM texture tier and texture census (docs/archive/PORT_3DS_QTM.md, "VRAM").
 *
 * Every texture a game uploads lives in linear FCRAM (C3D_TexInit), so the
 * GPU reads all of them over the FCRAM bus, while about 1.4 MiB of VRAM is
 * free beside the render targets. With the switch vramtex=1 the hottest
 * textures get a second copy in VRAM and the GPU samples that one:
 *
 *   - a texture is a candidate once it has lived VT_MIN_AGE frames and was
 *     bound in VT_MIN_FRAMES of them (a texture the game rewrites is freed
 *     and created again each time, so it never qualifies and stays linear);
 *   - after a frame is queued, the hottest candidates of that frame are
 *     copied linear -> VRAM by the GPU (GX_TextureCopy, at most vramtexrate
 *     KiB and VT_MAX_COPIES textures a frame) and their data pointer is
 *     swapped;
 *   - the linear copy is kept, so eviction is a pointer swap: textures not
 *     bound for VT_COLD frames make room, and when a VRAM allocation of the
 *     renderer fails (a copy target) everything is evicted, the VRAM is given
 *     back and the tier pauses. Render targets always win.
 *
 * The tier's VRAM is one block per bank, taken once and sub-allocated here,
 * so small textures never fragment the VRAM heap the copy targets use.
 *
 * It hooks citro3d by linker --wrap (C3D_TexInitWithParams, C3D_TexBind,
 * C3D_TexDelete, C3D_FrameEnd), so the renderer needs no change; the four
 * vt_* functions are what direct calls from the renderer would use instead.
 * Rule for the renderer: nothing writes a non-target texture's data after it
 * was created.
 *
 * vramstats=N logs a census every N frames, with the tier on or off: the
 * textures bound per frame and their bytes by PICA format, split by where
 * the GPU reads them (linear FCRAM or VRAM).
 *
 * Default off: whether the GPU reads VRAM faster than FCRAM under load is a
 * console measurement. Azahar shows only that the picture is unchanged.
 *
 * With vramtable=1 (memplace.c, "The fixed VRAM table") the tier's blocks are the table's texture arenas (up to
 * PLAT_VT_TIER_MAX, fixed at boot, never given back; blocks 0 and 1, the rest of the EFB's zones, change with the
 * resolution mode: plat_vt_tier_changed), copy targets have their own region, and promotion is
 * by bytes sampled: any texture bound within the last 60 frames (and in 2 of them) is a candidate, ranked by smoothed
 * binds per frame times its size; vramtexrate defaults to 1024 KB a frame and 8 textures a frame.
 *
 * With gpuplace=1 (memplace.c) the tier's VRAM is one memplace placement
 * ("vram textures", VRAM tier, PLAT_PF_GPU_ONLY) instead of a block per
 * bank: the VRAM tier's budget is what the renderer's fixed targets leave
 * less vramtexreserve. Pressure gives it back (plat_place_release) and a
 * later frame places it again (plat_place_retry). Freed VRAM (evictions,
 * deletes) is reused only once the GPU fence says every record submitted
 * before the change is done, not after a fixed number of frames. */
#include <3ds.h>
#include <citro3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat_internal.h"

#define VT_SLOTS 2048u /* hash slots (power of two); at most half are used */
#define VT_MIN_AGE 30u
#define VT_MIN_FRAMES 8u
#define VT_COLD 120u
#define VT_MAX_COPIES 8 /* the most a frame can copy (vramtable; s_max_copies is 4 without it) */
#define VT_ZOMBIES 128
#define VT_VARENAS PLAT_VT_TIER_MAX /* VRAM arenas */
#define VT_QARENA VT_VARENAS        /* texqtm: the QTM pool is the last arena */
#define VT_NLENT 2                  /* the arenas over idle copy-target slots (memplace.c) */
#define VT_LENT0 (VT_VARENAS + 1)
#define VT_ARENAS (VT_VARENAS + 1 + VT_NLENT)
#define VT_LEND_IDLE 120u           /* frames a slot has no live copy target before it is lent */
#define VT_QTM_COPY (256u << 10)    /* the most a frame copies into QTM (CPU memcpy on the render thread) */
#define VT_ALIGN 0x80u
#define VT_FREE_DELAY 3u /* frames between an eviction and the reuse of its VRAM */
#define VT_COPY_MAX (1024u << 10) /* the largest texture the tier takes (vramtexmax is capped at 1024 KB) */
#define VT_PAUSE 600u    /* frames without the tier after a failed target allocation */
#define VT_FORMATS 14
#define VT_RECENT 60u /* vramtable: a texture bound within this many frames is a candidate */

typedef struct {
    C3D_Tex* tex; /* key; NULL: free slot */
    void* lin;    /* the linear data (always kept) */
    void* vram;   /* the VRAM copy the GPU samples, or NULL */
    u32 bytes;    /* all levels */
    u32 born, last_frame;
    u32 heat; /* binds per frame, smoothed, 8.8 */
    u16 frame_binds;
    u16 frames_used;
    u8 arena;
    u32 promoted_at; /* frame of the promotion (vtverify) */
    u64 bw; /* texbw: bytes sampled (binds x level-0 size) in the interval */
} VtEnt;

typedef struct {
    u8* base;
    u32 size;
    int release; /* give the block back once nothing is in it */
} VtArena;

typedef struct {
    u8 arena;
    u32 off, size, frame;
    u32 seq; /* gpuplace: the last record submitted when it was freed (the GPU fence frees it) */
} VtZombie;

bool __real_C3D_TexInitWithParams(C3D_Tex* tex, C3D_TexCube* cube, C3D_TexInitParams p);
void __real_C3D_TexBind(int unitId, C3D_Tex* tex);
void __real_C3D_TexDelete(C3D_Tex* tex);
void __real_C3D_FrameEnd(u8 flags);

static int s_mode = -1; /* 0 off, 1 census only, 2 tier on */
static LightLock s_lock;
static VtEnt* s_ent;
static u32 s_count;
static u32 s_frame;
static C3D_Tex* s_bound[3];
static C3D_Tex* s_vram_failed; /* the texture whose VRAM allocation just failed: a copy target */
static VtArena s_arena[VT_ARENAS];
static int s_arenas_made;
static VtZombie s_zombie[VT_ZOMBIES];
static u32 s_zombies;
static volatile int s_pressure;
static u32 s_pause_until;
static u32 s_reserve, s_cap, s_rate, s_budget;
static u32 s_stats_every;
static u32 s_lend_idle[VT_NLENT];
static u32 s_lent_n, s_taken_n;
/* Temporary A/B and probe switches (branch vis_brick; remove after the console test, docs/PORT_3DS_SWITCHES.md):
 * vtlend=0 turns the lending of idle copy-target slots off; vtverify=N reads N promoted textures back every frame
 * (round robin) and compares them with their linear copies. */
static int s_vt_lend = 1;
static u32 s_verify_n, s_verify_cur, s_verify_bad;
static u8* s_verify_buf;
static int s_qtm_want;     /* texqtm: the QTM pool is on */
static int s_vram_pool = 1; /* the VRAM arenas are on (vramtex, vramtable or gpuplace; not texqtm alone) */
static int s_wide;         /* promotion by bytes sampled (vramtable or texqtm) */
/* texbw=N (Debug switch, default 0): every N frames one "texbw:" line: texture bandwidth proxy per frame. A bind is
 * one C3D_TexBind (about one draw of that texture); sampled bytes = binds x level-0 bytes (the texels a draw could
 * read at most, not what it reads). Split by memory (linear / VRAM), by format and by mip chain. */
static u32 s_bw_every;
static struct {
    u32 frames, binds, binds_mip;
    u64 bytes_lin, bytes_vram, bytes_qtm, texels, mipbytes;
    u64 fmt_bytes[VT_FORMATS], fmt_texels[VT_FORMATS];
    u64 dist_lin, dist_vram, dist_qtm; /* distinct textures bound a frame: bytes (all levels) */
} s_bw;
static int s_policy;        /* gpuplace */
static int s_place = -1;    /* gpuplace: the "vram textures" placement */
static int s_table_want;    /* vramtable: promotion by bytes sampled, arenas from the fixed VRAM table (memplace.c) */
static u32 s_max_copies = 4;
/* census, summed over the interval */
static struct {
    u32 frames;
    u32 tex_lin, tex_vram, tex_qtm; /* distinct tracked textures bound per frame */
    u64 bytes_lin, bytes_vram, bytes_qtm; /* their bytes */
    u64 fmt_lin[VT_FORMATS], fmt_vram[VT_FORMATS];
    u32 binds, binds_other;
    u32 promoted, evicted, pressure, nofit;
    u64 promoted_bytes;
    float cmdbuf; /* sum of citro3d's command buffer usage (fraction of its active half) */
} s_st;

static const char* const k_fmt[VT_FORMATS] = {"RGBA8", "RGB8", "RGBA5551", "RGB565", "RGBA4", "LA8", "HILO8",
                                              "L8",    "A8",   "LA4",      "L4",     "A4",    "ETC1", "ETC1A4"};

static void vt_init(void) {
    LightLock_Init(&s_lock);
    s_stats_every = (u32)plat_switch_int("vramstats", 0);
    s_bw_every = (u32)plat_switch_int("texbw", 0);
    s_table_want = plat_vtable_wanted();
    s_qtm_want = plat_switch_int("vtqtm", 1) != 0; /* temporary A/B (vis_brick): 0 = no QTM arena */
    int vram_on = plat_switch_int("vramtex", 0) != 0 || s_table_want; /* vramtable=1 implies the tier */
    int on = vram_on || s_qtm_want;
    s_vram_pool = vram_on;
    s_wide = s_table_want || s_qtm_want;
    if (on && plat_switch_int("vramfail", 0) == 1) {
        PLOG_W("vramtex: off with vramfail=1 (copy targets in linear memory cannot be told from textures)");
        on = 0;
    }
    s_vt_lend = plat_switch_int("vtlend", 1) != 0;
    s_verify_n = (u32)plat_switch_int("vtverify", 0);
    s_reserve = (u32)plat_switch_int("vramtexreserve", 512) << 10;
    s_cap = (u32)plat_switch_int("vramtexmax", 1024);
    if (s_cap > 1024) {
        s_cap = 1024; /* the stereo colour snapshot (2 MiB, written by the GPU) must never qualify */
    }
    s_cap <<= 10;
    s_rate = (u32)plat_switch_int("vramtexrate", s_wide ? 1024 : 256) << 10;
    s_max_copies = s_wide ? VT_MAX_COPIES : 4;
    s_budget = (u32)plat_switch_int("vramtexkb", 6144) << 10;
    s_policy = plat_place_policy();
    int mode = on ? 2 : (s_stats_every != 0 || s_bw_every != 0) ? 1 : 0;
    if (mode != 0) {
        s_ent = calloc(VT_SLOTS, sizeof(VtEnt));
        if (s_ent == NULL) {
            PLOG_W("vramtex: no memory for the table: off");
            mode = 0;
        }
    }
    if (mode == 2 && s_qtm_want) {
        void* qb = NULL;
        u32 qn = 0;
        if (plat_qtm_texpool(&qb, &qn)) {
            s_arena[VT_QARENA].base = qb;
            s_arena[VT_QARENA].size = qn;
            PLOG_I("vramtex: QTM pool %lu KB at %08lx (texqtm)", (unsigned long)(qn >> 10), (unsigned long)(uintptr_t)qb);
        } else {
            PLOG_W("vramtex: texqtm without a QTM pool (QTM not mapped or full): the tier is VRAM only");
        }
    }
    if (mode == 2) {
        if (s_vt_lend) {
            PLOG_I("vramtex: idle copy-target slots lend their VRAM to the tier after %u frames", VT_LEND_IDLE);
        } else {
            PLOG_I("vramtex: lending is off (vtlend=0)");
        }
        if (s_verify_n != 0) {
            PLOG_I("vramtex: vtverify=%lu: promoted textures are read back and compared with their linear copies",
                   (unsigned long)s_verify_n);
        }
        PLOG_I("vramtex: on, reserve %lu KB, textures up to %lu KB, %lu KB copied per frame at most",
               (unsigned long)(s_reserve >> 10), (unsigned long)(s_cap >> 10), (unsigned long)(s_rate >> 10));
    }
    __atomic_store_n(&s_mode, mode, __ATOMIC_RELEASE); /* publishes the table and the lock */
}

/* The game thread and the render thread both reach this first: exactly one runs vt_init, the other waits for it. */
static int vt_on_slow(void) {
    static int s_claimed;
    if (!__atomic_exchange_n(&s_claimed, 1, __ATOMIC_ACQ_REL)) {
        vt_init();
    }
    int m;
    while ((m = __atomic_load_n(&s_mode, __ATOMIC_ACQUIRE)) < 0) {
        svcSleepThread(1000);
    }
    return m;
}

static inline int vt_on(void) {
    int m = s_mode;
    if (__builtin_expect(m < 0, 0)) {
        return vt_on_slow();
    }
    return m;
}

static inline u32 vt_hash(const C3D_Tex* tex) { return (u32)(((uintptr_t)tex >> 3) * 2654435761u) >> 21; }

static VtEnt* vt_find(const C3D_Tex* tex) {
    for (u32 i = vt_hash(tex) & (VT_SLOTS - 1);; i = (i + 1) & (VT_SLOTS - 1)) {
        if (s_ent[i].tex == tex) {
            return &s_ent[i];
        }
        if (s_ent[i].tex == NULL) {
            return NULL;
        }
    }
}

static void vt_remove(VtEnt* e) {
    /* linear probing with backward-shift deletion */
    u32 i = (u32)(e - s_ent);
    for (u32 j = (i + 1) & (VT_SLOTS - 1); s_ent[j].tex != NULL; j = (j + 1) & (VT_SLOTS - 1)) {
        u32 home = vt_hash(s_ent[j].tex) & (VT_SLOTS - 1);
        if (((j - home) & (VT_SLOTS - 1)) >= ((j - i) & (VT_SLOTS - 1))) {
            s_ent[i] = s_ent[j];
            i = j;
        }
    }
    memset(&s_ent[i], 0, sizeof(VtEnt));
    s_count--;
}

/* The VRAM of an evicted or deleted texture: free once the frames that may still sample it have left the GPU. */
static int vt_zombie(const VtEnt* e) {
    if (s_zombies >= VT_ZOMBIES) {
        return 0;
    }
    VtZombie* z = &s_zombie[s_zombies++];
    z->arena = e->arena;
    z->off = (u32)((u8*)e->vram - s_arena[e->arena].base);
    z->size = e->bytes;
    z->frame = s_frame;
    z->seq = plat_gpu_submit_seq();
    return 1;
}

static void vt_rebind(C3D_Tex* tex) {
    for (int u = 0; u < 3; u++) {
        if (s_bound[u] == tex) {
            __real_C3D_TexBind(u, tex); /* marks the unit dirty: the next draw sends the new address */
        }
    }
}

/* Back to the linear copy. 0 when the zombie list is full (nothing changed). */
static int vt_evict(VtEnt* e) {
    if (!vt_zombie(e)) {
        return 0;
    }
    e->tex->data = e->lin;
    plat_tex_epoch_bump();
    e->vram = NULL;
    vt_rebind(e->tex);
    s_st.evicted++;
    return 1;
}

typedef struct {
    u32 off, end;
} VtSpan;

static int span_cmp(const void* a, const void* b) {
    u32 x = ((const VtSpan*)a)->off, y = ((const VtSpan*)b)->off;
    return x < y ? -1 : x > y;
}

/* First fit in an arena among the promoted textures and the zombies. */
static void* vt_alloc(u32 bytes, u8* arena_out) {
    static VtSpan spans[VT_SLOTS / 2 + VT_ZOMBIES];
    u32 need = (bytes + VT_ALIGN - 1) & ~(VT_ALIGN - 1);
    for (u32 a = 0; a < VT_ARENAS; a++) {
        if (s_arena[a].base == NULL || s_arena[a].release) {
            continue;
        }
        u32 n = 0;
        for (u32 i = 0; i < VT_SLOTS; i++) {
            if (s_ent[i].tex != NULL && s_ent[i].vram != NULL && s_ent[i].arena == a) {
                spans[n].off = (u32)((u8*)s_ent[i].vram - s_arena[a].base);
                spans[n].end = spans[n].off + ((s_ent[i].bytes + VT_ALIGN - 1) & ~(VT_ALIGN - 1));
                n++;
            }
        }
        for (u32 i = 0; i < s_zombies; i++) {
            if (s_zombie[i].arena == a) {
                spans[n].off = s_zombie[i].off;
                spans[n].end = spans[n].off + ((s_zombie[i].size + VT_ALIGN - 1) & ~(VT_ALIGN - 1));
                n++;
            }
        }
        qsort(spans, n, sizeof(VtSpan), span_cmp);
        u32 at = 0;
        for (u32 i = 0; i <= n; i++) {
            u32 limit = i < n ? spans[i].off : s_arena[a].size;
            if (limit >= at && limit - at >= need) {
                *arena_out = (u8)a;
                return s_arena[a].base + at;
            }
            if (i < n && spans[i].end > at) {
                at = spans[i].end;
            }
        }
    }
    return NULL;
}

/* In the QTM pool (the GPU samples it at VRAM speed, console 2026-12-02). */
static inline int vt_in_qtm(const VtEnt* e) { return e->vram != NULL && e->arena == VT_QARENA; }

static u32 vt_arena_used(u32 a) {
    u32 used = 0;
    for (u32 i = 0; i < VT_SLOTS; i++) {
        if (s_ent[i].tex != NULL && s_ent[i].vram != NULL && s_ent[i].arena == a) {
            used += s_ent[i].bytes;
        }
    }
    return used;
}

/* gpuplace: the tier's one block is the memplace placement. */
static void vt_make_arena_placed(void) {
    if (s_arena[0].base == NULL) {
        if (s_place < 0) {
            u32 free_now = vramSpaceFree();
            u32 left = free_now > s_reserve ? free_now - s_reserve : 0;
            if (left > s_budget) {
                left = s_budget;
            }
            /* one block: when it does not fit the largest free block (efbpack: 3.6 MB free in pieces of 2.1 MB and
             * less), it leaves the reserve in that block, so a copy target of up to the reserve still finds a piece */
            u32 big = plat_gpu_vram_largest_kb() << 10;
            if (left > big) {
                left = big > s_reserve ? big - s_reserve : 0;
            }
            left &= ~0xFFFFu;
            if (left >= 0x20000u) {
                s_place = plat_place_register("vram textures", left, VT_ALIGN, PLAT_PREFS(PLAT_TIER_VRAM),
                                              PLAT_PF_GPU_ONLY | PLAT_PF_GPU_READ);
            }
        } else {
            plat_place_retry(s_place);
        }
        void* base = NULL;
        size_t bytes = 0;
        if (s_place >= 0) {
            plat_place_info(s_place, NULL, &base, &bytes, NULL);
        }
        s_arena[0].base = base;
        s_arena[0].size = base != NULL ? (u32)bytes : 0;
    }
    s_arena[0].release = 0;
    s_arenas_made = 1;
    PLOG_I("vramtex: tier block %lu KB (memplace), %lu KB VRAM left for targets", (unsigned long)(s_arena[0].size >> 10),
           (unsigned long)(vramSpaceFree() >> 10));
}

/* One block per VRAM bank, as large as the reserve and the budget allow. */
/* vramtable: the arenas are the table's tier blocks, fixed for the whole run (never given back). */
static void vt_make_arenas_table(void) {
    for (int a = 0; a < VT_VARENAS; a++) {
        void* base = NULL;
        u32 bytes = 0;
        s_arena[a].release = 0;
        if (s_arena[a].base == NULL && plat_vtable_tier(a, &base, &bytes)) {
            s_arena[a].base = base;
            s_arena[a].size = bytes;
        }
    }
    s_arenas_made = 1;
}

static void vt_make_arenas(void) {
    if (!s_vram_pool) {
        s_arenas_made = 1; /* texqtm alone: the QTM pool is set at init, no VRAM arena */
        return;
    }
    if (plat_vtable_on()) {
        vt_make_arenas_table();
        return;
    }
    if (s_policy) {
        vt_make_arena_placed();
        return;
    }
    static const vramAllocPos k_bank[2] = {VRAM_ALLOC_B, VRAM_ALLOC_A};
    u32 free_now = vramSpaceFree();
    u32 left = free_now > s_reserve ? free_now - s_reserve : 0;
    if (left > s_budget) {
        left = s_budget;
    }
    for (u32 a = 0; a < 2; a++) {
        s_arena[a].release = 0;
        if (s_arena[a].base != NULL) {
            continue;
        }
        for (u32 size = left & ~0xFFFFu; size >= 0x20000u; size -= 0x10000u) {
            void* p = vramAllocAt(size, k_bank[a]);
            if (p != NULL) {
                s_arena[a].base = p;
                s_arena[a].size = size;
                left -= size;
                break;
            }
        }
    }
    s_arenas_made = 1;
    PLOG_I("vramtex: VRAM %lu KB free before, tier blocks %lu + %lu KB, %lu KB left for targets",
           (unsigned long)(free_now >> 10), (unsigned long)(s_arena[0].size >> 10), (unsigned long)(s_arena[1].size >> 10),
           (unsigned long)(vramSpaceFree() >> 10));
}

static void vt_zombies_reap(void) {
    u32 n = 0;
    u32 done = s_policy ? plat_gpu_done_seq() : 0;
    for (u32 i = 0; i < s_zombies; i++) {
        int busy = s_policy ? (s32)(done - s_zombie[i].seq) < 0 : s_frame - s_zombie[i].frame < VT_FREE_DELAY;
        if (busy) {
            s_zombie[n++] = s_zombie[i];
        }
    }
    s_zombies = n;
    for (u32 a = 0; a < VT_ARENAS; a++) {
        if (s_arena[a].base == NULL || !s_arena[a].release) {
            continue;
        }
        int busy = vt_arena_used(a) != 0;
        for (u32 i = 0; i < s_zombies; i++) {
            busy |= s_zombie[i].arena == a;
        }
        if (!busy && (plat_vtable_on() || a == VT_QARENA)) {
            s_arena[a].release = 0; /* the table's block stays; it is usable again */
        } else if (!busy) {
            if (s_policy) {
                plat_place_release(s_place);
            } else {
                vramFree(s_arena[a].base);
            }
            memset(&s_arena[a], 0, sizeof(s_arena[a]));
            s_arenas_made = 0;
        }
    }
}

static u32 vt_tier_bytes(void) {
    u32 n = 0;
    for (u32 a = 0; a < VT_VARENAS; a++) {
        n += s_arena[a].size;
    }
    for (u32 a = VT_LENT0; a < VT_ARENAS; a++) {
        n += s_arena[a].size;
    }
    return n;
}

static void vt_bw_line(void) {
    u32 f = s_bw.frames ? s_bw.frames : 1;
    u64 sb = s_bw.bytes_lin + s_bw.bytes_vram + s_bw.bytes_qtm;
    PLOG_I("texbw: frame %lu: per frame %lu binds (%lu of mipped textures), sampled %lu KB (linear %lu, VRAM %lu, QTM %lu; mipped %lu), "
           "%lu K texels; distinct bound %lu KB (linear %lu, VRAM %lu, QTM %lu)",
           (unsigned long)s_frame, (unsigned long)(s_bw.binds / f), (unsigned long)(s_bw.binds_mip / f),
           (unsigned long)(sb / f >> 10), (unsigned long)(s_bw.bytes_lin / f >> 10), (unsigned long)(s_bw.bytes_vram / f >> 10),
           (unsigned long)(s_bw.bytes_qtm / f >> 10), (unsigned long)(s_bw.mipbytes / f >> 10),
           (unsigned long)(s_bw.texels / f >> 10),
           (unsigned long)((s_bw.dist_lin + s_bw.dist_vram + s_bw.dist_qtm) / f >> 10),
           (unsigned long)(s_bw.dist_lin / f >> 10), (unsigned long)(s_bw.dist_vram / f >> 10),
           (unsigned long)(s_bw.dist_qtm / f >> 10));
    char line[320];
    int n = 0;
    for (int k = 0; k < VT_FORMATS && n < (int)sizeof(line) - 56; k++) {
        if (s_bw.fmt_texels[k] != 0) {
            n += snprintf(line + n, sizeof(line) - (size_t)n, " %s %luKB/%luKtexel(%lu.%02lu B/t)", k_fmt[k],
                          (unsigned long)(s_bw.fmt_bytes[k] / f >> 10), (unsigned long)(s_bw.fmt_texels[k] / f >> 10),
                          (unsigned long)(s_bw.fmt_bytes[k] / s_bw.fmt_texels[k]),
                          (unsigned long)(s_bw.fmt_bytes[k] * 100 / s_bw.fmt_texels[k] % 100));
        }
    }
    PLOG_I("texbw:   by format (sampled per frame):%s", n ? line : " none");
    for (int r = 0; r < 5; r++) {
        VtEnt* best = NULL;
        for (u32 i = 0; i < VT_SLOTS; i++) {
            VtEnt* e = &s_ent[i];
            if (e->tex != NULL && e->bw != 0 && (best == NULL || e->bw > best->bw)) {
                best = e;
            }
        }
        if (best == NULL) {
            break;
        }
        PLOG_I("texbw:   top %d: %ux%u %s %s levels %u: %lu KB a frame sampled", r + 1, (unsigned)best->tex->width,
               (unsigned)best->tex->height, k_fmt[best->tex->fmt < VT_FORMATS ? best->tex->fmt : 0],
               vt_in_qtm(best) ? "QTM" : best->vram != NULL ? "VRAM" : "linear", (unsigned)best->tex->maxLevel, (unsigned long)(best->bw / f >> 10));
        best->bw = 0;
    }
    for (u32 i = 0; i < VT_SLOTS; i++) {
        s_ent[i].bw = 0;
    }
    memset(&s_bw, 0, sizeof(s_bw));
}

static void vt_stats_line(void) {
    u32 f = s_st.frames ? s_st.frames : 1;
    u32 live = 0, live_vram = 0, live_qtm = 0;
    u64 live_bytes = 0, live_vram_bytes = 0, live_qtm_bytes = 0, live_fmt[VT_FORMATS] = {0};
    for (u32 i = 0; i < VT_SLOTS; i++) {
        const VtEnt* e = &s_ent[i];
        if (e->tex == NULL) {
            continue;
        }
        live++;
        live_bytes += e->bytes;
        live_fmt[e->tex->fmt < VT_FORMATS ? e->tex->fmt : 0] += e->bytes;
        if (vt_in_qtm(e)) {
            live_qtm++;
            live_qtm_bytes += e->bytes;
        } else if (e->vram != NULL) {
            live_vram++;
            live_vram_bytes += e->bytes;
        }
    }
    /* the tier in one line: where the live textures are and where the bound bytes came from */
    {
        u32 pool_v = vt_tier_bytes();
        u32 lin_n = live - live_vram - live_qtm;
        u64 lin_b = live_bytes - live_vram_bytes - live_qtm_bytes;
        PLOG_I("textier: frame %lu: live VRAM %lu tex %lu KB (of %lu), QTM %lu tex %lu KB (of %lu), linear %lu tex %lu KB; "
               "bound per frame VRAM %lu KB, QTM %lu KB, linear %lu KB; promoted %lu (%lu KB), evicted %lu, no room %lu; lent slots %lu KB (lent %lu times, taken back %lu)",
               (unsigned long)s_frame, (unsigned long)live_vram, (unsigned long)(live_vram_bytes >> 10),
               (unsigned long)(pool_v >> 10), (unsigned long)live_qtm, (unsigned long)(live_qtm_bytes >> 10),
               (unsigned long)(s_arena[VT_QARENA].size >> 10), (unsigned long)lin_n, (unsigned long)(lin_b >> 10),
               (unsigned long)(s_st.bytes_vram / f >> 10), (unsigned long)(s_st.bytes_qtm / f >> 10),
               (unsigned long)(s_st.bytes_lin / f >> 10), (unsigned long)s_st.promoted,
               (unsigned long)(s_st.promoted_bytes >> 10), (unsigned long)s_st.evicted, (unsigned long)s_st.nofit,
               (unsigned long)((s_arena[VT_LENT0].size + s_arena[VT_LENT0 + 1].size) >> 10), (unsigned long)s_lent_n,
               (unsigned long)s_taken_n);
    }
    PLOG_I("vramstats: frame %lu: per frame %lu textures bound from linear (%lu KB), %lu from VRAM (%lu KB), %lu binds "
           "(+%lu of targets); live %lu textures %lu KB, %lu of them in VRAM (%lu KB of %lu KB); "
           "promoted %lu (%lu KB), evicted %lu, target pressure %lu, no room %lu; VRAM free %lu KB",
           (unsigned long)s_frame, (unsigned long)(s_st.tex_lin / f), (unsigned long)(s_st.bytes_lin / f >> 10),
           (unsigned long)(s_st.tex_vram / f), (unsigned long)(s_st.bytes_vram / f >> 10), (unsigned long)(s_st.binds / f),
           (unsigned long)(s_st.binds_other / f), (unsigned long)live, (unsigned long)(live_bytes >> 10),
           (unsigned long)live_vram, (unsigned long)(live_vram_bytes >> 10),
           (unsigned long)(vt_tier_bytes() >> 10), (unsigned long)s_st.promoted,
           (unsigned long)(s_st.promoted_bytes >> 10), (unsigned long)s_st.evicted, (unsigned long)s_st.pressure,
           (unsigned long)s_st.nofit, (unsigned long)(vramSpaceFree() >> 10));
    char line[320];
    int n = 0;
    for (int k = 0; k < VT_FORMATS && n < (int)sizeof(line) - 48; k++) {
        if (live_fmt[k] != 0 || s_st.fmt_lin[k] != 0 || s_st.fmt_vram[k] != 0) {
            n += snprintf(line + n, sizeof(line) - (size_t)n, " %s %lu/%lu", k_fmt[k],
                          (unsigned long)((s_st.fmt_lin[k] + s_st.fmt_vram[k]) / f >> 10), (unsigned long)(live_fmt[k] >> 10));
        }
    }
    PLOG_I("vramstats:   KB by format (bound per frame/live):%s; command buffer %lu/1000 of its half per record",
           n ? line : " none", (unsigned long)(s_st.cmdbuf * 1000.0f / (float)f));
    {
        u32 vn, vb, ln, lb;
        plat_gpu_ct_live(&vn, &vb, &ln, &lb);
        PLOG_I("vramstats:   copy targets live: %lu in VRAM (%lu KB), %lu in linear (%lu KB)", (unsigned long)vn,
               (unsigned long)(vb >> 10), (unsigned long)ln, (unsigned long)(lb >> 10));
        if (plat_vtable_on()) {
            char cts[200];
            plat_vtable_ct_stats(cts, sizeof(cts));
            PLOG_I("vramstats:   %s", cts);
        }
    }
    memset(&s_st, 0, sizeof(s_st));
}

/* ---- The four entry points (what direct calls from a renderer would use) ---- */

/* A texture was created in linear memory and filled. */
static void vt_add(C3D_Tex* tex) {
    if (tex->data == NULL || s_count >= VT_SLOTS / 2) {
        return;
    }
    u32 i = vt_hash(tex) & (VT_SLOTS - 1);
    while (s_ent[i].tex != NULL) {
        i = (i + 1) & (VT_SLOTS - 1);
    }
    VtEnt* e = &s_ent[i];
    memset(e, 0, sizeof(*e));
    e->tex = tex;
    e->lin = tex->data;
    e->bytes = C3D_TexCalcTotalSize(tex->size, tex->maxLevel);
    e->born = e->last_frame = s_frame;
    s_count++;
}

/* A texture is about to be deleted: its data pointer is the linear one again. */
static void vt_forget(C3D_Tex* tex, int restore) {
    VtEnt* e = vt_find(tex);
    if (e == NULL) {
        return;
    }
    if (e->vram != NULL) {
        if (!vt_zombie(e)) {
            /* no room to remember the block: it stays allocated until the arena is released */
            s_arena[e->arena].release = 1;
            s_pressure = e->arena != VT_QARENA; /* a full QTM block waits until the pool is empty; no VRAM pressure */
        }
        if (restore) {
            tex->data = e->lin;
            plat_tex_epoch_bump();
        }
    }
    for (int u = 0; u < 3; u++) {
        if (s_bound[u] == tex) {
            s_bound[u] = NULL;
        }
    }
    vt_remove(e);
}

/* A texture is bound to a unit for the draws that follow. */
static void vt_use(int unit, C3D_Tex* tex) {
    if (unit >= 0 && unit < 3) {
        s_bound[unit] = tex;
    }
    VtEnt* e = vt_find(tex);
    if (e == NULL) {
        s_st.binds_other++;
        return;
    }
    s_st.binds++;
    if (s_bw_every != 0) {
        u32 bk = tex->fmt < VT_FORMATS ? tex->fmt : 0;
        u64 sb = tex->size;
        s_bw.binds++;
        s_bw.texels += (u64)tex->width * tex->height;
        s_bw.fmt_bytes[bk] += sb;
        s_bw.fmt_texels[bk] += (u64)tex->width * tex->height;
        if (vt_in_qtm(e)) {
            s_bw.bytes_qtm += sb;
        } else if (e->vram != NULL) {
            s_bw.bytes_vram += sb;
        } else {
            s_bw.bytes_lin += sb;
        }
        if (tex->maxLevel != 0) {
            s_bw.binds_mip++;
            s_bw.mipbytes += sb;
        }
        e->bw += sb;
    }
    if (e->frame_binds != 0xFFFF) {
        e->frame_binds++;
    }
    if (e->last_frame != s_frame || e->frames_used == 0) {
        e->last_frame = s_frame;
        if (e->frames_used != 0xFFFF) {
            e->frames_used++;
        }
        u32 k = tex->fmt < VT_FORMATS ? tex->fmt : 0;
        if (s_bw_every != 0) {
            if (vt_in_qtm(e)) {
                s_bw.dist_qtm += e->bytes;
            } else if (e->vram != NULL) {
                s_bw.dist_vram += e->bytes;
            } else {
                s_bw.dist_lin += e->bytes;
            }
        }
        if (vt_in_qtm(e)) {
            s_st.tex_qtm++;
            s_st.bytes_qtm += e->bytes;
            s_st.fmt_vram[k] += e->bytes;
        } else if (e->vram != NULL) {
            s_st.tex_vram++;
            s_st.bytes_vram += e->bytes;
            s_st.fmt_vram[k] += e->bytes;
        } else {
            s_st.tex_lin++;
            s_st.bytes_lin += e->bytes;
            s_st.fmt_lin[k] += e->bytes;
        }
    }
}

/* Rank of a candidate. Default: binds per frame. vramtable: bytes sampled per frame (binds x texture size). */
static inline u64 vt_score(const VtEnt* e) { return s_wide ? (u64)e->heat * e->bytes : e->heat; }

/* Lent slots: back to the linear copies for every texture in lent arena a, and the arena is gone (s_lock held). The
 * caller has waited for the GPU before (plat_gpu_sync) and waits again after: no list in flight names this memory. */
static void vt_arena_drop(u32 a) {
    u32 n = 0;
    for (u32 i = 0; i < VT_SLOTS; i++) {
        VtEnt* e = &s_ent[i];
        if (e->tex != NULL && e->vram != NULL && e->arena == a) {
            e->tex->data = e->lin;
            e->vram = NULL;
            vt_rebind(e->tex);
            n++;
        }
    }
    u32 z = 0;
    for (u32 i = 0; i < s_zombies; i++) {
        if (s_zombie[i].arena != a) {
            s_zombie[z++] = s_zombie[i];
        }
    }
    s_zombies = z;
    memset(&s_arena[a], 0, sizeof(s_arena[a]));
    plat_tex_epoch_bump(); /* the blocks that name the old address are encoded again before they go out */
    s_st.evicted += n;
    s_taken_n++;
}

/* A copy target needs the lent slot at base (memplace.c, game thread): its textures go back to linear. 1 always. */
int plat_vt_slot_reclaim(const void* base) {
    if (vt_on() != 2) {
        return 1;
    }
    plat_gpu_sync(); /* everything submitted so far is done on the GPU: it no longer samples the slot */
    LightLock_Lock(&s_lock);
    for (u32 k = 0; k < VT_NLENT; k++) {
        if (s_arena[VT_LENT0 + k].base == base) {
            vt_arena_drop(VT_LENT0 + k);
            s_lend_idle[k] = 0;
        }
    }
    LightLock_Unlock(&s_lock);
    plat_gpu_sync(); /* a record that was already on its way with the old address is done before the target is written */
    return 1;
}

/* The table's tier blocks changed (memplace.c plat_vtable_build after a resolution change: the EFB's rows grew or shrank
 * and the rest of its zones with them). Every arena the table no longer has as it was gives its textures back to their
 * linear copies (the take-back sequence of plat_vt_slot_reclaim: the caller waited for the GPU before and waits after),
 * and the arenas are made again from the table at the next promotion. The lent arenas (copy-target slots) are not
 * touched: the copy-target region is built once and a resolution change moves only the EFB rows. Game thread or recording thread, GPU idle. */
void plat_vt_tier_changed(void) {
    if (vt_on() != 2) {
        return;
    }
    LightLock_Lock(&s_lock);
    u32 n = 0;
    for (u32 a = 0; a < VT_VARENAS; a++) {
        void* base = NULL;
        u32 bytes = 0;
        if (!plat_vtable_tier((int)a, &base, &bytes)) {
            base = NULL;
            bytes = 0;
        }
        if (s_arena[a].base != NULL && (s_arena[a].base != (u8*)base || s_arena[a].size != bytes)) {
            vt_arena_drop(a);
            n++;
        }
    }
    s_arenas_made = 0;
    LightLock_Unlock(&s_lock);
    PLOG_I("vramtex: the table's tier blocks changed: %lu arenas given back (textures to their linear copies)", (unsigned long)n);
}

/* Lending (render thread, in vt_frame): a big slot with no live copy target for VT_LEND_IDLE frames becomes an arena. */
static void vt_lend_step(void) {
    for (u32 k = 0; k < VT_NLENT; k++) {
        if (s_arena[VT_LENT0 + k].base != NULL) {
            continue;
        }
        if (plat_vtable_lend_state((int)k) != 1) {
            s_lend_idle[k] = 0;
            continue;
        }
        if (++s_lend_idle[k] < VT_LEND_IDLE) {
            continue;
        }
        void* base = NULL;
        u32 bytes = 0;
        if (plat_vtable_lend((int)k, &base, &bytes)) {
            s_arena[VT_LENT0 + k].base = base;
            s_arena[VT_LENT0 + k].size = bytes;
            s_arena[VT_LENT0 + k].release = 0;
            s_lent_n++;
            PLOG_I("vramtex: copy-target slot %u lent to the tier: %lu KB at %p", (unsigned)k, (unsigned long)(bytes >> 10), base);
        }
    }
}

/* The GX raw copy moves whole 16-byte units, in lines of `width` bytes (at most 0x8000 here: the width field has 16
 * bits of 16-byte units). A texture's byte count (all mip levels) is not always a multiple of 16, and the old width
 * (bytes & 0xFFFF) did not always divide it, so the last line was short. The size is rounded up to 16 (the tier's
 * blocks are 0x80-aligned and linear data is allocated in 0x80 steps, so the extra bytes are inside both) and the width
 * is the largest power of two, at most 0x8000, that divides it. */
static inline u32 vt_copy_bytes(u32 bytes) { return (bytes + 15u) & ~15u; }
static inline u32 vt_copy_width(u32 cbytes) {
    u32 w = cbytes & (0u - cbytes);
    return w > 0x8000u ? 0x8000u : w;
}

/* vtverify: the VRAM copy of promoted textures against their linear copies (render thread, s_lock held, in the tier's
 * frame step). The copy is read back by the same raw GX copy that promoted it (queue order: after the record just
 * queued), then compared. QTM copies are CPU memory and compared in place. A difference is logged with where the
 * texture is (arena kind, offset), which tells an overwritten slot from a bad copy. */
static void vt_verify_step(void) {
    if (s_verify_buf == NULL) {
        s_verify_buf = linearAlloc(VT_COPY_MAX + 16u);
        if (s_verify_buf == NULL) {
            PLOG_W("vtverify: no linear memory for the read-back buffer: off");
            s_verify_n = 0;
            return;
        }
    }
    u32 done = 0;
    for (u32 n = 0, i = s_verify_cur; n < VT_SLOTS && done < s_verify_n; n++) {
        i = (i + 1) & (VT_SLOTS - 1);
        VtEnt* e = &s_ent[i];
        if (e->tex == NULL || e->vram == NULL || e->bytes > VT_COPY_MAX || s_frame - e->promoted_at < 4u) {
            continue;
        }
        s_verify_cur = i;
        done++;
        const u8* got = (const u8*)e->vram;
        u32 cbytes = vt_copy_bytes(e->bytes);
        if (e->arena != VT_QARENA) {
            u32 width = vt_copy_width(cbytes);
            GSPGPU_InvalidateDataCache(s_verify_buf, cbytes);
            if (!plat_gpu_xfer_sync(1, (u32*)e->vram, GX_BUFFER_DIM(width, 0), (u32*)s_verify_buf, GX_BUFFER_DIM(width, 0),
                                    cbytes, 8)) {
                return;
            }
            GSPGPU_InvalidateDataCache(s_verify_buf, cbytes);
            got = s_verify_buf;
        }
        u32 first = 0xFFFFFFFFu, diff = 0;
        const u8* want = (const u8*)e->lin;
        for (u32 b = 0; b < e->bytes; b++) {
            if (got[b] != want[b]) {
                diff++;
                if (first == 0xFFFFFFFFu) {
                    first = b;
                }
            }
        }
        if (diff != 0) {
            s_verify_bad++;
            if (s_verify_bad <= 40) {
                PLOG_W("vtverify: MISMATCH %ux%u fmt %s levels %u, %lu bytes, %s arena %u at +%lu, promoted %lu frames ago: "
                       "%lu bytes differ, first at %lu (VRAM %02x%02x%02x%02x, linear %02x%02x%02x%02x)",
                       (unsigned)e->tex->width, (unsigned)e->tex->height, k_fmt[e->tex->fmt < VT_FORMATS ? e->tex->fmt : 0],
                       (unsigned)e->tex->maxLevel, (unsigned long)e->bytes,
                       e->arena >= VT_LENT0 ? "LENT" : e->arena == VT_QARENA ? "QTM" : "tier", (unsigned)e->arena,
                       (unsigned long)((u8*)e->vram - s_arena[e->arena].base), (unsigned long)(s_frame - e->promoted_at),
                       (unsigned long)diff, (unsigned long)first, got[first], got[first + 1], got[first + 2], got[first + 3],
                       want[first], want[first + 1], want[first + 2], want[first + 3]);
            }
        }
    }
    if (s_frame % 300u == 0) {
        PLOG_I("vtverify: frame %lu: %lu mismatches so far", (unsigned long)s_frame, (unsigned long)s_verify_bad);
    }
}

/* A frame was queued to the GPU (render thread, outside a frame). */
static void vt_frame(void) {
    u32 done = s_frame; /* the frame the binds since the last call belong to */
    s_frame++;
    s_st.frames++;
    vt_zombies_reap();
    if (s_mode == 2 && s_arenas_made && s_vt_lend) {
        vt_lend_step();
    }
    if (s_mode == 2 && s_verify_n != 0) {
        vt_verify_step();
    }
    if (s_pressure) {
        s_pressure = 0;
        s_st.pressure++;
        u32 n = 0;
        for (u32 i = 0; i < VT_SLOTS; i++) {
            if (s_ent[i].tex != NULL && s_ent[i].vram != NULL && s_ent[i].arena != VT_QARENA && vt_evict(&s_ent[i])) {
                n++;
            }
        }
        for (u32 a = 0; a < VT_VARENAS; a++) { /* the QTM pool is not VRAM: it stays */
            s_arena[a].release = s_arena[a].base != NULL;
        }
        s_pause_until = s_frame + VT_PAUSE;
        PLOG_W("vramtex: a VRAM allocation of the renderer failed: %lu textures back to linear, VRAM released, "
               "tier paused for %u frames",
               (unsigned long)n, VT_PAUSE);
    }
    /* smooth the per-frame bind counts; find the candidates of the frame just queued */
    VtEnt* best[VT_MAX_COPIES] = {0};
    for (u32 i = 0; i < VT_SLOTS; i++) {
        VtEnt* e = &s_ent[i];
        if (e->tex == NULL) {
            continue;
        }
        e->heat = e->heat - (e->heat >> 3) + ((u32)e->frame_binds << 5);
        e->frame_binds = 0;
        if (s_mode != 2 || e->vram != NULL || e->bytes > s_cap || e->bytes < 16) {
            continue;
        }
        if (s_wide) {
            /* vramtable or texqtm: bound in the last 60 frames, bound in at least 2 of them, a few frames old */
            if (done - e->last_frame >= VT_RECENT || done - e->born < 8 || e->frames_used < 2) {
                continue;
            }
        } else if (e->last_frame != done || done - e->born < VT_MIN_AGE || e->frames_used < VT_MIN_FRAMES) {
            continue;
        }
        VtEnt* c = e;
        for (u32 k = 0; k < s_max_copies; k++) {
            if (best[k] == NULL || vt_score(c) > vt_score(best[k])) {
                VtEnt* t = best[k];
                best[k] = c;
                c = t;
                if (c == NULL) {
                    break;
                }
            }
        }
    }
    /* no GPU copies while the application does not hold the GPU (suspended, sleeping) */
    if (s_mode == 2 && best[0] != NULL && (s32)(s_frame - s_pause_until) >= 0 && gspHasGpuRight()) {
        if (!s_arenas_made) {
            vt_make_arenas();
        }
        u32 copied = 0, qcopied = 0;
        for (u32 k = 0; k < s_max_copies && best[k] != NULL; k++) {
            VtEnt* e = best[k];
            if (copied + e->bytes > s_rate && copied != 0) {
                continue;
            }
            u8 arena = 0;
            void* v = vt_alloc(e->bytes, &arena);
            if (v == NULL) {
                s_st.nofit++;
                /* make room from textures that went cold; their VRAM is free VT_FREE_DELAY frames from now */
                for (u32 i = 0; i < VT_SLOTS; i++) {
                    if (s_ent[i].tex != NULL && s_ent[i].vram != NULL && done - s_ent[i].last_frame >= VT_COLD) {
                        vt_evict(&s_ent[i]);
                    }
                }
                continue;
            }
            if (arena == VT_QARENA) {
                /* QTM is CPU-writable: copy, then flush so the GPU reads the new data (as the qtmbench did) */
                if (qcopied + e->bytes > VT_QTM_COPY && qcopied != 0) {
                    continue;
                }
                memcpy(v, e->lin, e->bytes);
                /* clean on THIS core first: a cache operation by address acts on the L1 of the core that runs it, and
                 * the GSP service runs the flush on another core, so lines still dirty here would stay out of memory */
                plat_gpu_clean(v, e->bytes);
                GSPGPU_FlushDataCache(v, e->bytes);
                qcopied += e->bytes;
            } else {
                /* raw copy, contiguous (gap 0); the linear data was flushed when it was filled */
                u32 cbytes = vt_copy_bytes(e->bytes);
                u32 width = vt_copy_width(cbytes);
                if (!plat_gpu_xfer_sync(1, (u32*)e->lin, GX_BUFFER_DIM(width, 0), (u32*)v, GX_BUFFER_DIM(width, 0), cbytes,
                                        8)) {
                    break; /* a GPU reset came first: nothing was committed, try again later */
                }
                copied += e->bytes;
            }
            e->vram = v;
            e->arena = arena;
            e->promoted_at = s_frame;
            e->tex->data = v;
            plat_tex_epoch_bump();
            vt_rebind(e->tex);
            s_st.promoted++;
            s_st.promoted_bytes += e->bytes;
        }
    }
    s_bw.frames++;
    if (s_stats_every != 0 && s_frame % s_stats_every == 0) {
        vt_stats_line();
    }
    if (s_bw_every != 0 && s_frame % s_bw_every == 0) {
        vt_bw_line();
    }
}

/* ---- citro3d hooks (linker --wrap) ---- */

bool __wrap_C3D_TexInitWithParams(C3D_Tex* tex, C3D_TexCube* cube, C3D_TexInitParams p) {
    if (vt_on() == 0) {
        return __real_C3D_TexInitWithParams(tex, cube, p);
    }
    LightLock_Lock(&s_lock);
    vt_forget(tex, 0); /* a slot reused without a delete: its old data pointer is gone already */
    LightLock_Unlock(&s_lock);
    bool ok = __real_C3D_TexInitWithParams(tex, cube, p);
    LightLock_Lock(&s_lock);
    if (p.onVram) {
        s_vram_failed = ok ? NULL : tex;
        if (!ok && !plat_vtable_on() && (s_arena[0].base != NULL || s_arena[1].base != NULL)) {
            s_pressure = 1; /* the caller falls back this once; the next frame gives the VRAM back */
        }
    } else {
        if (ok && cube == NULL && p.type == GPU_TEX_2D && s_vram_failed != tex) {
            vt_add(tex);
        }
        s_vram_failed = NULL; /* else: a copy target in linear memory, which the GPU writes */
    }
    LightLock_Unlock(&s_lock);
    return ok;
}

void __wrap_C3D_TexBind(int unitId, C3D_Tex* tex) {
    if (vt_on() != 0 && tex != NULL) {
        LightLock_Lock(&s_lock);
        vt_use(unitId, tex);
        LightLock_Unlock(&s_lock);
    }
    __real_C3D_TexBind(unitId, tex);
}

/* (gpu.c oh_tex_prepare): a draw whose texture block is encoded as register words (the SP path) never calls
 * C3D_TexBind, so the tier saw no binds and promoted nothing; this counts the draw's texture as a bind. */
void plat_vt_note_use(const void* tex) {
    if (vt_on() == 2 && tex != NULL) {
        LightLock_Lock(&s_lock);
        vt_use(-1, (C3D_Tex*)tex);
        LightLock_Unlock(&s_lock);
    }
}

void __wrap_C3D_TexDelete(C3D_Tex* tex) {
    if (vt_on() != 0) {
        LightLock_Lock(&s_lock);
        vt_forget(tex, 1);
        LightLock_Unlock(&s_lock);
    }
    __real_C3D_TexDelete(tex);
}

void __wrap_C3D_FrameEnd(u8 flags) {
    __real_C3D_FrameEnd(flags);
    if (vt_on() != 0) {
        LightLock_Lock(&s_lock);
        s_st.cmdbuf += C3D_GetCmdBufUsage();
        vt_frame();
        LightLock_Unlock(&s_lock);
    }
}

/* vramtable: the renderer made this copy target without VRAM (no free slot): linear memory, but not a texture. */
void plat_vt_note_target(const void* tex) {
    if (vt_on() == 0) {
        return;
    }
    LightLock_Lock(&s_lock);
    s_vram_failed = (C3D_Tex*)tex;
    LightLock_Unlock(&s_lock);
}

/* gpu.c: a native record (gxsubmit) was queued to the GPU. Those frames never reach C3D_FrameEnd, so without this the
 * tier saw no frame step after the first native frame: no census line, no promotion, no eviction. The full frame step
 * (census, heat smoothing, zombie reaping, promotion, eviction, lending) runs for every native record. */
/* Bytes of live textures in the QTM pool now (the stats overlay; an unlocked scan, a display value only). */
u32 plat_vt_qtm_live_bytes(void) {
    u32 n = 0;
    for (u32 i = 0; i < VT_SLOTS; i++) {
        const VtEnt* e = &s_ent[i];
        if (e->tex != NULL && vt_in_qtm(e)) {
            n += e->bytes;
        }
    }
    return n;
}

void plat_vt_frame_native(void) {
    if (vt_on() != 0) {
        LightLock_Lock(&s_lock);
        vt_frame();
        LightLock_Unlock(&s_lock);
    }
}
