/* Memory placement: named buffer regions packed into memory tiers.
 *
 * Tiers: QTM (the New 3DS extra RAM), LINEAR (linear heap) and HEAP (cached
 * FCRAM). A placement is registered with plat_place_register (name, size,
 * alignment, ordered tier preferences, who-touches-it flags); the platform
 * packs the registrations by priority at boot. API and rules: plat.h.
 *
 * The CIA's ExHeader maps the extra RAM ("QTM RAM") at 0x1E800000
 * (port3ds/rsf/ttyd.rsf). The application part is the first 2 MiB; the
 * rest (0x1EA00000 on) belongs to the system qtm service and the kernel,
 * and writing there crashed the qtm sysmodule. It holds state
 * that several cores touch every frame, keeping that traffic off the FCRAM
 * bus the GPU and DSP use. Whether the GPU can reach it is unverified on
 * hardware (Azahar's GPU cannot, see docs/PORT_3DS_TESTING.md), so a placement
 * the GPU touches only goes to QTM with the switch qtmgpu; the DSP never
 * does. When the mapping is absent (a 3dsx) QTM is not a candidate, the next
 * tier of each placement is used: behaviour is the same, only speed differs,
 * and the fallback is reported in the log and on the HUD.
 *
 * The platform's own placements are registered in plat_memplace_init
 * (they keep their PLAT_PLACE_* ids as handles, for log.c and gpu.c). A game
 * registers its own from a manifest function given to
 * plat_place_set_manifest, which runs before packing.
 *
 * Switch texqtm=1 (default 0): what the placements leave of the QTM becomes the texture tier's second pool
 * (plat_qtm_texpool, vramtex.c): the GPU samples hot textures from QTM as fast as from VRAM (console 2026-12-02).
 * place=gx_record:heap gives the pool the gx record's 1 MiB too. It implies qtmgpu.
 *
 * Switch gpuplace=1 (default 0; 0 is the behaviour before it): the tier
 * policy from the console measurements of 2026-11-30
 * (docs/console_pulls/20261130_qtmbench/README.md). GPU reads from linear
 * FCRAM slow the CPU 1.3-1.9x, GPU reads from QTM or VRAM 1.01x, and the
 * PICA reads QTM correctly, so:
 *   - qtmgpu is implied; the platform's GPU-read, CPU-written per-frame data
 *     (gx index, the gx frame list) ranks QTM > LINEAR;
 *   - every placement without a GPU flag packs after every GPU placement
 *     (priority + PRIO_CPU_ONLY), so CPU-only data never takes QTM from GPU
 *     data; the unused reservations (gx state, audio state) and the log move
 *     to HEAP; the gx record takes QTM only when room is left;
 *   - placements registered after boot can be budgeted up front: a manifest
 *     reserves them by name (plat_place_reserve) and the late
 *     plat_place_register of the same name adopts the reservation;
 *   - VRAM is a tier for PLAT_PF_GPU_ONLY placements (the CPU cannot write
 *     VRAM in the CIA: ExHeader mapping read-only, PTE AP=2). It opens with
 *     plat_memplace_vram_open(budget) once the renderer has its fixed
 *     targets; a VRAM placement can be given back (plat_place_release) and
 *     placed again (plat_place_retry);
 *   - no tier left is never fatal: the last resort is LINEAR (a GPU flag) or
 *     HEAP, and every placement that did not get its first tier counts as a
 *     fallback of its class (plat_memplace_report).
 */
#include <ctype.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat_internal.h"

#define QTM_VADDR 0x1E800000u
#define PRIO_CPU_ONLY 1000 /* gpuplace: CPU-only placements pack after every GPU placement */
#define QTM_BYTES 0x00200000u /* application part only */
#define MAX_PLACE 32
#define MAX_FORCE 16
#define MAX_PREFS 4

typedef struct {
    const char* name;
    u32 budget;
    u32 align;
    u32 used;
    u32 flags;
    int prio;
    u8 prefs[MAX_PREFS + 1];
    int tier; /* PLAT_TIER_*, -1 not placed yet */
    int forced;
    int reserved; /* registered by plat_place_reserve, not adopted by its owner yet */
    int fallback; /* placed in a tier after its first (or by the last resort) */
    u8* base;
} Placement;

typedef struct {
    char name[40];
    int tier;
} Force;

static Placement s_table[MAX_PLACE];
static int s_count;
static Force s_force[MAX_FORCE];
static int s_force_count;
static void (*s_manifest)(void);
static int s_qtm;
static int s_qtmgpu;
static int s_packed;
static u32 s_qtm_next; /* offset of the next free QTM byte */
static int s_texqtm;   /* switch texqtm: what the placements leave of the QTM is the texture tier's pool */
static u8* s_qtmtex_base;
static u32 s_qtmtex_bytes;
static int s_policy;   /* switch gpuplace */
static int s_vram_open;
static u32 s_vram_budget, s_vram_used;

static const char* const k_tier_name[PLAT_TIER_COUNT] = {"QTM", "LINEAR", "HEAP", "VRAM"};

int plat_place_policy(void) { return s_policy; }

int plat_qtm_available(void) { return s_qtm; }

/* texqtm: the QTM pool of the texture tier (vramtex.c). 0 when the switch is off or no QTM is left. */
int plat_qtm_texpool(void** base, uint32_t* bytes) {
    if (s_qtmtex_base == NULL) {
        return 0;
    }
    *base = s_qtmtex_base;
    *bytes = s_qtmtex_bytes;
    return 1;
}

/* The QTM placements taken so far and the application part's size, in bytes (0, 0 when not mapped). */
void plat_qtm_usage(uint32_t* used, uint32_t* total) {
    *used = s_qtm ? s_qtm_next : 0;
    *total = s_qtm ? QTM_BYTES : 0;
}

/* What the QTM holds now: the fixed placements plus the live textures of the texture pool (the pool itself is
 * reserved at boot, so plat_qtm_usage always reports it as taken). pool: the texture pool's size, 0 without texqtm. */
void plat_qtm_usage_live(uint32_t* used, uint32_t* total, uint32_t* pool) {
    if (!s_qtm) {
        *used = *total = *pool = 0;
        return;
    }
    u32 fixed = s_qtmtex_base != NULL ? (u32)(s_qtmtex_base - (u8*)QTM_VADDR) : s_qtm_next;
    *pool = s_qtmtex_base != NULL ? s_qtmtex_bytes : 0;
    *used = fixed + (*pool ? plat_vt_qtm_live_bytes() : 0);
    *total = QTM_BYTES;
}

static int qtm_mapped(void) {
    MemInfo mi;
    PageInfo pi;
    if (R_FAILED(svcQueryMemory(&mi, &pi, QTM_VADDR))) {
        return 0;
    }
    return mi.base_addr <= QTM_VADDR && mi.base_addr + mi.size >= QTM_VADDR + QTM_BYTES &&
           (mi.perm & (MEMPERM_READ | MEMPERM_WRITE)) == (MEMPERM_READ | MEMPERM_WRITE) && mi.state != MEMSTATE_FREE;
}

/* Names match ignoring case, and '_' stands for ' ' (switch values end at a space). */
static int name_eq(const char* a, const char* b) {
    for (;; a++, b++) {
        int x = *a == '_' ? ' ' : tolower((unsigned char)*a);
        int y = *b == '_' ? ' ' : tolower((unsigned char)*b);
        if (x != y) {
            return 0;
        }
        if (x == 0) {
            return 1;
        }
    }
}

static void plat_memplace_place(int h);

void plat_place_set_manifest(void (*fn)(void)) { s_manifest = fn; }

int plat_place_register(const char* name, size_t bytes, size_t align, const uint8_t* prefs, unsigned flags) {
    if (name == NULL || prefs == NULL || bytes == 0 || bytes > 0x10000000u || align == 0 || (align & (align - 1)) != 0 ||
        s_count >= MAX_PLACE) {
        PLOG_E("[MEM] register \"%s\" refused (%lu bytes, align %lu, %d registered)", name ? name : "(null)",
               (unsigned long)bytes, (unsigned long)align, s_count);
        return -1;
    }
    for (int i = 0; i < s_count; i++) {
        Placement* r = &s_table[i];
        if (r->reserved && name_eq(r->name, name)) {
            if (bytes <= r->budget && (r->align & ((u32)align - 1u)) == 0) {
                r->reserved = 0;
                r->name = name;
                PLOG_I("[MEM] %s: takes its reservation (%lu of %lu bytes, %s)", name, (unsigned long)bytes,
                       (unsigned long)r->budget, r->tier >= 0 ? k_tier_name[r->tier] : "unplaced");
                return i;
            }
            PLOG_W("[MEM] %s: %lu bytes do not fit its reservation of %lu: placed on its own, the reservation is lost",
                   name, (unsigned long)bytes, (unsigned long)r->budget);
            r->reserved = 0;
        }
    }
    Placement* p = &s_table[s_count];
    memset(p, 0, sizeof(*p));
    p->name = name;
    p->budget = (u32)bytes;
    p->align = align < 64 ? 64u : (u32)align;
    p->flags = flags;
    p->prio = s_count; /* registration order unless plat_place_priority says otherwise */
    p->tier = -1;
    p->forced = -1;
    int n = 0;
    for (int i = 0; prefs[i] != PLAT_TIER_NONE; i++) {
        if (prefs[i] >= PLAT_TIER_COUNT || n >= MAX_PREFS) {
            PLOG_E("[MEM] register \"%s\": bad tier list", name);
            return -1;
        }
        p->prefs[n++] = prefs[i];
    }
    p->prefs[n] = PLAT_TIER_NONE;
    if (n == 0) {
        PLOG_E("[MEM] register \"%s\": empty tier list", name);
        return -1;
    }
    int h = s_count++;
    if (s_packed) {
        plat_memplace_place(h);
    }
    return h;
}

/* A placement budgeted at boot for an owner that registers it later (same name): see plat.h. */
int plat_place_reserve(const char* name, size_t bytes, size_t align, const uint8_t* prefs, unsigned flags) {
    int h = plat_place_register(name, bytes, align, prefs, flags);
    if (h >= 0) {
        s_table[h].reserved = 1;
    }
    return h;
}

void plat_place_priority(int handle, int priority) {
    if (handle >= 0 && handle < s_count) {
        s_table[handle].prio = priority;
    }
}

static int tier_allowed(const Placement* p, int tier) {
    if (tier == PLAT_TIER_VRAM) {
        return s_vram_open && (p->flags & PLAT_PF_GPU_ONLY) && !(p->flags & (PLAT_PF_CPU_SHARED | PLAT_PF_DSP));
    }
    if (tier == PLAT_TIER_QTM) {
        if (!s_qtm || (p->flags & PLAT_PF_DSP)) {
            return 0;
        }
        if ((p->flags & (PLAT_PF_GPU_READ | PLAT_PF_GPU_WRITE)) && !s_qtmgpu) {
            return 0;
        }
    }
    return 1;
}

static int tier_take(Placement* p, int tier) {
    switch (tier) {
    case PLAT_TIER_QTM:
        if (s_qtm_next + p->budget > QTM_BYTES) {
            return 0;
        }
        p->base = (u8*)QTM_VADDR + s_qtm_next;
        s_qtm_next += (p->budget + 63u) & ~63u;
        return 1;
    case PLAT_TIER_LINEAR:
        p->base = linearMemAlign(p->budget, p->align);
        return p->base != NULL;
    case PLAT_TIER_HEAP:
        p->base = memalign(p->align, p->budget);
        return p->base != NULL;
    case PLAT_TIER_VRAM:
        if (s_vram_used + p->budget > s_vram_budget) {
            return 0;
        }
        p->base = vramMemAlign(p->budget, p->align < 128 ? 128 : p->align);
        if (p->base != NULL) {
            s_vram_used += p->budget;
        }
        return p->base != NULL;
    }
    return 0;
}

/* Choose a tier for one registration: the forced tier first, then its list. */
static void plat_memplace_place(int h) {
    Placement* p = &s_table[h];
    int tries[MAX_PREFS + 1];
    int n = 0;
    for (int i = 0; i < s_force_count; i++) {
        if (name_eq(s_force[i].name, p->name)) {
            p->forced = s_force[i].tier;
            tries[n++] = p->forced;
        }
    }
    for (int i = 0; p->prefs[i] != PLAT_TIER_NONE; i++) {
        tries[n++] = p->prefs[i];
    }
    for (int i = 0; i < n; i++) {
        int t = tries[i];
        if (!tier_allowed(p, t)) {
            if (i == 0 && p->forced >= 0) {
                PLOG_W("[MEM] %s: forced tier %s refused by the placement rules", p->name, k_tier_name[t]);
            }
            continue;
        }
        if (tier_take(p, t)) {
            p->tier = t;
            p->used = 0;
            p->fallback = t != tries[0];
            PLOG_I("[MEM] placed %-11s %7lu bytes in %s%s", p->name, (unsigned long)p->budget, k_tier_name[t],
                   (i == 0 && p->forced == t) ? " (forced)" : "");
            return;
        }
        PLOG_W("[MEM] %s: %s has no room for %lu bytes", p->name, k_tier_name[t], (unsigned long)p->budget);
    }
    if (p->flags & PLAT_PF_GPU_ONLY) {
        /* a GPU-only pool (VRAM) has its own fallback: left unplaced, plat_place_retry can place it later */
        p->fallback = 1;
        PLOG_W("[MEM] %s: no listed tier has room for %lu bytes: unplaced (the owner falls back)", p->name,
               (unsigned long)p->budget);
        return;
    }
    if (s_policy) {
        /* the last resort: FCRAM, linear when the GPU touches it */
        int t = (p->flags & (PLAT_PF_GPU_READ | PLAT_PF_GPU_WRITE | PLAT_PF_GPU_ONLY | PLAT_PF_DSP)) ? PLAT_TIER_LINEAR
                                                                                                   : PLAT_TIER_HEAP;
        if (tier_take(p, t)) {
            p->tier = t;
            p->used = 0;
            p->fallback = 1;
            PLOG_W("[MEM] placed %-11s %7lu bytes in %s (last resort: no listed tier had room)", p->name,
                   (unsigned long)p->budget, k_tier_name[t]);
            return;
        }
    }
    plat_fatal("memplace: no tier for %s (%lu bytes)", p->name, (unsigned long)p->budget);
}

/* "place=<name>:<tier>[,<name>:<tier>...]": store the valid pairs, log the rest. Names
 * are checked against what is registered when packing starts; a name registered
 * later still works, it is only logged as not registered yet here. */
static void parse_place_switch(void) {
    char val[256];
    if (!plat_switch_value("place", val, sizeof(val))) {
        return;
    }
    char* save = val;
    while (*save != '\0') {
        char* item = save;
        char* comma = strchr(item, ',');
        if (comma != NULL) {
            *comma = '\0';
            save = comma + 1;
        } else {
            save += strlen(item);
        }
        char* colon = strrchr(item, ':');
        if (colon == NULL || colon == item) {
            PLOG_W("[MEM] place=%s ignored: want <name>:<tier>", item);
            continue;
        }
        *colon = '\0';
        const char* tname = colon + 1;
        int tier = -1;
        for (int t = 0; t < PLAT_TIER_COUNT; t++) {
            if (name_eq(tname, k_tier_name[t])) {
                tier = t;
            }
        }
        int known = 0;
        for (int i = 0; i < s_count; i++) {
            known |= name_eq(item, s_table[i].name);
        }
        if (tier < 0) {
            PLOG_W("[MEM] place=%s:%s ignored: unknown tier (qtm, linear, heap)", item, tname);
        } else if (s_force_count >= MAX_FORCE || strlen(item) >= sizeof(s_force[0].name)) {
            PLOG_W("[MEM] place=%s:%s ignored: too many or too long", item, tname);
        } else {
            if (!known) {
                /* a placement registered after boot takes it then; a misspelt name never matches */
                PLOG_W("[MEM] place=%s:%s: no such placement yet, kept for a later registration", item, tname);
            }
            strcpy(s_force[s_force_count].name, item);
            s_force[s_force_count].tier = tier;
            s_force_count++;
        }
    }
}

/* One line: the QTM by placement (KiB), the texture pool and what is free. */
static void qtm_layout_log(void) {
    char line[224];
    int n = snprintf(line, sizeof(line), "[MEM] QTM layout (KiB of %lu):", (unsigned long)(QTM_BYTES >> 10));
    u32 used = 0;
    for (int i = 0; i < s_count && n < (int)sizeof(line) - 40; i++) {
        const Placement* p = &s_table[i];
        if (p->tier == PLAT_TIER_QTM && !p->reserved) {
            n += snprintf(line + n, sizeof(line) - (size_t)n, " %s %lu,", p->name, (unsigned long)((p->budget + 63u) >> 10));
            used += (p->budget + 63u) & ~63u;
        }
    }
    u32 pool = s_qtmtex_bytes;
    u32 left = QTM_BYTES - (used < QTM_BYTES ? used : QTM_BYTES);
    left = left > pool ? left - pool : 0;
    snprintf(line + n, sizeof(line) - (size_t)n, " texture pool %lu, free %lu%s", (unsigned long)(pool >> 10),
             (unsigned long)(left >> 10), s_qtm ? "" : " (QTM not available)");
    PLOG_I("%s", line);
}

void plat_memplace_init(void) {
    /* The platform's own placements; their handles are the PLAT_PLACE_* ids. */
    static const struct {
        const char* name;
        u32 bytes;
        unsigned flags;
        u8 prefs[3];
    } k_own[PLAT_PLACE_COUNT] = {
        [PLAT_PLACE_GX_RECORD] = {"gx record", 1u << 20, PLAT_PF_CPU_SHARED, {PLAT_TIER_QTM, PLAT_TIER_HEAP, PLAT_TIER_NONE}},
        /* the log is cold: heap, so the QTM stays for data the GPU or several cores use (docs/archive/PORT_3DS_QTM.md) */
        [PLAT_PLACE_LOG] = {"log", 320u << 10, PLAT_PF_CPU_SHARED, {PLAT_TIER_HEAP, PLAT_TIER_NONE, PLAT_TIER_NONE}},
        /* 2 x 192 K u16 indices. Linear: the GPU reads them. In QTM only by place=gx_index:qtm with qtmgpu. */
        [PLAT_PLACE_GX_INDEX] = {"gx index", 2u * (((PLAT_GPU_PADDED(384u << 10)) + 63u) & ~63u), PLAT_PF_GPU_READ,
                                 {PLAT_TIER_LINEAR, PLAT_TIER_NONE, PLAT_TIER_NONE}}, /* each arena with its GPU tail */
    };
    /* gpuplace=1: GPU-read data first in QTM, CPU-only data after it or in the heap (see the top of this file) */
    static const struct {
        u8 prefs[3];
        int prio;
    } k_policy[PLAT_PLACE_COUNT] = {
        [PLAT_PLACE_GX_RECORD] = {{PLAT_TIER_QTM, PLAT_TIER_HEAP, PLAT_TIER_NONE}, PRIO_CPU_ONLY},
        [PLAT_PLACE_LOG] = {{PLAT_TIER_HEAP, PLAT_TIER_NONE, PLAT_TIER_NONE}, PRIO_CPU_ONLY + 1},
        [PLAT_PLACE_GX_INDEX] = {{PLAT_TIER_QTM, PLAT_TIER_LINEAR, PLAT_TIER_NONE}, 0},
    };
    s_policy = plat_switch_int("gpuplace", 0) != 0;
    for (int i = 0; i < PLAT_PLACE_COUNT; i++) {
        plat_place_register(k_own[i].name, k_own[i].bytes, 64, s_policy ? k_policy[i].prefs : k_own[i].prefs,
                            k_own[i].flags);
        if (s_policy) {
            plat_place_priority(i, k_policy[i].prio);
        }
    }
    if (s_policy) {
        plat_gpu_place_manifest(); /* the renderer's late placements, reserved now (gpu.c) */
    }
    int own_end = s_count;
    if (s_manifest != NULL) {
        s_manifest();
    }
    if (s_policy) {
        /* the game's CPU-only placements pack after every GPU placement */
        for (int i = own_end; i < s_count; i++) {
            if (!(s_table[i].flags & (PLAT_PF_GPU_READ | PLAT_PF_GPU_WRITE | PLAT_PF_GPU_ONLY))) {
                s_table[i].prio += PRIO_CPU_ONLY;
            }
        }
    }
    /* The first 2 MiB of QTM RAM is the application part; noqtm puts the
     * buffers back in FCRAM (for comparison or a bad QTM). */
    int mapped = qtm_mapped();
    s_qtm = !plat_switch_has("noqtm") && mapped;
    s_texqtm = 1; /* the QTM pool is the texture tier's: plain path */
    /* console 2026-11-30: the PICA reads QTM correctly (textures, vertices, indices, command lists) */
    s_qtmgpu = plat_switch_has("qtmgpu") || s_policy || s_texqtm;
    parse_place_switch();

    /* mapgpu (gpu.c): the arena's QTM, budgeted before the texture pool takes what is left; the late register of the
     * same name adopts it. No QTM in an emulator (its GPU cannot read it) or with mapgputier=1. */
    if (plat_switch_int("mapgpu", 0) == 1 && plat_switch_int("mapgputier", 0) != 1 && s_qtm) {
        s64 v = 0, lv = -1;
        int emu = (R_SUCCEEDED(svcGetSystemInfo(&v, 0x20000, 0)) && v == 1) ||
                  (R_SUCCEEDED(svcGetSystemInfo(&lv, 0x10000, 0)) && lv == 0);
        int kb = plat_switch_int("mapgpukb", 256);
        if (!emu && kb >= 64 && kb <= 4096) {
            plat_place_reserve("map arena", 2u * ((u32)kb << 10), 16, PLAT_PREFS(PLAT_TIER_QTM, PLAT_TIER_LINEAR), PLAT_PF_GPU_READ);
        }
    }

    /* Pack by priority (registration order among equals) into the tiers. */
    int order[MAX_PLACE];
    for (int i = 0; i < s_count; i++) {
        int j = i;
        while (j > 0 && s_table[order[j - 1]].prio > s_table[i].prio) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = i;
    }
    for (int i = 0; i < s_count; i++) {
        plat_memplace_place(order[i]);
    }
    s_packed = 1;

    /* texqtm: what is left of the QTM after the placements is the texture tier's pool (4 KB steps) */
    /* gpuprobe mode: the game does not start, so no texture tier uses the pool; the probe takes the free QTM */
    if (s_qtm && s_texqtm && !plat_gpuprobe_requested()) {
        u32 at = (s_qtm_next + 0xFFFu) & ~0xFFFu;
        u32 left = at < QTM_BYTES ? (QTM_BYTES - at) & ~0xFFFu : 0;
        if (left >= 0x10000u) {
            s_qtmtex_base = (u8*)QTM_VADDR + at;
            s_qtmtex_bytes = left;
            s_qtm_next = QTM_BYTES;
        } else {
            PLOG_W("[MEM] texqtm: only %lu bytes of QTM left, no texture pool", (unsigned long)left);
        }
    }
    qtm_layout_log();

    if (s_policy) {
        plat_memplace_report();
    }
    if (s_qtm) {
        PLOG_I("[MEM] QTM mapped at %08lx, %lu of %lu bytes placed", (unsigned long)QTM_VADDR,
               (unsigned long)s_qtm_next, (unsigned long)QTM_BYTES);
    } else if (mapped) {
        PLOG_W("[MEM] QTM mapped but switched off (noqtm), using FCRAM");
    } else {
        PLOG_W("[MEM] QTM unavailable, using FCRAM");
    }
}

void* plat_place_alloc(int id, size_t size, size_t align) {
    if (id < 0 || id >= s_count || align == 0 || (align & (align - 1)) != 0) {
        return NULL;
    }
    Placement* p = &s_table[id];
    if (p->base == NULL) {
        return NULL;
    }
    u32 start = (p->used + (u32)align - 1u) & ~((u32)align - 1u);
    if (start > p->budget || size > p->budget - start) {
        PLOG_E("[MEM] %s: %lu bytes do not fit (%lu of %lu used)", p->name, (unsigned long)size,
               (unsigned long)p->used, (unsigned long)p->budget);
        return NULL;
    }
    p->used = start + (u32)size;
    return p->base + start;
}

int plat_place_info(int i, const char** name, void** base, size_t* bytes, const char** tier) {
    if (i >= 0 && i < s_count) {
        const Placement* p = &s_table[i];
        if (name != NULL) {
            *name = p->name;
        }
        if (base != NULL) {
            *base = p->base;
        }
        if (bytes != NULL) {
            *bytes = p->budget;
        }
        if (tier != NULL) {
            *tier = p->tier >= 0 ? k_tier_name[p->tier] : "unplaced";
        }
    }
    return s_count;
}

void plat_memplace_report(void) {
    /* fallbacks by class: GPU-only, GPU-read/write, CPU-shared, other */
    u32 fb[4] = {0}, n[4] = {0};
    for (int i = 0; i < s_count; i++) {
        const Placement* p = &s_table[i];
        PLOG_I("[MEM] %-11s %7lu of %7lu bytes (%s%s%s)", p->name, (unsigned long)p->used, (unsigned long)p->budget,
               p->tier >= 0 ? k_tier_name[p->tier] : "unplaced", p->fallback ? ", fallback" : "",
               p->reserved ? ", reserved, owner not registered" : "");
        int c = (p->flags & PLAT_PF_GPU_ONLY) ? 0 : (p->flags & (PLAT_PF_GPU_READ | PLAT_PF_GPU_WRITE)) ? 1
                : (p->flags & PLAT_PF_CPU_SHARED)                                                     ? 2
                                                                                                      : 3;
        n[c]++;
        fb[c] += (u32)p->fallback;
    }
    PLOG_I("[MEM] fallbacks: gpu-only %lu/%lu, gpu %lu/%lu, cpu-shared %lu/%lu, other %lu/%lu; QTM %lu of %lu, "
           "VRAM %lu of %lu bytes",
           (unsigned long)fb[0], (unsigned long)n[0], (unsigned long)fb[1], (unsigned long)n[1], (unsigned long)fb[2],
           (unsigned long)n[2], (unsigned long)fb[3], (unsigned long)n[3], (unsigned long)(s_qtm ? s_qtm_next : 0),
           (unsigned long)(s_qtm ? QTM_BYTES : 0), (unsigned long)s_vram_used, (unsigned long)s_vram_budget);
}

/* gpuplace: the VRAM tier opens with `budget` bytes, once the renderer holds its fixed targets. */
void plat_memplace_vram_open(uint32_t budget) {
    if (!s_policy) {
        return;
    }
    s_vram_open = 1;
    s_vram_budget = budget;
    PLOG_I("[MEM] VRAM tier open: %lu KB", (unsigned long)(budget >> 10));
}

/* A VRAM placement gives its memory back (the caller guarantees the GPU no longer reads it). */
void plat_place_release(int handle) {
    if (handle < 0 || handle >= s_count) {
        return;
    }
    Placement* p = &s_table[handle];
    if (p->tier != PLAT_TIER_VRAM || p->base == NULL) {
        return;
    }
    vramFree(p->base);
    s_vram_used -= p->budget;
    p->base = NULL;
    p->tier = -1;
    p->used = 0;
    PLOG_I("[MEM] %s: VRAM given back (%lu bytes)", p->name, (unsigned long)p->budget);
}

/* A released VRAM placement tries its VRAM tier again: 1 when placed. No fallback tier (the owner keeps its
 * own fallback), no log line on failure. */
int plat_place_retry(int handle) {
    if (handle < 0 || handle >= s_count) {
        return 0;
    }
    Placement* p = &s_table[handle];
    if (p->base != NULL) {
        return 1;
    }
    if (!tier_allowed(p, PLAT_TIER_VRAM) || !tier_take(p, PLAT_TIER_VRAM)) {
        return 0;
    }
    p->tier = PLAT_TIER_VRAM;
    p->used = 0;
    return 1;
}

/* ---- The fixed VRAM table (switch vramtable=1; docs/PORT_3DS_60FPS_PATH.md item 3.3) ----
 *
 * VRAM is 6 MiB in two banks of 3 MiB. With efbpack the EFB, its depth and the screen target leave a few free holes
 * (log: "VRAM after the EFB"). The table gives every hole a job once, at boot, and nothing allocates VRAM
 * afterwards:
 *   - EFB colour, EFB depth, screen target (with the copy scratch inside it): taken by the renderer, listed here;
 *   - copy targets: one region cut into fixed slots of power-of-two sizes (the recipe, switch vramtablect). A target
 *     takes the smallest free slot that holds it; a slot never splits or merges, so the region cannot fragment: a
 *     request fails only when every slot of every large enough class is in use, and the target is then in linear
 *     memory, as without the table;
 *   - stereo: the right eye's screen target and the depth sample target, reserved whether or not the slider is up;
 *   - the texture tier: every block the holes still give (up to PLAT_VT_TIER_MAX), the arenas vramtex.c sub-allocates.
 * The blocks are fixed for the whole run: the tier never gives its VRAM back; a copy target takes back a slot lent to the tier (vramtex.c). */
#define VT_ROWS 16
#define VT_CLASSES 10 /* slot sizes 4 KB .. 2 MB */
#define VT_SLOTS_MAX 64
#define VT_CT_DEFAULT "1024:2,64:1"

typedef struct {
    const char* name;
    u8* base;
    u32 bytes;
    char note[40];
} VtRow;
/* the table's rows in order: the EFB's (they change with the resolution mode), the fixed ones, the texture holes */
enum { VT_ROW_EFBC, VT_ROW_EFBC_SPARE, VT_ROW_EFBD, VT_ROW_EFBD_SPARE, VT_ROW_SCREEN, VT_ROW_SCRATCH, VT_ROW_CT, VT_ROW_STEREO_R,
       VT_ROW_STEREO_D, VT_ROW_HOLES };

typedef struct {
    u32 off;
    u8 cls;
    u8 used;
    u8 lent; /* idle, lent to the texture tier (vramtex.c) until a copy target needs it */
} VtSlot;

static VtRow s_vt_rows[VT_ROWS];
static int s_vt_nrows;
static int s_vt_built;
static u8* s_vt_ct_base;
static u32 s_vt_ct_bytes;
static VtSlot s_vt_slot[VT_SLOTS_MAX];
static int s_vt_nslots;
static u8 s_vt_class_n[VT_CLASSES], s_vt_class_use[VT_CLASSES], s_vt_class_peak[VT_CLASSES];
static u32 s_vt_ct_reclaimed, s_vt_ct_refused, s_vt_ct_used_bytes, s_vt_ct_peak_bytes;
static u8 *s_vt_right, *s_vt_dtarget;
static struct {
    u8* base;
    u32 bytes;
} s_vt_tier[PLAT_VT_TIER_MAX];
static int s_vt_ntier;
static LightLock s_vt_lock; /* the slot flags: copy target alloc/free (game thread) and the tier's lend (render thread) */
static int s_vt_lock_init;

int plat_vtable_wanted(void) { return 1; }
int plat_vtable_on(void) { return s_vt_built; }
void* plat_vtable_stereo(int which) { return which == 0 ? (void*)s_vt_right : (void*)s_vt_dtarget; }

int plat_vtable_tier(int i, void** base, uint32_t* bytes) {
    if (!s_vt_built || i < 0 || i >= s_vt_ntier || s_vt_tier[i].bytes == 0) {
        return 0;
    }
    *base = s_vt_tier[i].base;
    *bytes = s_vt_tier[i].bytes;
    return 1;
}

static void vt_row(const char* name, const void* base, u32 bytes, const char* note) {
    if (s_vt_nrows >= VT_ROWS) {
        return;
    }
    VtRow* r = &s_vt_rows[s_vt_nrows++];
    r->name = name;
    r->base = (u8*)base;
    r->bytes = bytes;
    snprintf(r->note, sizeof(r->note), "%s", note);
}

/* "KB:count,KB:count": fills the slot list, largest class first; returns the bytes, 0 when invalid. */
static u32 vt_parse_recipe(const char* spec) {
    u8 count[VT_CLASSES] = {0};
    u32 total = 0;
    while (*spec != '\0') {
        char* end;
        unsigned long kb = strtoul(spec, &end, 10);
        if (end == spec || *end != ':') {
            return 0;
        }
        unsigned long n = strtoul(end + 1, &end, 10);
        int cls = -1;
        for (int c = 0; c < VT_CLASSES; c++) {
            if ((4ul << c) == kb) {
                cls = c;
            }
        }
        if (cls < 0 || n == 0 || n > 16 || (*end != ',' && *end != '\0')) {
            return 0;
        }
        count[cls] = (u8)(count[cls] + n);
        spec = *end == ',' ? end + 1 : end;
    }
    s_vt_nslots = 0;
    memset(s_vt_class_n, 0, sizeof(s_vt_class_n));
    for (int c = VT_CLASSES - 1; c >= 0; c--) {
        for (int i = 0; i < count[c]; i++) {
            if (s_vt_nslots >= VT_SLOTS_MAX) {
                return 0;
            }
            s_vt_slot[s_vt_nslots].off = total;
            s_vt_slot[s_vt_nslots].cls = (u8)c;
            s_vt_slot[s_vt_nslots].used = 0;
            s_vt_nslots++;
            total += (4u << 10) << c;
        }
        s_vt_class_n[c] = count[c];
    }
    return total;
}

/* The largest block vramAlloc can still give, in 16 KB steps (boot only). */
static u32 vt_largest(void) {
    for (u32 kb = 3072; kb >= 64; kb -= 16) {
        void* p = vramAlloc(kb * 1024);
        if (p != NULL) {
            vramFree(p);
            return kb * 1024;
        }
    }
    return 0;
}

static inline int vt_slot_big(const VtSlot* s) { return s->cls >= 7; } /* 512 KB and up: worth lending */

/* The k-th big slot (k from 0). -1 no such slot, 0 in use by a copy target, 1 idle, 2 lent. */
int plat_vtable_lend_state(int k) {
    int r = -1;
    if (!s_vt_built) {
        return r;
    }
    LightLock_Lock(&s_vt_lock);
    for (int i = 0, n = 0; i < s_vt_nslots; i++) {
        if (vt_slot_big(&s_vt_slot[i]) && n++ == k) {
            r = s_vt_slot[i].lent ? 2 : s_vt_slot[i].used ? 0 : 1;
            break;
        }
    }
    LightLock_Unlock(&s_vt_lock);
    return r;
}

/* Lend the k-th big slot when it is idle: 1 and its memory, else 0. */
int plat_vtable_lend(int k, void** base, uint32_t* bytes) {
    int r = 0;
    if (!s_vt_built) {
        return r;
    }
    LightLock_Lock(&s_vt_lock);
    for (int i = 0, n = 0; i < s_vt_nslots; i++) {
        VtSlot* s = &s_vt_slot[i];
        if (vt_slot_big(s) && n++ == k) {
            if (!s->used && !s->lent) {
                s->lent = 1;
                *base = s_vt_ct_base + s->off;
                *bytes = (4u << 10) << s->cls;
                r = 1;
            }
            break;
        }
    }
    LightLock_Unlock(&s_vt_lock);
    return r;
}

void* plat_vtable_ct_alloc(uint32_t bytes) {
    if (!s_vt_built || s_vt_ct_base == NULL) {
        return NULL;
    }
    LightLock_Lock(&s_vt_lock);
    VtSlot* best = NULL;
    VtSlot* lent = NULL;
    for (int i = 0; i < s_vt_nslots; i++) {
        VtSlot* s = &s_vt_slot[i];
        if (s->used || ((4u << 10) << s->cls) < bytes) {
            continue;
        }
        if (s->lent) {
            if (lent == NULL || s->cls < lent->cls) {
                lent = s;
            }
        } else if (best == NULL || s->cls < best->cls) {
            best = s;
        }
    }
    int reclaim = 0;
    if (best == NULL && lent != NULL) {
        best = lent;
        reclaim = 1;
    }
    if (best == NULL) {
        s_vt_ct_refused++;
        LightLock_Unlock(&s_vt_lock);
        return NULL;
    }
    best->used = 1; /* claimed: the tier does not lend it again */
    s_vt_ct_used_bytes += (4u << 10) << best->cls;
    if (s_vt_ct_used_bytes > s_vt_ct_peak_bytes) {
        s_vt_ct_peak_bytes = s_vt_ct_used_bytes;
    }
    if (++s_vt_class_use[best->cls] > s_vt_class_peak[best->cls]) {
        s_vt_class_peak[best->cls] = s_vt_class_use[best->cls];
    }
    u8* at = s_vt_ct_base + best->off;
    LightLock_Unlock(&s_vt_lock);
    if (reclaim) {
        /* the tier's textures leave the slot and the GPU is done with them before the target gets it (vramtex.c);
         * not under our lock: the render thread takes it in the tier's frame step */
        plat_vt_slot_reclaim(at);
        LightLock_Lock(&s_vt_lock);
        best->lent = 0;
        s_vt_ct_reclaimed++;
        LightLock_Unlock(&s_vt_lock);
    }
    return at;
}

int plat_vtable_ct_free(const void* p) {
    if (!s_vt_built || s_vt_ct_base == NULL || (const u8*)p < s_vt_ct_base || (const u8*)p >= s_vt_ct_base + s_vt_ct_bytes) {
        return 0;
    }
    u32 off = (u32)((const u8*)p - s_vt_ct_base);
    LightLock_Lock(&s_vt_lock);
    for (int i = 0; i < s_vt_nslots; i++) {
        VtSlot* s = &s_vt_slot[i];
        if (s->off == off && s->used) {
            s->used = 0;
            s_vt_class_use[s->cls]--;
            s_vt_ct_used_bytes -= (4u << 10) << s->cls;
            break;
        }
    }
    LightLock_Unlock(&s_vt_lock);
    return 1; /* in the region (a slot freed, or not a used slot: nothing to give back) */
}

int plat_vtable_ct_stats(char* buf, int cap) {
    int n = snprintf(buf, (size_t)cap, "copy-target slots in use %lu KB, peak %lu KB, refused %lu, taken back from the tier %lu; peak per size (KBxslots/of):",
                     (unsigned long)(s_vt_ct_used_bytes >> 10), (unsigned long)(s_vt_ct_peak_bytes >> 10),
                     (unsigned long)s_vt_ct_refused, (unsigned long)s_vt_ct_reclaimed);
    for (int c = VT_CLASSES - 1; c >= 0 && n < cap - 24; c--) {
        if (s_vt_class_n[c] != 0) {
            n += snprintf(buf + n, (size_t)(cap - n), " %lux%u/%u", (unsigned long)(4ul << c), (unsigned)s_vt_class_peak[c],
                          (unsigned)s_vt_class_n[c]);
        }
    }
    return n;
}

static const char* vt_bank(const void* p) { return (uintptr_t)p >= OS_VRAM_VADDR + OS_VRAM_SIZE / 2 ? "B" : "A"; }

static unsigned long vt_off_kb(const void* p) {
    uintptr_t o = (uintptr_t)p - OS_VRAM_VADDR;
    return (unsigned long)((o >= OS_VRAM_SIZE / 2 ? o - OS_VRAM_SIZE / 2 : o) >> 10);
}

static void vt_set_row(int i, const char* name, const void* base, u32 bytes, const char* note) {
    VtRow* r = &s_vt_rows[i];
    r->name = name;
    r->base = (u8*)base;
    r->bytes = bytes;
    snprintf(r->note, sizeof(r->note), "%s", note);
}

/* The rows and the tier blocks that follow the EFB's rows (the mode in force): the EFB's colour and depth, each with
 * the rest of its zone as a texture arena (tier blocks 0 and 1, empty when the mode fills the zone). */
static void vt_efb_rows(const PlatVramFixed* f) {
    char note[40];
    const u32 cspare = f->efb_color_zone > f->efb_color_bytes ? f->efb_color_zone - f->efb_color_bytes : 0;
    const u32 dspare = f->efb_depth_zone > f->efb_depth_bytes ? f->efb_depth_zone - f->efb_depth_bytes : 0;
    vt_set_row(0, "EFB colour", f->efb_color, f->efb_color_bytes, "efbpack rows");
    snprintf(note, sizeof(note), "arena 0, rest of the colour zone");
    vt_set_row(1, "texture tier", (u8*)f->efb_color + f->efb_color_bytes, cspare, note);
    vt_set_row(2, "EFB depth", f->efb_depth, f->efb_depth_bytes, "D24");
    snprintf(note, sizeof(note), "arena 1, rest of the depth zone");
    vt_set_row(3, "texture tier", (u8*)f->efb_depth + f->efb_depth_bytes, dspare, note);
    s_vt_tier[0].base = (u8*)f->efb_color + f->efb_color_bytes;
    s_vt_tier[0].bytes = cspare >= 0x4000u ? cspare : 0; /* a sliver is no arena */
    s_vt_tier[1].base = (u8*)f->efb_depth + f->efb_depth_bytes;
    s_vt_tier[1].bytes = dspare >= 0x4000u ? dspare : 0;
}

static void vt_log_table(const char* why) {
    u32 sum = 0;
    u32 tier = 0;
    for (int i = 0; i < s_vt_ntier; i++) {
        tier += s_vt_tier[i].bytes;
    }
    PLOG_I("[VRAM] table %s (VRAM %lu KB; with vramtable=1 nothing is allocated outside it):", why,
           (unsigned long)(OS_VRAM_SIZE >> 10));
    PLOG_I("[VRAM]   %-18s %-4s %7s %7s  %s", "region", "bank", "at KB", "KB", "note");
    for (int i = 0; i < s_vt_nrows; i++) {
        const VtRow* r = &s_vt_rows[i];
        if (r->base == NULL) {
            PLOG_I("[VRAM]   %-18s %-4s %7s %7s  not placed", r->name, "-", "-", "0");
            continue;
        }
        if (i != VT_ROW_SCRATCH) {
            sum += r->bytes;
        }
        PLOG_I("[VRAM]   %-18s %-4s %7lu %7lu  %s", r->name, vt_bank(r->base), vt_off_kb(r->base), (unsigned long)(r->bytes >> 10),
               r->note);
    }
    PLOG_I("[VRAM]   %-18s %-4s %7s %7lu  EFB view rows, rounding of the tier blocks", "unused", "", "",
           (unsigned long)((OS_VRAM_SIZE - sum) >> 10));
    PLOG_I("[VRAM]   texture tier VRAM: %lu KB in arenas; vramSpaceFree after the table: %lu KB", (unsigned long)(tier >> 10),
           (unsigned long)(vramSpaceFree() >> 10));
}

/* Called twice over the run: at boot once the renderer holds its zones and fixed targets (copy targets, stereo and the
 * texture holes take what is left), and again whenever the EFB's rows change with the resolution mode (the zones keep
 * their places; only rows 0..3 and the first two tier blocks change). Logs the table each time. */
int plat_vtable_build(const PlatVramFixed* f) {
    char note[40];
    if (s_vt_built) {
        vt_efb_rows(f);
        vt_log_table("after a resolution change");
        return 1;
    }
    if (!s_vt_lock_init) {
        s_vt_lock_init = 1;
        LightLock_Init(&s_vt_lock);
    }
    memset(s_vt_rows, 0, sizeof(s_vt_rows));
    vt_efb_rows(f);
    vt_set_row(VT_ROW_SCREEN, "screen target", f->screen, f->screen_bytes, "400x240 RGB8");
    snprintf(note, sizeof(note), "%lu KB, in the screen target", (unsigned long)(f->scratch_bytes >> 10));
    vt_set_row(VT_ROW_SCRATCH, "copy scratch", f->screen, 0, note);

    /* copy targets: bank B, which holds the depth and one large free block */
    char spec[96];
    if (!plat_switch_value("vramtablect", spec, sizeof(spec))) {
        strcpy(spec, VT_CT_DEFAULT);
    }
    u32 ct = vt_parse_recipe(spec);
    if (ct == 0) {
        PLOG_W("[VRAM] vramtablect=%s invalid (want KB:count,... with KB 4..2048, powers of two): default", spec);
        ct = vt_parse_recipe(VT_CT_DEFAULT);
    }
    u8* blk = vramAllocAt(ct, VRAM_ALLOC_B);
    if (blk == NULL) {
        blk = vramAllocAt(ct, VRAM_ALLOC_A);
    }
    if (blk == NULL) {
        PLOG_W("[VRAM] no room for the copy-target region of %lu KB: copy targets stay in linear memory",
               (unsigned long)(ct >> 10));
        s_vt_nslots = 0;
        memset(s_vt_class_n, 0, sizeof(s_vt_class_n));
        ct = 0;
    }
    s_vt_ct_base = blk;
    s_vt_ct_bytes = ct;
    {
        int classes = 0;
        for (int c = 0; c < VT_CLASSES; c++) {
            classes += s_vt_class_n[c] != 0;
        }
        snprintf(note, sizeof(note), "%d slots of %d sizes", s_vt_nslots, classes);
        vt_set_row(VT_ROW_CT, "copy targets", blk, ct, note);
    }

    /* stereo: reserved at boot (not at all when the master toggle is off then: bytes 0), used when the 3D slider goes up */
    u32 rb = (f->stereo_right_bytes + 0x7Fu) & ~0x7Fu, db = (f->stereo_dtarget_bytes + 0x7Fu) & ~0x7Fu;
    s_vt_right = rb ? vramAllocAt(rb, VRAM_ALLOC_A) : NULL;
    s_vt_dtarget = db ? vramAllocAt(db, VRAM_ALLOC_A) : NULL;
    vt_set_row(VT_ROW_STEREO_R, "stereo right eye", s_vt_right, s_vt_right ? rb : 0, "240x400 RGB8");
    vt_set_row(VT_ROW_STEREO_D, "stereo depth grid", s_vt_dtarget, s_vt_dtarget ? db : 0, "RGBA8 depth samples");
    s_vt_nrows = VT_ROW_HOLES;

    /* the texture tier takes what is left, largest hole first (tier blocks 2 and up) */
    s_vt_ntier = 2;
    for (int i = 2; i < PLAT_VT_TIER_MAX; i++) {
        u32 sz = vt_largest();
        u8* p = sz ? vramMemAlign(sz, 0x80) : NULL;
        if (p == NULL) {
            break;
        }
        s_vt_tier[s_vt_ntier].base = p;
        s_vt_tier[s_vt_ntier].bytes = sz;
        snprintf(note, sizeof(note), "arena %d, vramtex sub-allocates", s_vt_ntier);
        s_vt_ntier++;
        vt_row("texture tier", p, sz, note);
    }
    s_vt_built = 1;
    vt_log_table("at boot");
    return 1;
}
