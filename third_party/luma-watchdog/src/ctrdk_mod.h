/* ctrdk-loader (GPLv3). Part of the modified Luma3DS build in third_party/luma-watchdog: MODIFIED VERSION, NOT the
   original Luma3DS; do not report problems with it to the Luma3DS authors. See LICENSE-GPLv3.

   The .ctrdkmod module file format and the pure loader logic: header parse and refusal rules, CRC32, slot check,
   allocator, Kernel9 pattern patches, flag file modes, file name rules. No Luma dependency: build.sh copies this file
   into the Luma tree and the host self-test (selftest/ctrdk_selftest.c) compiles the very same file.

   File layout (little endian):
       0            CtrdkModHdr (64 bytes)
       64           CtrdkModPatch[patch_count] (16 bytes each)
       64+16*pc     patch pool (patch_pool_bytes): pattern and replacement bytes
       ...          code image (code_size bytes): loaded to load_addr, entry offsets are relative to it
   crc32 = CRC-32 (IEEE, as zlib) of the whole file with the crc32 field read as 0. */
#ifndef CTRDK_MOD_H
#define CTRDK_MOD_H

#include <stdint.h>
#include <string.h>
#include "ctrdk_api.h"

#define CTRDK_MOD_MAGIC    0x4D4B4443u      /* "CDKM" */
#define CTRDK_MOD_FMT      1u
#define CTRDK_MOD_HDR_SIZE 64u
#define CTRDK_MOD_NONE     0xFFFFFFFFu      /* entry offset: not provided */
#define CTRDK_MOD_MAX_PATCHES 16u
#define CTRDK_MOD_MAX_POOL    4096u
#define CTRDK_MOD_MAX_CODE    0x00100000u
#define CTRDK_MOD_MAX_PAT_LEN 256u

typedef struct CtrdkModHdr {
    uint32_t magic;
    uint16_t fmt_version;
    uint16_t hdr_size;
    uint32_t module_id;         /* A9L_MOD_* */
    uint32_t module_version;
    uint32_t load_addr;         /* link address = slot base */
    uint32_t code_size;         /* bytes of the code image (multiple of 4) */
    uint32_t ram_bytes;         /* ARM9 RAM the module needs from load_addr, code + bss (>= code_size) */
    uint32_t itcm_bytes;        /* ITCM request (v1: must be 0) */
    uint32_t entry_init;        /* offsets from load_addr; CTRDK_MOD_NONE = not provided */
    uint32_t entry_tick;
    uint32_t entry_idle;
    uint32_t tick_budget_us;    /* 0 = default */
    uint32_t idle_budget_us;    /* 0 = default */
    uint32_t patch_count;
    uint32_t patch_pool_bytes;
    uint32_t crc32;
} CtrdkModHdr;

typedef struct CtrdkModPatch {
    uint16_t pat_len;           /* bytes to find in Kernel9 (4..256); must match exactly once */
    uint16_t rep_len;           /* bytes written (multiple of 4) */
    int16_t  rep_at;            /* write at match start + rep_at (multiple of 4, >= 0, rep_at + rep_len <= pat_len) */
    uint16_t flags;             /* 0 */
    uint32_t pat_off;           /* into the pool */
    uint32_t rep_off;
} CtrdkModPatch;

_Static_assert(sizeof(CtrdkModHdr) == CTRDK_MOD_HDR_SIZE, "CtrdkModHdr layout");
_Static_assert(sizeof(CtrdkModPatch) == 16, "CtrdkModPatch layout");

/* refusal reasons */
enum {
    CTRDK_E_OK = 0, CTRDK_E_SHORT, CTRDK_E_MAGIC, CTRDK_E_FMT, CTRDK_E_HDRSIZE, CTRDK_E_SIZE, CTRDK_E_CRC,
    CTRDK_E_ID, CTRDK_E_BUDGET, CTRDK_E_ALIGN, CTRDK_E_ENTRY, CTRDK_E_RAM, CTRDK_E_ITCM, CTRDK_E_PATCH,
    CTRDK_E_SLOT, CTRDK_E_OVERLAP, CTRDK_E_FULL, CTRDK_E_DUP, CTRDK_E_NOMATCH, CTRDK_E_MULTI, CTRDK_E_FREE
};

static inline const char *ctrdkErrName(int e)
{
    static const char *const n[] = { "ok", "file too short", "bad magic", "unknown format version", "bad header size",
        "file size does not match the header", "bad CRC32", "unknown module id", "budget out of range", "bad alignment",
        "bad entry offset", "bad RAM request", "ITCM request not grantable", "bad patch table",
        "load address or size does not fit the module's slot", "overlaps another module", "no free module entry",
        "module id already loaded", "Kernel9 pattern not found", "Kernel9 pattern found more than once",
        "slot is not inside the ARM9 RAM ranges computed from this firmware" };
    return (e >= 0 && (unsigned)e < sizeof(n) / sizeof(n[0])) ? n[e] : "?";
}

/* ---- CRC32 ---- */
static inline uint32_t ctrdkCrc32(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for(uint32_t i = 0; i < n; i++)
    {
        c ^= p[i];
        for(int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

/* CRC of a file image with the header crc32 field (offset 60) read as 0 */
static inline uint32_t ctrdkModFileCrc(const uint8_t *f, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for(uint32_t i = 0; i < n; i++)
    {
        uint8_t b = (i >= 60 && i < 64) ? 0 : f[i];
        c ^= b;
        for(int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

/* ---- slot table ---- */
typedef struct { uint32_t id, base, size; } CtrdkSlot;

#define CTRDK_NSLOTS 2u
static inline const CtrdkSlot *ctrdkSlots(void)
{
    static const CtrdkSlot s[CTRDK_NSLOTS] = {
        { 1u /* A9L_MOD_DEBUG */, CTRDK_SLOT_DEBUG_BASE, CTRDK_SLOT_DEBUG_SIZE },
        { 2u /* A9L_MOD_PERF */,  CTRDK_SLOT_PERF_BASE,  CTRDK_SLOT_PERF_SIZE },
    };
    return s;
}

static inline const CtrdkSlot *ctrdkSlotFor(uint32_t id)
{
    const CtrdkSlot *s = ctrdkSlots();
    for(uint32_t i = 0; i < CTRDK_NSLOTS; i++) if(s[i].id == id) return &s[i];
    return 0;
}

/* The compile-time table must be sane, non-empty and non-overlapping. ARM9 RAM slots: 4 KB aligned, inside 0x08000000-0x08180000.
   ITCM slots: 32 byte aligned, inside the free ITCM slice below WD_LIVE_ADDR. */
static inline int ctrdkSlotsValid(void)
{
    const CtrdkSlot *s = ctrdkSlots();
    for(uint32_t i = 0; i < CTRDK_NSLOTS; i++)
    {
        if(s[i].size == 0 || s[i].base + s[i].size < s[i].base) return 0;
        if(CTRDK_IS_ITCM(s[i].base))
        {
            if((s[i].base & 31u) || (s[i].size & 31u) || s[i].base + s[i].size > WD_LIVE_ADDR) return 0;
        }
        else
        {
            if((s[i].base & 0xFFFu) || (s[i].size & 0xFFFu)) return 0;
            if(s[i].base < 0x08000000u || s[i].base + s[i].size > 0x08180000u) return 0;
        }
        for(uint32_t j = i + 1; j < CTRDK_NSLOTS; j++)
            if(s[i].base < s[j].base + s[j].size && s[j].base < s[i].base + s[i].size) return 0;
    }
    return 1;
}

/* ---- parse and refusal rules ---- */
typedef struct {
    CtrdkModHdr h;                  /* copy, host byte order = little endian on every supported host */
    const uint8_t *patches;         /* patch table inside the file */
    const uint8_t *pool;
    const uint8_t *code;
    uint32_t tickBudgetUs, idleBudgetUs;    /* defaults applied */
} CtrdkModInfo;

static inline int ctrdkModParse(const uint8_t *f, uint32_t size, CtrdkModInfo *out)
{
    if(size < CTRDK_MOD_HDR_SIZE) return CTRDK_E_SHORT;
    CtrdkModHdr h;
    memcpy(&h, f, sizeof(h));
    if(h.magic != CTRDK_MOD_MAGIC) return CTRDK_E_MAGIC;
    if(h.fmt_version != CTRDK_MOD_FMT) return CTRDK_E_FMT;
    if(h.hdr_size != CTRDK_MOD_HDR_SIZE) return CTRDK_E_HDRSIZE;
    if(h.patch_count > CTRDK_MOD_MAX_PATCHES || h.patch_pool_bytes > CTRDK_MOD_MAX_POOL || h.code_size == 0 ||
       h.code_size > CTRDK_MOD_MAX_CODE || (h.code_size & 3) || (h.patch_pool_bytes & 3))
        return (h.code_size & 3) ? CTRDK_E_ALIGN : CTRDK_E_SIZE;
    uint32_t total = CTRDK_MOD_HDR_SIZE + 16u * h.patch_count + h.patch_pool_bytes + h.code_size;
    if(total != size) return CTRDK_E_SIZE;
    if(ctrdkModFileCrc(f, size) != h.crc32) return CTRDK_E_CRC;
    if(ctrdkSlotFor(h.module_id) == 0) return CTRDK_E_ID;
    if(h.tick_budget_us > CTRDK_MAX_TICK_US || h.idle_budget_us > CTRDK_MAX_IDLE_US) return CTRDK_E_BUDGET;
    if(h.entry_init == CTRDK_MOD_NONE || (h.entry_init & 3) || h.entry_init >= h.code_size) return CTRDK_E_ENTRY;
    if(h.entry_tick != CTRDK_MOD_NONE && ((h.entry_tick & 3) || h.entry_tick >= h.code_size)) return CTRDK_E_ENTRY;
    if(h.entry_idle != CTRDK_MOD_NONE && ((h.entry_idle & 3) || h.entry_idle >= h.code_size)) return CTRDK_E_ENTRY;
    if(h.entry_tick == CTRDK_MOD_NONE && h.entry_idle == CTRDK_MOD_NONE) return CTRDK_E_ENTRY;
    if(h.ram_bytes < h.code_size || (h.ram_bytes & 3)) return CTRDK_E_RAM;
    if(h.itcm_bytes > CTRDK_ITCM_GRANT_BYTES) return CTRDK_E_ITCM;

    const uint8_t *tab = f + CTRDK_MOD_HDR_SIZE, *pool = tab + 16u * h.patch_count;
    for(uint32_t i = 0; i < h.patch_count; i++)
    {
        CtrdkModPatch p;
        memcpy(&p, tab + 16u * i, sizeof(p));
        if(p.flags != 0 || p.pat_len < 4 || p.pat_len > CTRDK_MOD_MAX_PAT_LEN || p.rep_len < 4 || (p.rep_len & 3) ||
           p.rep_at < 0 || (p.rep_at & 3) || (uint32_t)p.rep_at + p.rep_len > p.pat_len)
            return CTRDK_E_PATCH;
        if((uint64_t)p.pat_off + p.pat_len > h.patch_pool_bytes || (uint64_t)p.rep_off + p.rep_len > h.patch_pool_bytes)
            return CTRDK_E_PATCH;
    }

    out->h = h;
    out->patches = tab;
    out->pool = pool;
    out->code = pool + h.patch_pool_bytes;
    out->tickBudgetUs = h.tick_budget_us ? h.tick_budget_us : CTRDK_DEFAULT_TICK_US;
    out->idleBudgetUs = h.idle_budget_us ? h.idle_budget_us : CTRDK_DEFAULT_IDLE_US;
    return CTRDK_E_OK;
}

/* ---- slot check and allocator ---- */
typedef struct { uint32_t lo, hi; } CtrdkRange;     /* [lo, hi); same shape as WdRange */

/* [base, base+bytes) inside one of the 'n' free ranges */
static inline int ctrdkInFree(uint32_t base, uint32_t bytes, const CtrdkRange *fr, uint32_t n)
{
    if(bytes == 0 || base + bytes < base) return 0;
    for(uint32_t i = 0; i < n; i++) if(base >= fr[i].lo && base + bytes <= fr[i].hi) return 1;
    return 0;
}

/* Slot rule: load address == slot base, request fits the slot. */
static inline int ctrdkModCheckSlot(const CtrdkModInfo *m)
{
    const CtrdkSlot *s = ctrdkSlotFor(m->h.module_id);
    if(s == 0) return CTRDK_E_ID;
    if(m->h.load_addr != s->base || m->h.ram_bytes > s->size) return CTRDK_E_SLOT;
    return CTRDK_E_OK;
}

typedef struct { uint32_t id, base, bytes; } CtrdkGrant;
typedef struct { uint32_t n; CtrdkGrant g[CTRDK_MAX_MODS]; } CtrdkAlloc;

/* Grants the module its RAM: refused if the id is already granted, the table is full, or the range overlaps an earlier
   grant. 'fr' (may be NULL/0 = no run-time check) are the free ARM9 RAM ranges computed from the firmware. */
static inline int ctrdkAllocGrant(CtrdkAlloc *a, const CtrdkModInfo *m, const CtrdkRange *fr, uint32_t nfr, int checkFree)
{
    int e = ctrdkModCheckSlot(m);
    if(e) return e;
    if(a->n >= CTRDK_MAX_MODS) return CTRDK_E_FULL;
    uint32_t base = m->h.load_addr, bytes = m->h.ram_bytes;
    for(uint32_t i = 0; i < a->n; i++)
    {
        if(a->g[i].id == m->h.module_id) return CTRDK_E_DUP;
        if(base < a->g[i].base + a->g[i].bytes && a->g[i].base < base + bytes) return CTRDK_E_OVERLAP;
    }
    if(checkFree && !ctrdkInFree(base, bytes, fr, nfr)) return CTRDK_E_FREE;
    a->g[a->n].id = m->h.module_id;
    a->g[a->n].base = base;
    a->g[a->n].bytes = bytes;
    a->n++;
    return CTRDK_E_OK;
}

/* ---- Kernel9 pattern patches ---- */
static inline void ctrdkPatchGet(const CtrdkModInfo *m, uint32_t i, CtrdkModPatch *p)
{
    memcpy(p, m->patches + 16u * i, sizeof(*p));
}

/* Number of positions where pat[0..len) occurs in img[0..size); *first = the first position. */
static inline uint32_t ctrdkPatCount(const uint8_t *img, uint32_t size, const uint8_t *pat, uint32_t len, uint32_t *first)
{
    uint32_t n = 0;
    if(len == 0 || len > size) return 0;
    for(uint32_t i = 0; i + len <= size; i++)
        if(img[i] == pat[0] && memcmp(img + i, pat, len) == 0)
        {
            if(n == 0 && first) *first = i;
            n++;
        }
    return n;
}

/* Checks every patch of the module against img: each pattern exactly once. posOut[i] receives the match position.
   Writes nothing. Returns CTRDK_E_OK, CTRDK_E_NOMATCH or CTRDK_E_MULTI; *badIdx = the first failing patch. */
static inline int ctrdkPatchCheck(const CtrdkModInfo *m, const uint8_t *img, uint32_t size, uint32_t *posOut, uint32_t *badIdx)
{
    for(uint32_t i = 0; i < m->h.patch_count; i++)
    {
        CtrdkModPatch p;
        ctrdkPatchGet(m, i, &p);
        uint32_t first = 0, n = ctrdkPatCount(img, size, m->pool + p.pat_off, p.pat_len, &first);
        if(n != 1) { if(badIdx) *badIdx = i; return n == 0 ? CTRDK_E_NOMATCH : CTRDK_E_MULTI; }
        posOut[i] = first;
    }
    return CTRDK_E_OK;
}

/* All-or-nothing: checks first, then writes. */
static inline int ctrdkPatchApply(const CtrdkModInfo *m, uint8_t *img, uint32_t size, uint32_t *badIdx)
{
    uint32_t pos[CTRDK_MOD_MAX_PATCHES];
    int e = ctrdkPatchCheck(m, img, size, pos, badIdx);
    if(e) return e;
    for(uint32_t i = 0; i < m->h.patch_count; i++)
    {
        CtrdkModPatch p;
        ctrdkPatchGet(m, i, &p);
        memcpy(img + pos[i] + (uint32_t)p.rep_at, m->pool + p.rep_off, p.rep_len);
    }
    return CTRDK_E_OK;
}

/* ---- flag file mode ---- */
enum { CTRDK_MODE_OFF = 0, CTRDK_MODE_DRY = 1, CTRDK_MODE_ON = 2 };

/* Content of sdmc:/luma/ctrdk/<name> (the file exists; a missing file is OFF and never gets here). Whitespace separated
   words, any case. "off" wins over "dry" wins over "on". Empty or unknown text: DRY (log only, the safe reading). */
static inline int ctrdkParseFlag(const char *s, uint32_t len)
{
    int on = 0, dry = 0, off = 0;
    uint32_t i = 0;
    while(i < len)
    {
        while(i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n' || s[i] == 0)) i++;
        uint32_t st = i;
        while(i < len && !(s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n' || s[i] == 0)) i++;
        uint32_t n = i - st;
        if(n == 2 && (s[st] | 0x20) == 'o' && (s[st + 1] | 0x20) == 'n') on = 1;
        if(n == 3 && (s[st] | 0x20) == 'd' && (s[st + 1] | 0x20) == 'r' && (s[st + 2] | 0x20) == 'y') dry = 1;
        if(n == 3 && (s[st] | 0x20) == 'o' && (s[st + 1] | 0x20) == 'f' && (s[st + 2] | 0x20) == 'f') off = 1;
    }
    if(off) return CTRDK_MODE_OFF;
    if(dry) return CTRDK_MODE_DRY;
    return on ? CTRDK_MODE_ON : CTRDK_MODE_DRY;
}

/* The mode that is really used: "on" needs a build with A0_VERIFIED (the slot table and the idle hook are unverified guesses
   until the A0 data exists); otherwise it is demoted to "dry" (parse, check, log, load nothing). */
static inline int ctrdkEffectiveMode(int mode, int a0Verified)
{
    return (mode == CTRDK_MODE_ON && !a0Verified) ? CTRDK_MODE_DRY : mode;
}

/* "debug.ctrdkmod" -> "debug". Name: 1..24 characters of a-z 0-9 _ - (no path parts, no dots). false = ignore the file. */
static inline int ctrdkModFlagName(const char *fname, char *out, uint32_t cap)
{
    uint32_t n = 0;
    while(fname[n]) n++;
    static const char ext[] = ".ctrdkmod";
    if(n <= sizeof(ext) - 1) return 0;
    n -= sizeof(ext) - 1;
    if(memcmp(fname + n, ext, sizeof(ext)) != 0 || n > 24 || n + 1 > cap) return 0;
    for(uint32_t i = 0; i < n; i++)
    {
        char c = fname[i];
        if(!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
        out[i] = c;
    }
    out[n] = 0;
    return 1;
}

/* ---- builder (host packer and self-test) ---- */
typedef struct {
    uint32_t id, version, load_addr, ram_bytes, itcm_bytes;
    uint32_t entry_init, entry_tick, entry_idle;
    uint32_t tick_budget_us, idle_budget_us;
    const uint8_t *code; uint32_t code_size;
    const CtrdkModPatch *patches; uint32_t patch_count;
    const uint8_t *pool; uint32_t pool_bytes;
} CtrdkModBuild;

/* Writes the file image to out (capacity cap). Returns its size or 0. */
static inline uint32_t ctrdkModBuildFile(uint8_t *out, uint32_t cap, const CtrdkModBuild *b)
{
    uint32_t total = CTRDK_MOD_HDR_SIZE + 16u * b->patch_count + b->pool_bytes + b->code_size;
    if(total > cap) return 0;
    CtrdkModHdr h;
    memset(&h, 0, sizeof(h));
    h.magic = CTRDK_MOD_MAGIC; h.fmt_version = CTRDK_MOD_FMT; h.hdr_size = CTRDK_MOD_HDR_SIZE;
    h.module_id = b->id; h.module_version = b->version; h.load_addr = b->load_addr; h.code_size = b->code_size;
    h.ram_bytes = b->ram_bytes; h.itcm_bytes = b->itcm_bytes;
    h.entry_init = b->entry_init; h.entry_tick = b->entry_tick; h.entry_idle = b->entry_idle;
    h.tick_budget_us = b->tick_budget_us; h.idle_budget_us = b->idle_budget_us;
    h.patch_count = b->patch_count; h.patch_pool_bytes = b->pool_bytes;
    memcpy(out, &h, sizeof(h));
    if(b->patch_count) memcpy(out + CTRDK_MOD_HDR_SIZE, b->patches, 16u * b->patch_count);
    if(b->pool_bytes) memcpy(out + CTRDK_MOD_HDR_SIZE + 16u * b->patch_count, b->pool, b->pool_bytes);
    memcpy(out + CTRDK_MOD_HDR_SIZE + 16u * b->patch_count + b->pool_bytes, b->code, b->code_size);
    uint32_t crc = ctrdkModFileCrc(out, total);
    memcpy(out + 60, &crc, 4);
    return total;
}

#endif
