/* Host self-test of the ctrdk-loader (GPLv3, part of the ctrdk-loader modification of Luma3DS; MODIFIED VERSION).
   build.sh compiles and runs it before the Luma build; a failure stops the build. It compiles the very same headers
   as the Luma build and the module builds: ctrdk_mod.h (module format, allocator, patches, flags), ctrdk_idle.h
   (idle hook planner) and dbg_logic.h (debug.ctrdkmod: scanner, rings, statistics, guard scan, hang decision, dump)
   on a synthetic 128 MB FCRAM image with a fake ARM9 clock. Every read of game data must be preceded by a D-cache
   invalidate and the ARM9 may only store into ARM9-owned fields (both are checked on every access). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t u32;
typedef int32_t s32;

#include "../src/wdprobe_arm.h"
#include "../src/wdprobe_a0.h"
#include "../src/ctrdk_idle.h"
#include "../src/ctrdk_mod.h"
#include "ctrdk/arm9link_proto.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if(!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while(0)

/* ------------------------------------------------------------------------------------------------ fake FCRAM */
#define FC_LO 0x20000000u
#define FC_HI 0x28000000u
static uint8_t *fc;
static uint32_t *lineEpoch, epoch = 1;
static uint16_t fakeT16;
static uint32_t nLoads, nStores, nFlush, nReboot, violations;

static uint32_t blkBase;                 /* the block the access checks look at (0 = none) */
static int blkOwnStoreOk(uint32_t off)   /* ARM9-owned words of A9lBlock */
{
    if(off >= offsetof(A9lBlock, a9_alive) && off < offsetof(A9lBlock, pad2)) return 1;
    if(off >= offsetof(A9lBlock, module) && off < offsetof(A9lBlock, in_ring)) return 1;
    if(off == offsetof(A9lBlock, in_ring) + offsetof(A9lRing, tail)) return 1;
    if(off == offsetof(A9lBlock, out_ring) + offsetof(A9lRing, head) || off == offsetof(A9lBlock, out_ring) + offsetof(A9lRing, dropped)) return 1;
    if(off == offsetof(A9lBlock, ack_seq) || off == offsetof(A9lBlock, ack_result)) return 1;
    return 0;
}
static int blkOwnReadBad(uint32_t off)   /* ARM9-owned words the ARM9 must never read back (module ids are shared: allowed) */
{
    if(off >= offsetof(A9lBlock, a9_alive) && off < offsetof(A9lBlock, pad2)) return 1;
    if(off >= offsetof(A9lBlock, module) && off < offsetof(A9lBlock, in_ring)) return (off & 15) != 0;   /* id word (offset 0 of a slot) may be read */
    if(off == offsetof(A9lBlock, in_ring) + offsetof(A9lRing, tail)) return 1;
    if(off == offsetof(A9lBlock, out_ring) + offsetof(A9lRing, head) || off == offsetof(A9lBlock, out_ring) + offsetof(A9lRing, dropped)) return 1;
    if(off == offsetof(A9lBlock, ack_seq) || off == offsetof(A9lBlock, ack_result)) return 1;
    return 0;
}

static inline void fcCheck(uint32_t a) { if(a < FC_LO || a + 4 > FC_HI || (a & 3)) { printf("FATAL: ARM9 access outside FCRAM: 0x%08X\n", a); exit(2); } }
static uint32_t fcLoad(uint32_t a)
{
    fcCheck(a);
    nLoads++;
    fakeT16++;                                    /* every access costs one timer 2 tick (about 1 us) */
    if(lineEpoch[(a - FC_LO) >> 5] != epoch) { violations++; printf("VIOLATION: read 0x%08X without invalidate\n", a); }
    if(blkBase && a >= blkBase && a < blkBase + sizeof(A9lBlock) && blkOwnReadBad(a - blkBase)) { violations++; printf("VIOLATION: read back own field +0x%X\n", a - blkBase); }
    return *(uint32_t *)(fc + (a - FC_LO));
}
#define DUMP_BASE_ADDR 0x25000000u
static uint32_t dumpStores;
static void fcStore(uint32_t a, uint32_t v)
{
    fcCheck(a);
    nStores++;
    fakeT16++;
    if(blkBase && a >= blkBase && a < blkBase + sizeof(A9lBlock) && !blkOwnStoreOk(a - blkBase) && !(a >= DUMP_BASE_ADDR && a < DUMP_BASE_ADDR + 0x100000u))
    { violations++; printf("VIOLATION: store into game field +0x%X\n", a - blkBase); }
    if(a >= DUMP_BASE_ADDR && a < DUMP_BASE_ADDR + 0x100000u) dumpStores++;
    *(uint32_t *)(fc + (a - FC_LO)) = v;
}
static void fcInval(uint32_t a, uint32_t n)
{
    for(uint32_t p = a & ~31u; p < a + n; p += 32) { fcCheck(p & ~3u); lineEpoch[(p - FC_LO) >> 5] = epoch; }
}
static uint32_t nClean;
static void fcClean(uint32_t a, uint32_t n) { (void)a; (void)n; nClean++; }

/* game side access: not subject to the ARM9 checks; bumps the epoch (the ARM9 cache copy of anything is now stale) */
static void gw(uint32_t a, uint32_t v) { *(uint32_t *)(fc + (a - FC_LO)) = v; epoch++; }
static uint32_t gr(uint32_t a) { return *(uint32_t *)(fc + (a - FC_LO)); }

#define A9_LOAD32(a)     fcLoad(a)
#define A9_STORE32(a, v) fcStore((a), (v))
#define A9_INVAL(a, n)   fcInval((a), (n))
#define A9_CLEAN(a, n)   fcClean((a), (n))
#define A9_DRAIN()       ((void)0)
#define A9_NOW16()       (fakeT16)
#define A9_FLUSH_ALL()   (nFlush++)
#define A9_REBOOT()      (nReboot++)

#define DBG_HIST_BYTES     8192u
#define DBG_DUMP_HIST_MAX  3000u
#include "../src/dbg_logic.h"

static void fakeFlush(void) { nFlush++; }
static uint32_t fakeReboot(void) { nReboot++; return 0; }
static CtrdkApi api;
static DbgState S;

static void advMs(uint32_t ms) { fakeT16 = (uint16_t)(fakeT16 + ms * 1047u); }

/* ------------------------------------------------------------------------------------------------ game side helpers */
static void mkBlock(uint32_t p, uint32_t flags, uint32_t gen)
{
    memset(fc + (p - FC_LO), 0, sizeof(A9lBlock));
    A9lBlock *b = (A9lBlock *)(fc + (p - FC_LO));
    b->magic[0] = A9L_MAGIC0; b->magic[1] = A9L_MAGIC1; b->magic[2] = A9L_MAGIC2; b->magic[3] = A9L_MAGIC3;
    for(int i = 0; i < 4; i++) b->magic[4 + i] = ~b->magic[i];
    b->version = (A9L_VERSION_MAJOR << 16) | A9L_VERSION_MINOR;
    b->block_size = sizeof(A9lBlock);
    b->self_phys = p;
    b->generation = gen;
    b->flags = flags;
    epoch++;
}
#define BLK(p) ((A9lBlock *)(fc + ((p) - FC_LO)))

typedef struct { uint32_t blk, ringPhys, size, head; } GRing;
static void mkRing(GRing *r, uint32_t blk, int which, uint32_t phys, uint32_t size)
{
    A9lRing *rg = which ? &BLK(blk)->out_ring : &BLK(blk)->in_ring;
    rg->phys = phys; rg->size = size; rg->head = 0; rg->tail = 0;
    r->blk = blk; r->ringPhys = phys; r->size = size; r->head = 0;
    epoch++;
}
/* the game's writer: record never wraps, PAD record to the end, head published last */
static void gPut(GRing *r, uint16_t type, uint32_t tick, const uint32_t *pay, uint32_t nbytes)
{
    uint32_t total = 8 + nbytes, off = r->head & (r->size - 1), rem = r->size - off;
    if(total > rem)
    {
        if(rem >= 8) { gw(r->ringPhys + off, (uint32_t)A9L_R_PAD | (rem << 16)); gw(r->ringPhys + off + 4, 0); }
        r->head += rem;
        off = 0;
    }
    gw(r->ringPhys + off, type | (total << 16));
    gw(r->ringPhys + off + 4, tick);
    for(uint32_t i = 0; i < nbytes / 4; i++) gw(r->ringPhys + off + 8 + 4 * i, pay[i]);
    r->head += total;
    BLK(r->blk)->in_ring.head = r->head;
    epoch++;
}
static void gLog(GRing *r, uint32_t tick, uint32_t fmt, uint32_t arg)
{
    uint32_t p[3] = { fmt, 1, arg };
    gPut(r, A9L_R_LOG, tick, p, 12);
}
static void gFrame(GRing *r, uint32_t frame, double ms)
{
    uint32_t p[3] = { frame, 1, (uint32_t)(ms * 1000.0 * 268.111856 + 0.5) };
    gPut(r, A9L_R_FRAME, frame, p, 12);
}

static void setup(void)
{
    memset(&S, 0, sizeof(S));
    memset(fc, 0, FC_HI - FC_LO);
    epoch++;
    nLoads = nStores = nFlush = nReboot = violations = dumpStores = 0;
    api.version = CTRDK_API_VERSION; api.loader_version = CTRDK_LOADER_VERSION; api.fcram_lo = FC_LO; api.fcram_hi = FC_HI;
    api.t2_ticks_per_ms = 1047; api.flags = 0; api.mcuReboot = fakeReboot; api.flushDCache = fakeFlush;
    fakeT16 = 1000;
    blkBase = 0;
    dbgInit(&S, &api);
}

#define BUDGET 100u
static void idleN(int n) { for(int i = 0; i < n; i++) { dbgIdle(&S, BUDGET); fakeT16 = (uint16_t)(fakeT16 + 500); } }
static void tickN(int n) { for(int i = 0; i < n; i++) { advMs(10); dbgTick(&S); } }
static void idleUntilAttached(int maxCalls) { for(int i = 0; i < maxCalls && !S.block; i++) { dbgIdle(&S, BUDGET); fakeT16 = (uint16_t)(fakeT16 + 500); advMs(2); } }

/* ------------------------------------------------------------------------------------------------ tests */
static uint8_t modbuf[1u << 16], modbuf2[1u << 16], codebuf[4096];

static uint32_t buildMod(uint8_t *out, uint32_t id, uint32_t load, uint32_t ram, uint32_t init, uint32_t tick, uint32_t idle,
                         const CtrdkModPatch *pt, uint32_t npt, const uint8_t *pool, uint32_t poolBytes, uint32_t codeSize)
{
    for(uint32_t i = 0; i < codeSize; i++) codebuf[i] = (uint8_t)(i * 7 + 1);
    CtrdkModBuild b;
    memset(&b, 0, sizeof(b));
    b.id = id; b.version = 0x10000; b.load_addr = load; b.ram_bytes = ram; b.entry_init = init; b.entry_tick = tick; b.entry_idle = idle;
    b.code = codebuf; b.code_size = codeSize; b.patches = pt; b.patch_count = npt; b.pool = pool; b.pool_bytes = poolBytes;
    return ctrdkModBuildFile(out, sizeof(modbuf), &b);
}

static void testModuleFormat(void)
{
    CtrdkModInfo mi;
    CHECK(ctrdkSlotsValid(), "slot table valid");
    const CtrdkSlot *sl = ctrdkSlots();
    CHECK(sl[0].base + sl[0].size <= sl[1].base || sl[1].base + sl[1].size <= sl[0].base, "debug and perf slots do not overlap");
    CHECK(CTRDK_IS_ITCM(sl[1].base) && !CTRDK_IS_ITCM(sl[0].base), "perf slot is in ITCM, debug slot is in ARM9 RAM");
    CHECK(sl[1].base + sl[1].size <= WD_LIVE_ADDR && WD_LIVE_ADDR + WD_LIVE_BYTES <= 0x01FFA800u, "perf slot ends below the live snapshot, which ends below the ITCM stack");
    CHECK(CTRDK_SLOT_PERF_BASE >= 0x01FF9000u && (CTRDK_SLOT_PERF_BASE & 31u) == 0, "perf slot base is 32 byte aligned, above the payload image");
    CHECK(ctrdkCrc32((const uint8_t *)"123456789", 9) == 0xCBF43926u, "CRC32 check value");

    uint32_t n = buildMod(modbuf, 1, sl[0].base, 0x4000, 0, 0x40, 0x80, 0, 0, 0, 0, 0x100);
    CHECK(n == 64 + 0x100, "file size %u", n);
    CHECK(ctrdkModParse(modbuf, n, &mi) == CTRDK_E_OK, "valid module parses");
    CHECK(mi.tickBudgetUs == CTRDK_DEFAULT_TICK_US && mi.idleBudgetUs == CTRDK_DEFAULT_IDLE_US, "default budgets");
    CHECK(ctrdkModCheckSlot(&mi) == CTRDK_E_OK, "slot ok");
    CHECK(memcmp(mi.code, codebuf, 0x100) == 0, "code pointer");

    memcpy(modbuf2, modbuf, n);
    modbuf2[100] ^= 1;
    CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_CRC, "flipped code byte: bad CRC");
    memcpy(modbuf2, modbuf, n); modbuf2[0] ^= 1;
    CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_MAGIC, "bad magic");
    CHECK(ctrdkModParse(modbuf, 63, &mi) == CTRDK_E_SHORT, "short");
    CHECK(ctrdkModParse(modbuf, n - 4, &mi) == CTRDK_E_SIZE, "truncated file");
    CHECK(ctrdkModParse(modbuf, n + 4, &mi) == CTRDK_E_SIZE, "extended file");
    memcpy(modbuf2, modbuf, n); modbuf2[4] = 2;                      /* fmt_version */
    CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_FMT, "format version 2");
    memcpy(modbuf2, modbuf, n); modbuf2[6] = 65;                     /* hdr_size */
    CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_HDRSIZE, "header size");

    n = buildMod(modbuf2, 3, 0x08100000u, 0x1000, 0, 0x40, 0x80, 0, 0, 0, 0, 0x100);
    CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_ID, "unknown module id");
    n = buildMod(modbuf2, 1, sl[0].base, 0x4000, 2, 0x40, 0x80, 0, 0, 0, 0, 0x100);
    CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_ENTRY, "misaligned init entry");
    n = buildMod(modbuf2, 1, sl[0].base, 0x4000, 0x100, 0x40, 0x80, 0, 0, 0, 0, 0x100);
    CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_ENTRY, "init entry past the code");
    n = buildMod(modbuf2, 1, sl[0].base, 0x4000, 0, CTRDK_MOD_NONE, CTRDK_MOD_NONE, 0, 0, 0, 0, 0x100);
    CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_ENTRY, "no tick and no idle entry");
    n = buildMod(modbuf2, 1, sl[0].base, 0x4000, CTRDK_MOD_NONE, 0x40, 0x80, 0, 0, 0, 0, 0x100);
    CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_ENTRY, "no init entry");
    n = buildMod(modbuf2, 1, sl[0].base, 0x80, 0, 0x40, 0x80, 0, 0, 0, 0, 0x100);
    CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_RAM, "ram < code size");
    n = buildMod(modbuf2, 1, sl[0].base, 0x4000, 0, 0x40, 0x80, 0, 0, 0, 0, 0x102);
    CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_ALIGN, "code size not a multiple of 4");
    { CtrdkModBuild b; memset(&b, 0, sizeof(b)); for(int i = 0; i < 0x100; i++) codebuf[i] = (uint8_t)i;
      b.id = 1; b.load_addr = sl[0].base; b.ram_bytes = 0x4000; b.entry_init = 0; b.entry_idle = 0x40; b.code = codebuf; b.code_size = 0x100;
      b.itcm_bytes = 4; n = ctrdkModBuildFile(modbuf2, sizeof(modbuf2), &b);
      CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_ITCM, "ITCM request refused (none grantable)");
      b.itcm_bytes = 0; b.tick_budget_us = CTRDK_MAX_TICK_US + 1; n = ctrdkModBuildFile(modbuf2, sizeof(modbuf2), &b);
      CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_BUDGET, "tick budget too large");
      b.tick_budget_us = 50; b.idle_budget_us = 200; n = ctrdkModBuildFile(modbuf2, sizeof(modbuf2), &b);
      CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_OK && mi.tickBudgetUs == 50 && mi.idleBudgetUs == 200, "explicit budgets kept"); }

    /* slot rules */
    n = buildMod(modbuf2, 1, sl[0].base + 0x1000, 0x4000, 0, 0x40, 0x80, 0, 0, 0, 0, 0x100);
    CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_OK && ctrdkModCheckSlot(&mi) == CTRDK_E_SLOT, "load address != slot base refused");
    n = buildMod(modbuf2, 1, sl[0].base, sl[0].size + 4, 0, 0x40, 0x80, 0, 0, 0, 0, 0x100);
    CHECK(ctrdkModParse(modbuf2, n, &mi) == CTRDK_E_OK && ctrdkModCheckSlot(&mi) == CTRDK_E_SLOT, "ram larger than the slot refused");

    /* allocator */
    CtrdkModInfo dbg, perf, dbg2;
    n = buildMod(modbuf, 1, sl[0].base, 0x4000, 0, 0x40, 0x80, 0, 0, 0, 0, 0x100);
    CHECK(ctrdkModParse(modbuf, n, &dbg) == 0, "debug");
    uint32_t n2 = buildMod(modbuf2, 2, sl[1].base, 0x600, 0, CTRDK_MOD_NONE, 0x80, 0, 0, 0, 0, 0x100);
    CHECK(ctrdkModParse(modbuf2, n2, &perf) == 0, "perf");
    CtrdkAlloc al; al.n = 0;
    CtrdkRange fr[2] = { { sl[0].base, sl[0].base + sl[0].size }, { sl[1].base, sl[1].base + sl[1].size } };   /* ARM9 RAM slot, ITCM slot */
    CHECK(ctrdkAllocGrant(&al, &dbg, fr, 2, 1) == CTRDK_E_OK, "grant debug");
    CHECK(ctrdkAllocGrant(&al, &perf, fr, 2, 1) == CTRDK_E_OK, "grant perf, no overlap with debug");
    CHECK(al.n == 2 && !(al.g[0].base < al.g[1].base + al.g[1].bytes && al.g[1].base < al.g[0].base + al.g[0].bytes), "grants do not overlap");
    dbg2 = dbg;
    CHECK(ctrdkAllocGrant(&al, &dbg2, fr, 2, 1) == CTRDK_E_DUP, "second grant of the same id");
    al.n = 0;
    al.g[0].id = 9; al.g[0].base = sl[0].base + 0x100; al.g[0].bytes = 0x100; al.n = 1;
    CHECK(ctrdkAllocGrant(&al, &dbg, fr, 2, 1) == CTRDK_E_OVERLAP, "overlap with an earlier grant refused");
    al.n = 0;
    CtrdkRange fr2[1] = { { sl[0].base + 0x1000, sl[0].base + 0x2000 } };
    CHECK(ctrdkAllocGrant(&al, &dbg, fr2, 1, 1) == CTRDK_E_FREE, "slot outside the computed free ranges refused");
    CHECK(ctrdkAllocGrant(&al, &dbg, fr2, 1, 0) == CTRDK_E_OK, "no free check requested");
    al.n = CTRDK_MAX_MODS;
    CHECK(ctrdkAllocGrant(&al, &perf, fr, 2, 1) == CTRDK_E_FULL, "table full");
    CHECK(ctrdkInFree(0x08140000, 0x1000, fr, 2) && !ctrdkInFree(0x0813F000, 0x2000, fr, 2) && !ctrdkInFree(0xFFFFF000u, 0x2000, fr, 2) && ctrdkInFree(sl[1].base, 0x660, fr, 2) && !ctrdkInFree(sl[1].base, sl[1].size + 0x20, fr, 2), "ctrdkInFree");

    /* Kernel9 pattern patches */
    uint8_t pool[64] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,   0xAA, 0xBB, 0xCC, 0xDD,   0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08 };
    CtrdkModPatch pt[2];
    memset(pt, 0, sizeof(pt));
    pt[0].pat_len = 8; pt[0].pat_off = 0; pt[0].rep_len = 4; pt[0].rep_at = 4; pt[0].rep_off = 8;      /* replace bytes 4..7 of the match */
    pt[1].pat_len = 4; pt[1].pat_off = 12; pt[1].rep_len = 4; pt[1].rep_at = 0; pt[1].rep_off = 8;
    n = buildMod(modbuf, 1, sl[0].base, 0x4000, 0, 0x40, 0x80, pt, 2, pool, 20, 0x100);
    CHECK(ctrdkModParse(modbuf, n, &mi) == CTRDK_E_OK, "module with patches parses");
    uint8_t k9[256];
    memset(k9, 0xEE, sizeof(k9));
    memcpy(k9 + 40, pool, 8);
    memcpy(k9 + 100, pool + 12, 4);
    uint32_t posv[2], bad = 99;
    CHECK(ctrdkPatchCheck(&mi, k9, sizeof(k9), posv, &bad) == CTRDK_E_OK && posv[0] == 40 && posv[1] == 100, "both patterns once");
    uint8_t k9b[256];
    memcpy(k9b, k9, sizeof(k9));
    CHECK(ctrdkPatchApply(&mi, k9b, sizeof(k9b), &bad) == CTRDK_E_OK, "apply");
    CHECK(memcmp(k9b + 44, pool + 8, 4) == 0 && memcmp(k9b + 40, pool, 4) == 0 && memcmp(k9b + 100, pool + 8, 4) == 0, "replacement written at match + rep_at");
    memcpy(k9b, k9, sizeof(k9));
    memcpy(k9b + 200, pool + 12, 4);                               /* pattern 1 twice */
    CHECK(ctrdkPatchApply(&mi, k9b, sizeof(k9b), &bad) == CTRDK_E_MULTI && bad == 1, "second pattern found twice: refused (bad %u)", bad);
    CHECK(memcmp(k9b + 44, pool + 4, 4) == 0, "all-or-nothing: the first patch was not written");
    memcpy(k9b, k9, sizeof(k9)); memset(k9b + 40, 0xEE, 8);
    CHECK(ctrdkPatchApply(&mi, k9b, sizeof(k9b), &bad) == CTRDK_E_NOMATCH && bad == 0, "pattern not found: refused");
    pt[0].rep_at = 8;                                              /* rep_at + rep_len > pat_len */
    n = buildMod(modbuf, 1, sl[0].base, 0x4000, 0, 0x40, 0x80, pt, 2, pool, 20, 0x100);
    CHECK(ctrdkModParse(modbuf, n, &mi) == CTRDK_E_PATCH, "patch writes outside its pattern");
    pt[0].rep_at = 4; pt[0].pat_off = 19;
    n = buildMod(modbuf, 1, sl[0].base, 0x4000, 0, 0x40, 0x80, pt, 2, pool, 20, 0x100);
    CHECK(ctrdkModParse(modbuf, n, &mi) == CTRDK_E_PATCH, "pattern outside the pool");

    /* flag files and names */
    CHECK(ctrdkEffectiveMode(CTRDK_MODE_ON, 0) == CTRDK_MODE_DRY && ctrdkEffectiveMode(CTRDK_MODE_ON, 1) == CTRDK_MODE_ON &&
          ctrdkEffectiveMode(CTRDK_MODE_DRY, 0) == CTRDK_MODE_DRY && ctrdkEffectiveMode(CTRDK_MODE_OFF, 1) == CTRDK_MODE_OFF, "on needs A0_VERIFIED");
    CHECK(ctrdkParseFlag("on", 2) == CTRDK_MODE_ON && ctrdkParseFlag("ON\n", 3) == CTRDK_MODE_ON, "on");
    CHECK(ctrdkParseFlag("dry", 3) == CTRDK_MODE_DRY && ctrdkParseFlag("", 0) == CTRDK_MODE_DRY && ctrdkParseFlag("banana", 6) == CTRDK_MODE_DRY, "dry, empty and unknown = dry");
    CHECK(ctrdkParseFlag("off", 3) == CTRDK_MODE_OFF && ctrdkParseFlag("on off", 6) == CTRDK_MODE_OFF && ctrdkParseFlag("on dry", 6) == CTRDK_MODE_DRY, "off wins over dry wins over on");
    char nm[32];
    CHECK(ctrdkModFlagName("debug.ctrdkmod", nm, sizeof(nm)) && !strcmp(nm, "debug"), "name");
    CHECK(!ctrdkModFlagName("../x.ctrdkmod", nm, sizeof(nm)) && !ctrdkModFlagName("a.b.ctrdkmod", nm, sizeof(nm)) && !ctrdkModFlagName("debug.bin", nm, sizeof(nm)) &&
          !ctrdkModFlagName(".ctrdkmod", nm, sizeof(nm)) && !ctrdkModFlagName("Debug.ctrdkmod", nm, sizeof(nm)), "bad names refused");
}

static void testIdlePlanner(void)
{
    /* synthetic Kernel9 image at 0x08006000: a loop around a WFI */
    u32 base = 0x08006000u, img[64];
    for(int i = 0; i < 64; i++) img[i] = 0xE1A00000u;           /* nop (mov r0, r0) */
    const u32 WFI = 0xEE070F90u;                                 /* mcr p15,0,r0,c7,c0,4 */
    img[10] = 0xE3A01001u;                                       /* mov r1,#1 */
    img[11] = WFI;
    img[12] = 0xE2511001u;                                       /* subs r1, r1, #1 (PC independent) */
    img[13] = 0x1AFFFFFBu;                                       /* bne back to word 8 */
    u32 tramp = 0x01FF8E00u, stub = 0x01FF8F00u;
    CtrdkIdlePlan p;
    u32 rej = 0;
    CHECK(ctrdkIsWfi(WFI) && !ctrdkIsWfi(0xEE07FF90u) && !ctrdkIsWfi(0xEE070F91u), "WFI decode");
    int rc = ctrdkPlanIdle(img, base, sizeof(img), tramp, stub, &p, &rej);
    CHECK(rc == 0 && p.window == 0 && p.site == base + 44 && p.entry == base + 44 && p.nWfi == 1 && p.nLoop == 1, "window 0 planned rc=%d", rc);
    CHECK(p.nt[0] == WFI && p.nt[1] == img[12] && p.nt[2] == WD_LDR_PC_PCM4 && p.nt[3] == base + 44 + 8 && p.returnTarget == base + 52, "window 0 trampoline");
    u32 work[64], t[8];
    memcpy(work, img, sizeof(img));
    rc = ctrdkInstallIdle(work, base, sizeof(work), t, tramp, stub, &p);
    CHECK(rc == 0 && work[11] == WD_LDR_PC_PCM4 && work[12] == stub && t[0] == WFI && t[1] == img[12] && t[3] == base + 52 && t[4] == 0, "install writes two words at the WFI and the trampoline");
    for(int i = 0; i < 64; i++) if(i != 11 && i != 12) CHECK(work[i] == img[i], "word %d untouched", i);

    /* word after the WFI is a plain B: window 1 */
    memcpy(work, img, sizeof(img));
    work[12] = 0xEA000010u;                                      /* b +0x40 */
    rc = ctrdkPlanIdle(work, base, sizeof(work), tramp, stub, &p, &rej);
    u32 tgt;
    wdDecodeB(base + 48, work[12], &tgt);
    CHECK(rc == 0 && p.window == 1 && p.ntWords == 3 && p.nt[1] == WD_LDR_PC_PCM4 && p.nt[2] == tgt, "window 1: unconditional B relocated as an absolute jump");

    /* next word is PC dependent (conditional B): window 2 with the previous word */
    memcpy(work, img, sizeof(img));
    work[12] = 0x1A000001u;                                      /* bne */
    rc = ctrdkPlanIdle(work, base, sizeof(work), tramp, stub, &p, &rej);
    CHECK(rc == 0 && p.window == 2 && p.entry == base + 40 && p.nt[0] == work[10] && p.nt[1] == WFI && p.nt[3] == base + 48 && (rej & 3), "window 2: (prev, WFI), refused mask 0x%X", rej);

    /* second displaced word is a jump target: refused */
    memcpy(work, img, sizeof(img));
    work[20] = 0xEA000000u | (((base + 48 - (base + 80 + 8)) >> 2) & 0xFFFFFF);   /* b to word 12 */
    work[12] = 0x1A000001u;
    rc = ctrdkPlanIdle(work, base, sizeof(work), tramp, stub, &p, &rej);
    CHECK(rc == 0 && p.window == 2, "window 0 refused because word 12 is a branch target, window 2 used (rc %d)", rc);
    work[19] = 0xEA000000u | (((base + 44 - (base + 76 + 8)) >> 2) & 0xFFFFFF);   /* b to the WFI itself: window 2 refused too */
    rc = ctrdkPlanIdle(work, base, sizeof(work), tramp, stub, &p, &rej);
    CHECK(rc == -4, "both windows have a jump target: refused (rc %d)", rc);

    /* no loop around the WFI, two loops */
    memcpy(work, img, sizeof(img));
    work[13] = 0xE1A00000u;
    CHECK(ctrdkPlanIdle(work, base, sizeof(work), tramp, stub, &p, &rej) == -1 && p.nWfi == 1 && p.nLoop == 0, "no loop: no site");
    memcpy(work, img, sizeof(img));
    work[30] = WFI; work[31] = 0xE2511001u; work[32] = 0x1AFFFFFBu;
    CHECK(ctrdkPlanIdle(work, base, sizeof(work), tramp, stub, &p, &rej) == -2 && p.nLoop == 2 && p.nTight == 0, "two WFI loops, none tight: refused");

    /* first real A0 dry boot: a sleep-path WFI with a loop and the idle thread "wfi; b wfi": the tight one is chosen */
    work[30] = 0xE1A00000u; work[31] = 0xE1A00000u; work[32] = 0xE1A00000u;
    work[40] = WFI; work[41] = 0xEAFFFFFDu;                      /* b back to word 40 */
    rc = ctrdkPlanIdle(work, base, sizeof(work), tramp, stub, &p, &rej);
    CHECK(rc == 0 && p.site == base + 160 && p.nWfi == 2 && p.nLoop == 2 && p.nTight == 1 && p.chosenTight == 1, "tight self-loop chosen among two loops (rc %d)", rc);
    CHECK(p.window == 1 && p.entry == base + 160 && p.ntWords == 3 && p.nt[0] == WFI && p.nt[1] == WD_LDR_PC_PCM4 && p.nt[2] == base + 160 && p.returnTarget == base + 160, "tight loop: window 1, trampoline WFI + jump back to the WFI");
    work[30] = WFI; work[31] = 0xEAFFFFFDu;                      /* second tight loop at word 30 */
    CHECK(ctrdkPlanIdle(work, base, sizeof(work), tramp, stub, &p, &rej) == -2 && p.nTight == 2, "two tight loops: refused");
    memcpy(work, img, sizeof(img));
    work[40] = WFI; work[41] = 0xEAFFFFFDu;                      /* only the tight one has a loop: unchanged old rule */
    work[13] = 0xE1A00000u;
    rc = ctrdkPlanIdle(work, base, sizeof(work), tramp, stub, &p, &rej);
    CHECK(rc == 0 && p.site == base + 160 && p.nLoop == 1 && p.chosenTight == 1, "one loop, tight");
    /* the chosen word still has to pass the jump target check */
    work[50] = 0xEA000000u | (((base + 164 - (base + 200 + 8)) >> 2) & 0xFFFFFF);   /* b to word 41, the second displaced word */
    rc = ctrdkPlanIdle(work, base, sizeof(work), tramp, stub, &p, &rej);
    CHECK(rc == -4 && (rej & (1u << 4)) && (rej & (1u << 5)), "jump target check still runs: window 1 (second word) and window 2 (the WFI is the target of its own b) refused (rc %d)", rc);
}

static void testScanner(void)
{
    setup();
    api.fcram_lo = FC_LO; api.fcram_hi = FC_HI;
    uint32_t good = FC_LO + 0x3A00000u;
    /* false matches: first 4 words only; all 8 but wrong self_phys; wrong version; correct but not page aligned */
    memset(fc + (0x1000 - 0), 0, 16);
    gw(FC_LO + 0x1000, A9L_MAGIC0); gw(FC_LO + 0x1004, A9L_MAGIC1); gw(FC_LO + 0x1008, A9L_MAGIC2); gw(FC_LO + 0x100C, A9L_MAGIC3);
    mkBlock(FC_LO + 0x20000, 0, 7);  BLK(FC_LO + 0x20000)->self_phys = FC_LO + 0x21000;           /* a copy at another address */
    mkBlock(FC_LO + 0x30000, 0, 7);  BLK(FC_LO + 0x30000)->version = (2u << 16);                  /* other major version */
    mkBlock(FC_LO + 0x40000, 0, 7);  BLK(FC_LO + 0x40000)->magic[7] ^= 1;                        /* NOT word wrong */
    mkBlock(good, A9L_F_RECORDER, 77);
    blkBase = good;
    idleUntilAttached(20000);
    CHECK(S.block == good && S.gen == 77, "found the real block at 0x%08X (got 0x%08X) after %u passes", good, S.block, S.scanPasses);
    CHECK(violations == 0, "no cache rule violation while scanning (%u)", violations);

    /* the scan is sliced: one idle call never reads more than the budget allows */
    setup();
    mkBlock(good, 0, 5); blkBase = good;
    uint32_t before = nLoads;
    dbgIdle(&S, BUDGET);
    CHECK(S.block == 0 && nLoads - before < 400, "one idle slice: %u loads, no find yet", nLoads - before);
    idleUntilAttached(20000);
    CHECK(S.block == good, "found over many slices");
    uint32_t alive0 = BLK(good)->a9_alive;
    tickN(3);
    CHECK(BLK(good)->a9_alive == alive0 + 3 && BLK(good)->a9_version == CTRDK_LOADER_VERSION && BLK(good)->a9_ticks_per_ms == 1047, "status mirrors: alive %u", BLK(good)->a9_alive);
    CHECK(BLK(good)->module[0].id == A9L_MOD_DEBUG && BLK(good)->module[0].version == DBG_MOD_VERSION, "module slot taken");

    /* tick is bounded */
    nLoads = nStores = 0;
    tickN(1);
    CHECK(nLoads <= 40 && nStores <= 24, "tick: %u loads, %u stores", nLoads, nStores);

    /* stale generation: the game restarts and publishes the block again with a new generation at the same address */
    BLK(good)->generation = 78; epoch++;
    tickN(1);
    CHECK(S.block == 0 && S.hint == good, "generation changed: detached");
    idleN(1);
    CHECK(S.block == good && S.gen == 78, "re-attached at the hint with the new generation");

    /* magic cleared by the exit controller: no action, scan finds nothing */
    BLK(good)->magic[0] = 0; epoch++;
    tickN(1);
    CHECK(S.block == 0, "magic cleared: detached");
    uint32_t stores = nStores;
    tickN(200);
    idleN(5);
    tickN(3);
    CHECK(S.block == 0 && nReboot == 0, "nothing attached, nothing dumped");
    (void)stores;
    /* a new block elsewhere (new process) is found again */
    uint32_t good2 = FC_LO + 0x1234000u;
    mkBlock(good2, 0, 79);
    blkBase = good2;
    tickN(120);
    idleUntilAttached(30000);
    CHECK(S.block == good2 && S.gen == 79, "new process: found at the new address");
    CHECK(violations == 0, "no violations (%u)", violations);
}

static void testRingDrain(void)
{
    setup();
    uint32_t b = FC_LO + 0x100000u, ring = FC_LO + 0x200000u, oring = FC_LO + 0x300000u;
    mkBlock(b, A9L_F_RECORDER, 1); blkBase = b;
    GRing in, out;
    mkRing(&in, b, 0, ring, 4096);
    mkRing(&out, b, 1, oring, 4096);
    idleUntilAttached(20000);
    CHECK(S.block == b, "attached");
    tickN(2);

    /* 16-byte records fill the ring: 4096 / 20 bytes with wraps and PAD records; drain keeps up in bursts */
    uint32_t ne = 0;
    uint32_t id = 1;
    for(int burst = 0; burst < 30; burst++)
    {
        for(int k = 0; k < 30; k++, id++)
        {
            gLog(&in, id, 0x1000 + id, id * 3);
            ne += 5;
        }
        idleN(6);
    }
    idleN(6);
    uint32_t fill = dbgHistFill(&S);
    CHECK(fill == ne * 4 || S.hTail != 0, "history fill %u (expected %u until the ring wrapped)", fill, ne * 4);
    CHECK(S.inTail == in.head && BLK(b)->in_ring.tail == in.head, "tail follows the head and is mirrored (tail 0x%X head 0x%X)", S.inTail, in.head);
    CHECK(S.inErrors == 0 && S.inRecords == 900, "900 records seen, no errors (%u, %u)", S.inRecords, S.inErrors);
    /* the history holds the newest records, in order, PAD records skipped */
    uint32_t pos = S.hTail, nr = 0, first = 0;
    while(pos != S.hHead)
    {
        uint32_t t, sz = dbgHistEntry(&S, pos, &t);
        CHECK(sz != 0, "history entry valid");
        if(sz == 0) break;
        if(t != A9L_R_PAD) { if(nr == 0) first = dbgHistWord(&S, pos, 1); CHECK(dbgHistWord(&S, pos, 1) == first + nr, "record %u in sequence", nr); nr++; }
        pos += sz;
    }
    CHECK(nr > 100 && nr < 900 && first + nr - 1 == 900, "newest records kept (the 8 KB history wrapped): %u records, ids %u..%u", nr, first, first + nr - 1);

    /* 12 byte records: after 341 of them 4 bytes remain at the ring end, too few for a PAD header. The game's writer
       skips them (head += 4), the reader must do the same. */
    setup();
    mkBlock(b, A9L_F_RECORDER, 1); blkBase = b;
    mkRing(&in, b, 0, ring, 4096);
    idleUntilAttached(20000); tickN(1);
    for(uint32_t i = 1; i <= 346; i++)
    {
        uint32_t pay[1] = { i * 11 };
        gPut(&in, A9L_R_LOG, i, pay, 4);
        if(i % 40 == 0) idleN(5);
    }
    idleN(8);
    CHECK(in.head == 4096 + 5 * 12 + 4 - 4 + 4 - 4 || in.head > 4096, "the writer passed the ring end (head %u)", in.head);
    CHECK(S.inErrors == 0 && S.inRecords == 346 && S.inTail == in.head, "4 byte gap skipped: %u records, %u errors, tail 0x%X head 0x%X", S.inRecords, S.inErrors, S.inTail, in.head);

    /* corrupt record: dropped, counted, resynchronised */
    setup();
    mkBlock(b, A9L_F_RECORDER, 1); blkBase = b;
    mkRing(&in, b, 0, ring, 4096);
    idleUntilAttached(20000); tickN(1);
    gw(ring, A9L_R_LOG | (6u << 16)); in.head = 32; BLK(b)->in_ring.head = 32; epoch++;       /* size 6: not a multiple of 4 */
    idleN(3);
    CHECK(S.inErrors == 1 && S.inTail == 32 && dbgHistFill(&S) == 0, "corrupt size: counted, ring resynchronised");
    BLK(b)->in_ring.head = S.inTail + 50000; epoch++;                                           /* head more than a ring ahead */
    idleN(3);
    CHECK(S.inErrors == 2 && S.inTail == S.inTail, "writer index nonsense: resync");
    CHECK(violations == 0, "no violations (%u)", violations);
}

static void testStats(void)
{
    setup();
    uint32_t b = FC_LO + 0x100000u, ring = FC_LO + 0x200000u, oring = FC_LO + 0x300000u;
    mkBlock(b, A9L_F_STATS, 1); blkBase = b;
    GRing in, out;
    mkRing(&in, b, 0, ring, 4096);
    mkRing(&out, b, 1, oring, 4096);
    idleUntilAttached(20000);
    tickN(2);
    for(int i = 0; i < 90; i++) { gFrame(&in, i, 16.0 + (i % 9) * 0.1); idleN(1); }
    for(int i = 0; i < 9; i++) { gFrame(&in, 100 + i, 20.5); idleN(1); }
    gFrame(&in, 200, 40.0); idleN(2);
    A9lStats st;
    dbgStatsFinish(&S, &st);
    CHECK(st.frames == 100 && st.frame_hist[16] == 90 && st.frame_hist[20] == 9 && st.frame_hist[31] == 1, "histogram: %u frames, bins 16:%u 20:%u 31:%u", st.frames, st.frame_hist[16], st.frame_hist[20], st.frame_hist[31]);
    CHECK(st.p50_us == 16550 && st.p95_us == 20500 && st.p99_us == 20944, "percentiles %u %u %u", st.p50_us, st.p95_us, st.p99_us);
    CHECK(st.max_us >= 39990 && st.max_us <= 40010, "max %u", st.max_us);
    CHECK(st.stage_sum_us[0] > 1600000 && st.stage_max_us[0] == st.max_us, "stage 0 sum %u", st.stage_sum_us[0]);
    CHECK(dbgTicksToUs(268111856u) >= 999990 && dbgTicksToUs(268111856u) <= 1000010, "ticks to us: %u", dbgTicksToUs(268111856u));
    CHECK(dbgUsToBin(999) == 0 && dbgUsToBin(1000) == 1 && dbgUsToBin(30999) == 30 && dbgUsToBin(31000) == 31 && dbgUsToBin(5000000) == 31 && dbgUsToBin(16999) == 16, "bin edges");
    A9lStats e;
    memset(&e, 0, sizeof(e));
    CHECK(dbgPct(&e, 50) == 0, "no frames: percentile 0");
    e.frame_hist[5] = 1; e.max_us = 5400;
    CHECK(dbgPct(&e, 99) == 5500, "one frame in bin 5: middle of the bin (%u)", dbgPct(&e, 99));

    /* request: STATS report into the out-ring, window reset, ack last */
    BLK(b)->req_op = A9L_OP_STATS; BLK(b)->req_seq = 1; epoch++;
    idleN(3);
    CHECK(BLK(b)->ack_seq == 1 && BLK(b)->ack_result == 1, "stats request acknowledged");
    uint32_t w0 = gr(oring);
    CHECK((w0 & 0xFFFF) == A9L_R_STATS && (w0 >> 16) == 8 + sizeof(A9lStats), "stats record in the out-ring (0x%08X)", w0);
    A9lStats rep;
    memcpy(&rep, fc + (oring + 8 - FC_LO), sizeof(rep));
    CHECK(rep.frames == 100 && rep.p95_us == 20500 && rep.frame_hist[16] == 90, "report content");
    CHECK(S.st.frames == 0, "window reset after the report");
    CHECK(BLK(b)->out_ring.head == 8 + sizeof(A9lStats), "out-ring head published");
    CHECK(violations == 0, "no violations (%u)", violations);
}

static void testGuard(void)
{
    setup();
    uint32_t b = FC_LO + 0x100000u, tab = FC_LO + 0x400000u, data = FC_LO + 0x500000u;
    mkBlock(b, A9L_F_HEAPAUDIT, 1); blkBase = b;
    for(int i = 0; i < 100; i++) { gw(tab + 8 * i, data + 16 * i); gw(tab + 8 * i + 4, 0xFEEDF00Du + i); gw(data + 16 * i, 0xFEEDF00Du + i); }
    gw(tab + 8 * 100, 0xDEAD0000u); gw(tab + 8 * 100 + 4, 5);       /* garbage entry outside FCRAM: ignored */
    BLK(b)->guard_phys = tab; BLK(b)->guard_count = 101; BLK(b)->guard_seq = 1; epoch++;
    idleUntilAttached(20000);
    tickN(1);
    idleN(30);
    CHECK(S.gPasses >= 1 && !S.gBad && BLK(b)->a9_action == A9L_ACT_NONE, "clean table: no finding after %u passes", S.gPasses);
    gw(data + 16 * 42, 0xBAD0BAD0u);
    tickN(25);                                  /* the 16 bit clock covers 62 ms per step: advance in ticks */
    idleN(30);
    tickN(1);
    CHECK(S.gBad && BLK(b)->heap_bad_index == 42 && BLK(b)->heap_bad_value == 0xBAD0BAD0u && BLK(b)->a9_action == A9L_ACT_HEAP_BAD, "overrun found: index %u value 0x%08X action %u", BLK(b)->heap_bad_index, BLK(b)->heap_bad_value, BLK(b)->a9_action);
    gw(data + 16 * 42, 0xFEEDF00Du + 42);
    BLK(b)->guard_seq = 2; epoch++;                                   /* the game changed the table: rescan, finding cleared */
    idleN(30);
    tickN(1);
    CHECK(!S.gBad && BLK(b)->a9_action == A9L_ACT_NONE, "table change: rescanned from 0, clear");
    /* count clamp and invalid table */
    BLK(b)->guard_count = 0xFFFFFFFFu; BLK(b)->guard_seq = 3; epoch++;
    idleN(10);
    BLK(b)->guard_phys = 0x12345678u; BLK(b)->guard_count = 10; BLK(b)->guard_seq = 4; epoch++;
    idleN(10);
    CHECK(violations == 0, "invalid table: no access outside FCRAM, no violation (%u)", violations);
    /* flag off: no scan */
    BLK(b)->flags = 0; BLK(b)->guard_phys = tab; BLK(b)->guard_count = 100; BLK(b)->guard_seq = 5; epoch++;
    gw(data, 1);
    idleN(10);
    CHECK(!S.gBad, "HEAPAUDIT off: no scan");
}

static void testHangDecision(void)
{
    DbgHang h;
    uint32_t hb[4] = { 1, 1, 0, 1 };
    dbgHangInit(&h, 0);
    CHECK(!dbgHangEval(&h, 0, hb, 0, 3000), "t=0: just seen");
    CHECK(!dbgHangEval(&h, 2999, hb, 0, 3000), "stale for 2999 ms: no");
    CHECK(!dbgHangEval(&h, 3000, hb, 0, 3000), "stale for exactly the limit: no");
    CHECK(dbgHangEval(&h, 3001, hb, 0, 3000), "stale for more than the limit: hang");
    hb[1] = 2;
    CHECK(!dbgHangEval(&h, 3002, hb, 0, 3000), "one role advanced: no hang");
    CHECK(!dbgHangEval(&h, 6000, hb, 0, 3000), "advanced at 3002, 2998 ms ago");
    CHECK(dbgHangEval(&h, 6003, hb, 0, 3000), "all stale again");
    /* PAUSED: never a hang, and the clock restarts at the resume */
    CHECK(!dbgHangEval(&h, 20000, hb, A9L_F_PAUSED, 3000), "paused");
    CHECK(!dbgHangEval(&h, 22000, hb, 0, 3000), "resume: the limit starts again");
    CHECK(dbgHangEval(&h, 25100, hb, 0, 3000), "3.1 s after the resume");
    /* unused roles (0) do not count; no used role: never a hang */
    uint32_t none[4] = { 0, 0, 0, 0 };
    dbgHangInit(&h, 0);
    CHECK(!dbgHangEval(&h, 100000, none, 0, 3000), "no role in use: no hang");
    uint32_t one[4] = { 0, 0, 0, 77 };
    dbgHangInit(&h, 0);
    dbgHangEval(&h, 0, one, 0, 3000);
    CHECK(dbgHangEval(&h, 4000, one, 0, 3000), "only the audio role in use and stale: hang");
    /* limit clamp: 0 = 3000, tiny = 500 */
    dbgHangInit(&h, 0);
    dbgHangEval(&h, 0, one, 0, 0);
    CHECK(!dbgHangEval(&h, 2900, one, 0, 0) && dbgHangEval(&h, 3100, one, 0, 0), "limit 0 = 3000 ms");
    dbgHangInit(&h, 0);
    dbgHangEval(&h, 0, one, 0, 10);
    CHECK(!dbgHangEval(&h, 400, one, 0, 10) && dbgHangEval(&h, 600, one, 0, 10), "limit clamped up to 500 ms");
    /* role starts at 0 (unused), becomes used with a new value: counts as a change */
    uint32_t zero[4] = { 0 }, nz[4] = { 5, 0, 0, 0 };
    dbgHangInit(&h, 0);
    dbgHangEval(&h, 0, zero, 0, 1000);
    CHECK(!dbgHangEval(&h, 5000, nz, 0, 1000) && !dbgHangEval(&h, 5900, nz, 0, 1000) && dbgHangEval(&h, 6100, nz, 0, 1000), "role becomes used later");
}

static void testHangEndToEnd(void)
{
    uint32_t b = FC_LO + 0x100000u;
    /* DRY: status only */
    setup();
    mkBlock(b, A9L_F_HANG_DRY, 1); blkBase = b;
    BLK(b)->hang_limit_ms = 1000; BLK(b)->heartbeat[0] = 1; BLK(b)->heartbeat[1] = 1; BLK(b)->heartbeat[3] = 1; epoch++;
    idleUntilAttached(20000);
    tickN(10);
    CHECK(BLK(b)->a9_action == A9L_ACT_NONE && nReboot == 0, "heartbeats stale for 0.1 s: nothing");
    tickN(100);
    CHECK(BLK(b)->a9_action == A9L_ACT_HANG_SEEN && nReboot == 0 && dumpStores == 0, "DRY: status only, no dump, no reboot (action %u)", BLK(b)->a9_action);
    BLK(b)->heartbeat[1] = 2; epoch++;
    tickN(2);
    CHECK(BLK(b)->a9_action == A9L_ACT_NONE, "a heartbeat advanced: back to none");
    /* DRY with PAUSED */
    BLK(b)->flags = A9L_F_HANG_DRY | A9L_F_PAUSED; epoch++;
    tickN(400);
    CHECK(BLK(b)->a9_action == A9L_ACT_NONE, "paused: no hang");
    /* TEST_HANG request */
    BLK(b)->flags = A9L_F_HANG_DRY; BLK(b)->heartbeat[0] = 9; BLK(b)->req_op = A9L_OP_TEST_HANG; BLK(b)->req_seq = 5; epoch++;
    idleN(2);
    tickN(1);
    CHECK(BLK(b)->a9_action == A9L_ACT_HANG_SEEN && BLK(b)->ack_seq == 5 && nReboot == 0 && dumpStores == 0, "TEST_HANG reports, never dumps");
    tickN(300);
    CHECK(nReboot == 0, "still no reboot");

    /* both flags: DRY wins */
    setup();
    mkBlock(b, A9L_F_HANG_DRY | A9L_F_HANG_DUMP, 1); blkBase = b;
    BLK(b)->hang_limit_ms = 1000; BLK(b)->heartbeat[0] = 1; epoch++;
    idleUntilAttached(20000);
    tickN(150);
    CHECK(BLK(b)->a9_action == A9L_ACT_HANG_SEEN && nReboot == 0 && dumpStores == 0, "DRY and DUMP set: DRY wins");

    /* DUMP only */
    setup();
    mkBlock(b, A9L_F_HANG_DUMP | A9L_F_RECORDER, 1); blkBase = b;
    BLK(b)->hang_limit_ms = 1000; BLK(b)->heartbeat[0] = 1; BLK(b)->frame = 1234;
    epoch++;
    idleUntilAttached(20000);
    tickN(50);
    CHECK(nReboot == 0 && dumpStores == 0, "not yet");
    tickN(60);
    CHECK(nReboot == 1 && nFlush == 1 && dumpStores > 0 && BLK(b)->a9_action == A9L_ACT_DUMPED, "DUMP: dumped once, cache flushed, reboot requested (reboot %u flush %u action %u)", nReboot, nFlush, BLK(b)->a9_action);
    tickN(5);
    CHECK(nReboot == 1, "no second dump");
}

/* Luma v13.5 arm9/source/types.h ExceptionDumpHeader, copied verbatim for the byte-exact comparison */
typedef struct
{
    u32 magic[2];
    uint16_t versionMinor, versionMajor;

    uint16_t processor, core;
    u32 type;

    u32 totalSize;
    u32 registerDumpSize;
    u32 codeDumpSize;
    u32 stackDumpSize;
    u32 additionalDataSize;
} LumaExceptionDumpHeader;

static void testDump(void)
{
    _Static_assert(sizeof(DbgLumaDumpHdr) == sizeof(LumaExceptionDumpHeader), "header size");
    CHECK(offsetof(DbgLumaDumpHdr, magic) == offsetof(LumaExceptionDumpHeader, magic) && offsetof(DbgLumaDumpHdr, versionMinor) == offsetof(LumaExceptionDumpHeader, versionMinor) &&
          offsetof(DbgLumaDumpHdr, versionMajor) == offsetof(LumaExceptionDumpHeader, versionMajor) && offsetof(DbgLumaDumpHdr, processor) == offsetof(LumaExceptionDumpHeader, processor) &&
          offsetof(DbgLumaDumpHdr, core) == offsetof(LumaExceptionDumpHeader, core) && offsetof(DbgLumaDumpHdr, type) == offsetof(LumaExceptionDumpHeader, type) &&
          offsetof(DbgLumaDumpHdr, totalSize) == offsetof(LumaExceptionDumpHeader, totalSize) && offsetof(DbgLumaDumpHdr, registerDumpSize) == offsetof(LumaExceptionDumpHeader, registerDumpSize) &&
          offsetof(DbgLumaDumpHdr, codeDumpSize) == offsetof(LumaExceptionDumpHeader, codeDumpSize) && offsetof(DbgLumaDumpHdr, stackDumpSize) == offsetof(LumaExceptionDumpHeader, stackDumpSize) &&
          offsetof(DbgLumaDumpHdr, additionalDataSize) == offsetof(LumaExceptionDumpHeader, additionalDataSize), "every field at Luma's offset");
    CHECK(sizeof(LumaExceptionDumpHeader) == 40, "Luma header is 40 bytes");

    DbgDumpLayout L;
    dbgDumpLayout(100, 200, &L);
    CHECK(L.regOff == 40 && L.extraOff == 40 + 68 && L.blockOff == 108 + 32 && L.crashOff == 140 + 512 && L.histOff == 652 + 100 && L.total == 752 + 200, "layout offsets (total %u)", L.total);

    /* a real dump on the fake FCRAM; the crash ring lies INSIDE the dump area (overlap), the block lies there too */
    setup();
    uint32_t b = DBG_DUMP_BASE + 0x2000u, ring = FC_LO + 0x200000u, crash = DBG_DUMP_BASE + 0x400u;
    mkBlock(b, A9L_F_HANG_DUMP | A9L_F_RECORDER, 1);
    blkBase = b;
    BLK(b)->hang_limit_ms = 1000; BLK(b)->heartbeat[0] = 1; BLK(b)->frame = 4321;
    BLK(b)->crash_phys = crash; BLK(b)->crash_size = 1024;
    for(uint32_t i = 0; i < 256; i++) gw(crash + 4 * i, 0xC0DE0000u + i);
    GRing in, out;
    mkRing(&in, b, 0, ring, 4096);
    mkRing(&out, b, 1, FC_LO + 0x300000u, 4096);
    idleUntilAttached(20000);
    tickN(2);
    for(uint32_t i = 1; i <= 400; i++) { gLog(&in, i, 0x2000 + i, i * 5); if(i % 20 == 0) idleN(6); }
    idleN(8);
    uint32_t histFill = dbgHistFill(&S);
    CHECK(histFill > 3000, "history has more than DBG_DUMP_HIST_MAX (%u)", histFill);
    tickN(200);
    CHECK(nReboot == 1 && nFlush == 1, "dump and reboot (%u, %u)", nReboot, nFlush);

    const uint8_t *d = fc + (DBG_DUMP_BASE - FC_LO);
    LumaExceptionDumpHeader h;
    memcpy(&h, d, sizeof(h));
    /* Luma's detectAndProcessExceptionDumps validation: both magic words and processor 9 or 11 */
    CHECK(h.magic[0] == 0xDEADC0DEu && h.magic[1] == 0xDEADCAFEu && (h.processor == 9 || h.processor == 11), "Luma validation passes");
    CHECK(h.processor == 9 && h.core == 0 && h.type == 3 && h.versionMajor == 1 && h.versionMinor == 3, "processor 9, type 3, version 1.3");
    CHECK(h.registerDumpSize == 68 && h.codeDumpSize == 0 && h.stackDumpSize == 0, "register dump 17 words, no code, no stack");
    const uint8_t *regs = d + sizeof(h), *stackDump = regs + h.registerDumpSize + h.codeDumpSize, *additional = stackDump + h.stackDumpSize;
    CHECK((uint32_t)(additional - d) == 108, "additional data at 108 (Luma: stackDump + stackDumpSize)");
    CHECK(h.totalSize == sizeof(h) + h.registerDumpSize + h.codeDumpSize + h.stackDumpSize + h.additionalDataSize, "totalSize = header + sections (Luma's formula)");
    A9lDumpHdr dk;
    memcpy(&dk, additional, sizeof(dk));
    CHECK(dk.magic[0] == A9L_DUMP_MAGIC0 && dk.magic[1] == A9L_DUMP_MAGIC1 && dk.version == 1 && dk.reason == A9L_ACT_DUMPED && dk.block_bytes == sizeof(A9lBlock) && dk.crash_bytes == 1024, "A9lDumpHdr");
    CHECK(h.totalSize == 108 + sizeof(dk) + dk.block_bytes + dk.crash_bytes + dk.history_bytes && h.additionalDataSize == sizeof(dk) + dk.block_bytes + dk.crash_bytes + dk.history_bytes, "total = exact bytes written (total %u)", h.totalSize);
    const A9lBlock *bc = (const A9lBlock *)(additional + sizeof(dk));
    CHECK(bc->magic[0] == A9L_MAGIC0 && bc->frame == 4321 && bc->self_phys == b && bc->hang_limit_ms == 1000, "A9lBlock copy (taken before the dump area was overwritten)");
    const uint32_t *cw = (const uint32_t *)(additional + sizeof(dk) + dk.block_bytes);
    int crashOk = 1;
    for(uint32_t i = 0; i < 256; i++) if(cw[i] != 0xC0DE0000u + i) crashOk = 0;
    CHECK(crashOk, "crash ring copied intact although the source overlapped the destination");
    CHECK(dk.history_bytes > 0 && dk.history_bytes <= DBG_DUMP_HIST_MAX && (dk.history_bytes % 20) == 0, "history bytes %u (<= %u, whole records)", dk.history_bytes, DBG_DUMP_HIST_MAX);
    const uint32_t *hw = (const uint32_t *)(additional + sizeof(dk) + dk.block_bytes + dk.crash_bytes);
    uint32_t nrec = dk.history_bytes / 20;
    int histOk = 1;
    for(uint32_t i = 0; i < nrec; i++)
    {
        uint32_t id = 400 - nrec + 1 + i;
        if(hw[5 * i] != (A9L_R_LOG | (20u << 16)) || hw[5 * i + 1] != id || hw[5 * i + 2] != 0x2000 + id || hw[5 * i + 4] != id * 5) histOk = 0;
    }
    CHECK(histOk && hw[5 * (nrec - 1) + 1] == 400, "the newest %u records, in order, ending with id 400", nrec);
    CHECK(violations == 0, "no violations (%u)", violations);
}

static void testRequests(void)
{
    setup();
    uint32_t b = FC_LO + 0x100000u, ring = FC_LO + 0x200000u, oring = FC_LO + 0x300000u;
    mkBlock(b, A9L_F_RECORDER, 1); blkBase = b;
    GRing in, out;
    mkRing(&in, b, 0, ring, 4096);
    mkRing(&out, b, 1, oring, 4096);
    idleUntilAttached(20000);
    tickN(2);
    for(uint32_t i = 1; i <= 100; i++) { gLog(&in, i, i, i); if(i % 25 == 0) idleN(6); }
    idleN(6);
    uint32_t fill = dbgHistFill(&S);
    CHECK(fill > 0, "history filled (%u)", fill);

    /* last 700 bytes: starts at a record boundary, 20 byte records: 700 -> 700 (35 records) */
    BLK(b)->req_arg[0] = 700; BLK(b)->req_op = A9L_OP_HISTORY; BLK(b)->req_seq = 3; epoch++;
    idleN(6);
    CHECK(BLK(b)->ack_seq == 3 && BLK(b)->ack_result == 700, "history request: %u bytes", BLK(b)->ack_result);
    uint32_t w0 = gr(oring);
    CHECK((w0 & 0xFFFF) == A9L_R_HISTORY && (w0 >> 16) == 8 + 700, "history record header 0x%08X", w0);
    CHECK(gr(oring + 8) == (A9L_R_LOG | (20u << 16)) && gr(oring + 12) == 100 - 35 + 1, "starts at record id %u", gr(oring + 12));
    CHECK(gr(oring + 8 + 700 - 16) == 100, "ends with record 100 (id %u)", gr(oring + 8 + 700 - 16));
    CHECK(BLK(b)->out_ring.head == 8 + 700 && S.outHead == 8 + 700, "out-ring head");
    /* game consumes; ask for more than there is */
    BLK(b)->out_ring.tail = S.outHead; BLK(b)->req_arg[0] = 100000; BLK(b)->req_seq = 4; epoch++;
    idleN(10);
    CHECK(BLK(b)->ack_seq == 4 && BLK(b)->ack_result == 2000, "all of the history: %u bytes", BLK(b)->ack_result);
    /* full out-ring: the request waits, nothing is lost, dropped counted */
    BLK(b)->req_arg[0] = 4000; BLK(b)->req_seq = 5; epoch++;
    uint32_t oldAck = BLK(b)->ack_seq;
    idleN(10);
    CHECK(BLK(b)->ack_seq == oldAck, "out-ring full: not acknowledged yet");
    BLK(b)->out_ring.tail = S.outHead; epoch++;
    idleN(20);
    CHECK(BLK(b)->ack_seq == 5, "acknowledged once the game drained the out-ring (ack %u)", BLK(b)->ack_seq);
    BLK(b)->req_op = 99; BLK(b)->req_seq = 6; epoch++;
    idleN(3);
    CHECK(BLK(b)->ack_seq == 6 && BLK(b)->ack_result == 0xFFFFFFFFu, "unknown op answered with an error");
    CHECK(violations == 0, "no violations (%u)", violations);
}

static void testStaleMirror(void)
{
    /* The game's cache clean can write back a stale copy of a line that holds ARM9-written words. The ARM9 keeps the
       truth in ARM9 RAM, never reads its own fields back, and rewrites the mirrors every tick. */
    setup();
    uint32_t b = FC_LO + 0x100000u, ring = FC_LO + 0x200000u, oring = FC_LO + 0x300000u;
    mkBlock(b, A9L_F_RECORDER | A9L_F_STATS, 1); blkBase = b;
    GRing in, out;
    mkRing(&in, b, 0, ring, 4096);
    mkRing(&out, b, 1, oring, 4096);
    idleUntilAttached(20000);
    tickN(2);
    for(uint32_t i = 1; i <= 30; i++) gLog(&in, i, i, i);
    for(uint32_t i = 0; i < 5; i++) gFrame(&in, i, 16.6);
    idleN(10);
    BLK(b)->req_op = A9L_OP_STATS; BLK(b)->req_seq = 1; epoch++;
    idleN(4);
    tickN(1);
    uint32_t tailGood = in.head, ackGood = 1, headGood = S.outHead, fillGood = dbgHistFill(&S);
    CHECK(BLK(b)->in_ring.tail == tailGood && BLK(b)->ack_seq == ackGood && BLK(b)->out_ring.head == headGood && headGood != 0, "mirrors are right before the stale write-back");
    uint32_t outHeadBefore = S.outHead, recs = S.inRecords;
    uint32_t alive = BLK(b)->a9_alive;

    /* the game writes back stale lines: tail 0, ack_seq 0, ack_result garbage, out head 0, a9_alive 0, history fill 0 */
    BLK(b)->in_ring.tail = 0; BLK(b)->ack_seq = 0; BLK(b)->ack_result = 0x77; BLK(b)->out_ring.head = 0; BLK(b)->out_ring.dropped = 9;
    BLK(b)->a9_alive = 0; BLK(b)->a9_history_fill = 0; BLK(b)->a9_action = 3; BLK(b)->heap_bad_index = 5; epoch++;
    idleN(6);                                       /* idle work with the stale block: it must not re-drain, re-answer, or reuse stale values */
    CHECK(S.inRecords == recs && S.inTail == tailGood, "stale tail: old records are not drained again");
    CHECK(dbgHistFill(&S) == fillGood, "stale tail: history unchanged (%u)", dbgHistFill(&S));
    CHECK(S.outHead == outHeadBefore && gr(oring + 0) != 0, "stale ack_seq: the stats request is not answered a second time");
    tickN(1);
    CHECK(BLK(b)->in_ring.tail == tailGood && BLK(b)->ack_seq == ackGood && BLK(b)->ack_result == 1 && BLK(b)->out_ring.head == headGood &&
          BLK(b)->out_ring.dropped == 0 && BLK(b)->a9_alive == alive + 1 && BLK(b)->a9_history_fill == fillGood && BLK(b)->a9_action == A9L_ACT_NONE && BLK(b)->heap_bad_index == 0,
          "one tick repairs every mirror (tail %u/%u ack %u head %u/%u alive %u/%u)", BLK(b)->in_ring.tail, tailGood, BLK(b)->ack_seq, BLK(b)->out_ring.head, headGood, BLK(b)->a9_alive, alive + 1);

    /* a new record after the stale write-back is drained from the private tail, not from the stale one */
    BLK(b)->in_ring.tail = 0; epoch++;
    gLog(&in, 99, 99, 99);
    idleN(4);
    CHECK(S.inRecords == recs + 1 && S.inTail == in.head, "new record drained exactly once (%u)", S.inRecords - recs);
    /* the next request uses the private ack state */
    BLK(b)->ack_seq = 0; BLK(b)->req_op = A9L_OP_TEST_HANG; BLK(b)->req_seq = 2; epoch++;
    idleN(3);
    tickN(1);
    CHECK(BLK(b)->ack_seq == 2 && BLK(b)->ack_result == 1, "request 2 answered, ack mirrored");
    CHECK(violations == 0, "no read of an own field, no store into a game field (%u violations)", violations);
}

static void testOwnWords(void)
{
    int same = 1;
    for(uint32_t off = 0; off < sizeof(A9lBlock); off += 4) if(dbgOwnWord(off) != blkOwnReadBad(off)) { same = 0; printf("own-word table differs at +0x%X\n", off); }
    CHECK(same, "dbgOwnWord agrees with the independent table of this test");
}

static void testOverrunStatus(void)
{
    setup();
    static CtrdkItcmTab tab;
    memset(&tab, 0, sizeof(tab));
    tab.n = 2; tab.m[0].id = A9L_MOD_PERF; tab.m[1].id = A9L_MOD_DEBUG; tab.m[1].tickOverruns = 3; tab.m[1].idleOverruns = 1000;
    api.tab = &tab;
    S.api = &api;
    uint32_t b = FC_LO + 0x100000u;
    mkBlock(b, A9L_F_RECORDER, 1); blkBase = b;
    idleUntilAttached(20000);
    tickN(2);
    CHECK(BLK(b)->module[0].status == (A9L_F_RECORDER | (3u << 16) | (255u << 24)), "overrun counters mirrored in module status (0x%08X)", BLK(b)->module[0].status);
    tab.m[1].dead = 1;
    tickN(1);
    CHECK((BLK(b)->module[0].status & 0x400) != 0, "dead flag mirrored");
    api.tab = 0;
}

static void testClean(void)
{
    /* every ARM9 store into the block is preceded by an invalidate of its line and followed by a clean */
    setup();
    uint32_t b = FC_LO + 0x100000u;
    mkBlock(b, 0, 1); blkBase = b;
    idleUntilAttached(20000);
    nClean = 0; nStores = 0;
    tickN(1);
    CHECK(nStores > 10 && nClean >= nStores - 1, "stores %u, cleans %u", nStores, nClean);
}

int main(void)
{
    fc = calloc(1, FC_HI - FC_LO);
    lineEpoch = calloc((FC_HI - FC_LO) >> 5, sizeof(uint32_t));
    if(!fc || !lineEpoch) { printf("out of memory\n"); return 2; }

    testModuleFormat();
    testIdlePlanner();
    testScanner();
    testRingDrain();
    testStats();
    testGuard();
    testHangDecision();
    testHangEndToEnd();
    testDump();
    testRequests();
    testStaleMirror();
    testOwnWords();
    testOverrunStatus();
    testClean();

    printf("ctrdk selftest: %d checks, %d failures\n", checks, fails);
    printf("ctrdk selftest: %s\n", fails == 0 ? "PASS" : "FAIL");
    return fails == 0 ? 0 : 1;
}
